#include "daemon_ims_unload.h"
#include "platform_clock.h"
#include "platform_log.h"
#include "platform_pps.h"
#include "sim_identity.h"
#include "wifi_calling.h"

#include <devctl.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <string.h>
#include <sys/neutrino.h>
#include <time.h>
#include <unistd.h>

/* When the SIM goes, cellular-control unloads every data service and loads the new SIM's only after the last one is
   gone. With ims connected over the ePDG that can fail: its LTE side is being terminated already, the unload ends in
   "Unload {ims} failed (19)", and the service stops at UNINITIALIZED with nobody asking again. Every later reload is
   then ignored ("all services already being unloaded"): no ims and no internet until a reboot (Passport, 2 of 2 SIM
   swaps, 2026-12-20). A second unload finishes it: while the service still terminates it marks it for removal, and
   when it is UNINITIALIZED it removes it at once. Without a SIM no ims service should be loaded, so if there was
   nothing left to do cellular-control only logs "Invalid service: {ims}".
   Traced and emulated (re/tools/ims_rrm-2026-12-20/emu_unload.py), not seen on a phone yet. */
#define CDS_DEVICE "/dev/radio/cds/cnice/.raw"
#define CDS_DCMD 0xc0040501 /* the message goes to cellular-control's service commands as it is */
#define CDS_TIMEOUT_SEC 3
#define AGAIN_SEC 5 /* cellular-control gives up on the LTE side about 5 s after the SIM went */

/* Command 0x403 (unload a service, no reply), then one value of type 0x401, the name with its NUL. Both lengths are
   in 32-bit words. */
static const unsigned char unload_ims[] = {0x03, 0x04, 0x02, 0x00, 0x01, 0x04, 0x01, 0x00, 'i', 'm', 's', 0};

static int send_unload(void)
{
    int fd = open(CDS_DEVICE, O_RDWR | O_CLOEXEC);
    if (fd < 0)
        return errno;

    unsigned char msg[sizeof(unload_ims)];
    memcpy(msg, unload_ims, sizeof(msg));
    /* A data service that hangs must not hang the monitor. */
    uint64_t ns = CDS_TIMEOUT_SEC * 1000000000ULL;
    TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY, NULL, &ns, NULL);
    int rc = devctl(fd, CDS_DCMD, msg, sizeof(msg), NULL);
    close(fd);
    return rc;
}

/* Sent on the first pass without a SIM (the monitor may have spent 7 s stopping ims_rrm by then, and a new SIM can be
   ready 11 s after the old one went), and once more AGAIN_SEC later. */
/* ponytail: a swap quicker than the first pass is missed; the new SIM's own ims must not be unloaded, so sending it
   then would need the stuck state to be detected first. */
void daemon_ims_unload_check(void)
{
    static int sent;
    static time_t last;

    if (pps_attr_contains(PPS_UICC_PATH, "uicc_state", UICC_READY))
        sent = 0;
    /* Only on a state that was read: a failed read must never unload a working ims. */
    if (!g_wifi_calling || !pps_attr_contains(PPS_UICC_PATH, "uicc_state", "\"state\":\"NOT_READY\""))
        return;
    time_t now = monotonic_sec();
    if (sent >= 2 || (sent == 1 && now - last < AGAIN_SEC))
        return;
    int rc = send_unload();
    log_msg("[BBE] IMS_UNLOAD: sent without a SIM, %d of 2 (rc %d)", ++sent, rc);
    last = now;
}
