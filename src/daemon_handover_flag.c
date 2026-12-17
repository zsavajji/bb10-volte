#include "daemon_handover_flag.h"
#include "app_status.h"
#include "ims_routes.h"
#include "platform_clock.h"
#include "platform_log.h"
#include "platform_paths.h"
#include "platform_proc.h"

#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* On a rove-in to Wi-Fi, qct_rrm tells the modem that the next LTE request on the ims APN is a handover (RIM vendor
   QMI service, message 0x1c). cellular-control asks for the clear on the way back only after the LTE request has
   started, and qct_rrm applies the flag only to an idle bearer (DefaultBearerState::DoConfig, qct_rrm 10.3.3
   0x16d70), so the clear is dropped. The flag then stays until a reboot: radio off/on and a carrier reload keep it.
   Every later fresh ims request goes out as a handover, and a network with no Wi-Fi PDN to hand over refuses it with
   ESM #54 for good (Spark). Reproduced on the Classic (CoopVoce, 2026-12-17) by setting it with this same message,
   and cleared the same way: the next retry connected. The hand-back's own request goes out about a second after the
   tunnel goes and has to stay a handover, so the clear waits HANDBACK_SEC; one at start covers a flag left from
   before. Never while a tunnel is up. */
#define HANDBACK_SEC 30

static int g_maybe_set = 1;
static time_t g_tunnel_gone; /* 0 while a tunnel is up, or until the first check */

void daemon_handover_flag_check(void)
{
    time_t now = monotonic_sec();
    if (ims_routes_tunnel_up())
    {
        g_maybe_set = 1;
        g_tunnel_gone = 0;
        return;
    }
    if (!g_maybe_set)
        return;
    if (g_tunnel_gone == 0)
        g_tunnel_gone = now;
    if (now - g_tunnel_gone < HANDBACK_SEC)
        return;
    g_maybe_set = 0; /* ponytail: no retry after a failure until the next tunnel; add one if failures show up in logs */

    char apn[128], internet[128];
    app_read_apns(apn, internet, sizeof(apn));
    if (!apn[0])
        snprintf(apn, sizeof(apn), "ims");
    char self[600];
    snprintf(self, sizeof(self), "%s/ims_manager", g_init_path);
    char *args[] = {self, "--handover-flag-clear", apn, NULL};
    if (run_cmd_spawn(args, NULL) != 0)
        log_msg("[BBE] HANDOVER_FLAG: not cleared for APN %s", apn);
}

/* The calls and the request as qct_rrm makes them (client set-up 0x76310, request 0x2b238, send 0x75c60). Tested
   with re/tools/qmi_handover_flag.c. libqcci_ext needs the other two loaded first: it does not name them. */
static void no_indications(void) {}

int daemon_handover_flag_send(const char *apn, int flag)
{
    static const char *libs[] = {"/lib/libencdec.so", "/radio/lib/libqmi_client_qmux.so", "/lib/libqcci_ext.so",
                                 "/radio/lib/libqmi_rim_vs.so"};
    void *lib = NULL;
    for (size_t i = 0; i < sizeof(libs) / sizeof(libs[0]); i++)
        if (!(lib = dlopen(libs[i], RTLD_NOW | RTLD_GLOBAL)))
        {
            log_msg("[BBE] HANDOVER_FLAG: %s", dlerror());
            return 1;
        }

    void *(*service_object)(int, int, int) = (void *(*)(int, int, int))dlsym(
        lib, "qmi_vs_rim_service_get_service_object_internal_v01");
    int (*service_list)(void *, void *, unsigned *, unsigned *) =
        (int (*)(void *, void *, unsigned *, unsigned *))dlsym(RTLD_DEFAULT, "qmi_client_get_service_list");
    int (*client_init)(void *, void *, void *, void *, void *, void **) =
        (int (*)(void *, void *, void *, void *, void *, void **))dlsym(RTLD_DEFAULT, "qmi_client_init");
    int (*send_sync)(void *, unsigned, void *, unsigned, void *, unsigned, unsigned) =
        (int (*)(void *, unsigned, void *, unsigned, void *, unsigned, unsigned))dlsym(RTLD_DEFAULT,
                                                                                      "qmi_client_send_msg_sync");
    int (*release)(void *) = (int (*)(void *))dlsym(RTLD_DEFAULT, "qmi_client_release");
    if (!service_object || !service_list || !client_init || !send_sync || !release)
    {
        log_msg("[BBE] HANDOVER_FLAG: QMI functions missing");
        return 1;
    }

    struct
    {
        uint32_t apn_len;
        char apn[128];
        uint8_t flag;
    } __attribute__((aligned(4))) req;
    _Static_assert(sizeof(req) == 0x88, "qct_rrm sends 0x88 bytes");
    memset(&req, 0, sizeof(req));
    snprintf(req.apn, sizeof(req.apn), "%s", apn);
    req.apn_len = strlen(req.apn);
    req.flag = flag != 0;

    void *service = service_object(1, 2, 5);
    uint32_t info[16] = {0}; /* one entry: qct_rrm keeps 20 bytes for it */
    unsigned entries = 1, services = 0;
    void *client = NULL;
    uint32_t resp = UINT32_MAX;
    int rc = service ? service_list(service, info, &entries, &services) : -1;
    if (rc == 0)
        rc = client_init(info, service, (void *)no_indications, NULL, NULL, &client);
    if (rc == 0)
    {
        rc = send_sync(client, 0x1c, &req, sizeof(req), &resp, sizeof(resp), 20000);
        release(client);
    }
    log_msg("[BBE] HANDOVER_FLAG: %s %u for APN %s (rc %d, resp %d)", rc == 0 && resp == 0 ? "set to" : "failed to set",
            (unsigned)req.flag, req.apn, rc, (int)resp);
    return rc == 0 && resp == 0 ? 0 : 1;
}
