/* Host test for daemon_handover_flag.c: the modem's handover flag is cleared HANDBACK_SEC after the tunnel goes,
   once per tunnel and once after the start, never while a tunnel is up. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define PLATFORM_LOG_H
static void log_msg(const char *fmt, ...) { (void)fmt; }
#define PLATFORM_CLOCK_H
static time_t g_now = 1000;
static time_t monotonic_sec(void) { return g_now; }

#include "../src/daemon_handover_flag.c"

char g_init_path[512] = "/init";
static int g_tunnel, g_spawns, g_spawn_rc;
static char g_apn_conf[16] = "ims.x", g_args[256];
int ims_routes_tunnel_up(void) { return g_tunnel; }
void app_read_apns(char *ims, char *internet, size_t len) { snprintf(ims, len, "%s", g_apn_conf); internet[0] = 0; }
int run_cmd_spawn(char *const argv[], const char *log_path)
{
    (void)log_path;
    snprintf(g_args, sizeof(g_args), "%s %s %s", argv[0], argv[1], argv[2]);
    assert(!argv[3]);
    g_spawns++;
    return g_spawn_rc;
}
static void tick(int sec) { g_now += sec; daemon_handover_flag_check(); }

int main(void)
{
    /* Start without a tunnel: one clear, 30 s later, with the carrier's APN. */
    tick(0);
    tick(29);
    assert(g_spawns == 0);
    tick(1);
    assert(g_spawns == 1 && strcmp(g_args, "/init/ims_manager --handover-flag-clear ims.x") == 0);
    tick(300);
    assert(g_spawns == 1);

    /* A tunnel: nothing while it is up, however long. */
    g_tunnel = 1;
    tick(5);
    tick(3600);
    assert(g_spawns == 1);

    /* It goes: the hand-back's own request keeps the flag for 30 s, then one clear. */
    g_tunnel = 0;
    tick(5); /* first check without it */
    tick(29);
    assert(g_spawns == 1);
    tick(1);
    tick(1);
    assert(g_spawns == 2);

    /* Back within 30 s: no clear for that gap; the clock starts again when it goes for good. */
    g_tunnel = 1;
    tick(5);
    g_tunnel = 0;
    tick(5);
    tick(20);
    g_tunnel = 1;
    tick(5);
    g_tunnel = 0;
    tick(5);
    tick(25);
    assert(g_spawns == 2);
    tick(5);
    assert(g_spawns == 3);

    /* No APN in the carrier config: "ims". A failed clear is not retried until the next tunnel. */
    g_apn_conf[0] = 0;
    g_spawn_rc = -1;
    g_tunnel = 1;
    tick(5);
    g_tunnel = 0;
    tick(5);
    tick(30);
    assert(g_spawns == 4 && strcmp(g_args, "/init/ims_manager --handover-flag-clear ims") == 0);
    tick(600);
    assert(g_spawns == 4);

    printf("test_handover_flag: ok\n");
    return 0;
}
