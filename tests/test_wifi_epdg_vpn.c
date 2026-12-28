/* Characterization test for src/ims_service.c: everything ims_service_start() does, which is the vpn_pps and
 * iked handling for Wi-Fi calling and the ims_rrm spawn.
 *
 * It pins today's behaviour so the file can be split without changing it: the bytes of every file
 * written, the log lines, the argv of every spawn, the arguments handed to other modules, and the
 * order of all of it. It only calls the public functions of the files under test. The daemon's libc calls and
 * neighbour modules are replaced by fakes that record one event line each; a scenario's event list is
 * compared whole. find_pid_by_name() answers from a script, one value per call. The real
 * drop_lines_with() of platform_file.c is used. Each scenario runs in a forked child, since
 * ims_service.c keeps state in statics.
 *
 * Build and run (from the repo root):
 *   cc -std=gnu99 -Wall -Wno-unused-function -Isrc -Itests/qnx tests/test_wifi_epdg_vpn.c -o build/test_wifi_epdg_vpn && ./build/test_wifi_epdg_vpn
 */
#include "ims_control_fake.h"

/* ====================================================================================== */
/* Paths, goldens and event fragments                                                      */
/* ====================================================================================== */
#define RUNP "/var/tmp/bb10-volte"
#define VLOG RUNP "/vpn-start.log"
#define PIDF RUNP "/vpn_pps.pid"
#define RRMLOG RUNP "/ims-start.log"
#define FAILED RUNP "/vpn-pps-epdg-failed"
#define FAILED_OLD "/data/vpn-pps-epdg-failed" /* up to 3.1.3-8 */
#define BIN "/init/ims_manager"
#define STATUS "/pps/services/vpn/status"
#define CONF "/var/etc/netsecure/vpn_pps.conf"
#define ADAPTER "/init/libvpn_adapter_epdg_g.so"

#define VPN_ID_S "49:0,49,25,385,1000,1200,1002,1202,1006,1206,1007,1207,1008,1208"
#define L_STOCK "iked ims anyconnect p2e niap"
#define L_EPDG L_STOCK " epdg"

/* One start of vpn_pps with the system binary / our copy, up to and including the spawn. */
#define EV_PPS_ATTR "attr sigdefault INT TERM", "unblock_stop_signals", "attr flags SETSIGDEF|SETSIGMASK|SETSID"
#define EV_VPN_FILES(what)                                                                                         \
    "append " VLOG " --- " what "\n", "fa addopen 0 /dev/null rdonly 0000",                                        \
        "fa addopen 1 " VLOG " wronly|creat|append 0644", "fa adddup2 1 2"
#define EV_PPS_STOCK_SPAWN                                                                                         \
    EV_PPS_ATTR, EV_VPN_FILES(L_STOCK),                                                                            \
        "spawnp on [on][-d][-u][" VPN_ID_S "][-A][nonroot,allow][/base/usr/sbin/vpn_pps][-p][-a][" L_STOCK        \
        "] env=inherit"
#define EV_PPS_EPDG_SPAWN                                                                                          \
    "wifi_patches_vpn_pps_binary", EV_PPS_ATTR, EV_VPN_FILES(L_EPDG),                                                           \
        "spawnp on [on][-d][-u][" VPN_ID_S "][-A][nonroot,allow][/init/vpn_pps_patched][-p][-a][" L_EPDG           \
        "] env=inherit"
/* ... and the 3 s wait, the check, the reap. */
#define EV_PPS_STOCK(pid) EV_PPS_STOCK_SPAWN, "sleep 3", "find vpn_pps 0", "waitpid " #pid " status WNOHANG"
#define EV_PPS_EPDG(pid) EV_PPS_EPDG_SPAWN, "sleep 3", "find vpn_pps 0", "waitpid " #pid " status WNOHANG"
#define EV_IKED_STOP "slay iked 5000", "log [BBE] IKED: stopped"
#define EV_RESTART_OK(pid) \
    EV_PPS_EPDG(pid), "find vpn_pps 0", "write " PIDF " 0644", "unlink " FAILED, "log [BBE] VPN_PPS: restarted with epdg"

#define EV_IKED_SPAWN                                                                                              \
    "unblock_stop_signals", "attr flags SETSIGMASK|SETSID", "append " VLOG " --- iked\n",                          \
        "fa addopen 0 /dev/null rdonly 0000", "fa addopen 1 " VLOG " wronly|creat|append 0644", "fa adddup2 1 2",  \
        "spawnp on [on][-d][-u][" VPN_ID_S "][-A][nonroot,allow][/init/iked_patched][-F][-v3] env=inherit"
#define EV_IKED(pid) EV_IKED_SPAWN, "sleep 2", "find iked 0", "waitpid " #pid " status WNOHANG"
/* A failed start gets one more try. */
#define EV_IKED_RETRY "sleep 5", "log [BBE] IKED: second try"

/* The ims_rrm spawn that ends every ims_service_start(), after the stale IPsec SAs are cleared (no ims_rrm runs). */
#define EV_IPSEC_CLEAR "find ims_rrm 0", "ims_ipsec_clear"
#define EV_RRM_LOG "ims_routes_clear", "open " RRMLOG " wronly|creat|trunc|cloexec 0644"
#define EV_RRM_OPEN EV_IPSEC_CLEAR, EV_RRM_LOG, "fa adddup2 50 1", "fa adddup2 50 2", "fa addclose 50"
#define EV_RRM_ATTR "attr sigdefault INT TERM", "unblock_stop_signals", "attr flags SETSIGDEF|SETSIGMASK|SETSID"
#define EV_RRM_SPAWN                                                                                               \
    "spawnp on [on][-d][/radio/bin/ims_rrm][-U][453:31,80,387,427,521,1001] env=none"
#define EV_RRM(pid)                                                                                                \
    EV_RRM_OPEN, EV_RRM_ATTR, "ims_patch_rrm_binary", EV_RRM_SPAWN, "verbose Spawned ims_rrm successfully with PID " #pid, \
        "close 50"

/* vpn_pps.conf: two RoveMgr lines among the user's own, the last line without a newline. */
#define CONF_MIXED                                                                                                 \
    "{\"name\":\"corp\",\"owner\":\"user\"}\n"                                                                     \
    "{\"name\":\"epdg-a\",\"owner\":\"RoveMgr\",\"gw\":\"x\"}\n"                                                   \
    "  # a comment \xc3\xa9\n"                                                                                     \
    "{\"owner\":\"RoveMgr\"}\n"                                                                                    \
    "{\"name\":\"home\",\"owner\":\"user\"}"
#define CONF_CLEAN                                                                                                 \
    "{\"name\":\"corp\",\"owner\":\"user\"}\n"                                                                     \
    "  # a comment \xc3\xa9\n"                                                                                     \
    "{\"name\":\"home\",\"owner\":\"user\"}"
/* The rewrite keeps the mode and owner fake_stat() reports. */
#define EV_CONF_REPLACED "replace " CONF " 0640", "chown " CONF " 49 0"
/* No profile the code can see: a space after the colon. */
#define CONF_SPACED "{\"name\":\"x\",\"owner\": \"RoveMgr\"}\n"

static void start_with_wifi(int on)
{
    g_wifi_calling = on;
    ims_service_start();
}

/* ====================================================================================== */
/* Wi-Fi calling on: vpn_pps                                                               */
/* ====================================================================================== */
static void t_on_ours_running_no_restart(void)
{
    pids("vpn_pps", 1, 500);
    pids("iked", 1, 600);
    fs_put(PIDF, "500");
    start_with_wifi(1);
    EXPECT_EVENTS("find vpn_pps 0", "find iked 0", EV_RRM(1001));
    CHECK_STR("pid file", fs_get(PIDF), "500");
    CHECK_STR("failed marker", fs_get(FAILED), NULL);
}

static void t_on_ours_pid_file_with_newline(void)
{
    pids("vpn_pps", 1, 500);
    pids("iked", 1, 600);
    fs_put(PIDF, "500\n");
    start_with_wifi(1);
    EXPECT_EVENTS("find vpn_pps 0", "find iked 0", EV_RRM(1001));
}

static void t_on_running_no_pid_file_restarts(void)
{
    pids("vpn_pps", 3, 500, 600, 600);
    pids("iked", 2, 0, 700);
    start_with_wifi(1);
    EXPECT_EVENTS("find vpn_pps 0", "wifi_patches_link_epdg_adapter", "slay vpn_pps 5000", EV_IKED_STOP, EV_RESTART_OK(1001), "find iked 0",
                  EV_IKED(1002), "log [BBE] IKED: started", EV_RRM(1003));
    CHECK_STR("pid file", fs_get(PIDF), "600 0");
    CHECK_STR("failed marker", fs_get(FAILED), NULL);
    CHECK_STR("vpn-start.log", fs_get(VLOG), "--- " L_EPDG "\n--- iked\n");
}

/* Ours, but started before this install: it still runs the older adapter patches, so restart it once,
   with a fresh iked (an old one makes the new adapter fail to load). */
static void t_on_ours_older_than_install_restarts(void)
{
    pids("vpn_pps", 3, 500, 600, 600);
    pids("iked", 2, 0, 700);
    fs_put_mt(PIDF, "500", 100);
    fs_put_mt(BIN, "", 200);
    start_with_wifi(1);
    EXPECT_EVENTS("find vpn_pps 0", "wifi_patches_link_epdg_adapter", "slay vpn_pps 5000", EV_IKED_STOP, EV_RESTART_OK(1001), "find iked 0",
                  EV_IKED(1002), "log [BBE] IKED: started", EV_RRM(1003));
    CHECK_STR("pid file", fs_get(PIDF), "600 0");
}

/* A SIM of a network with other login settings (a swap without a reboot): the IMEI is in the running iked and
   IPv4 in the loaded adapter, so both start again. */
static void t_on_ours_other_login_settings_restarts(void)
{
    g_gw_imei = g_gw_ipv4 = 1;
    pids("vpn_pps", 3, 500, 600, 600);
    pids("iked", 2, 0, 700);
    fs_put(PIDF, "500 0");
    start_with_wifi(1);
    EXPECT_EVENTS("find vpn_pps 0", "log [BBE] VPN_PPS: other login settings for 26201", "wifi_patches_link_epdg_adapter",
                  "slay vpn_pps 5000", EV_IKED_STOP, EV_RESTART_OK(1001), "find iked 0", EV_IKED(1002),
                  "log [BBE] IKED: started", EV_RRM(1003));
    CHECK_STR("pid file", fs_get(PIDF), "600 3");
}

/* ... and back: a network without them must not log in with the IMEI of the last one. */
static void t_on_ours_settings_gone_restarts(void)
{
    pids("vpn_pps", 3, 500, 600, 600);
    pids("iked", 1, 700);
    fs_put(PIDF, "500 3");
    start_with_wifi(1);
    CHECK_STR("log", g_ev[1], "log [BBE] VPN_PPS: other login settings for 26201");
    CHECK_STR("pid file", fs_get(PIDF), "600 0");
}

static void t_on_ours_same_login_settings_no_restart(void)
{
    g_gw_imei = 1;
    pids("vpn_pps", 1, 500);
    pids("iked", 1, 600);
    fs_put(PIDF, "500 1");
    start_with_wifi(1);
    EXPECT_EVENTS("find vpn_pps 0", "find iked 0", EV_RRM(1001));
    CHECK_STR("pid file", fs_get(PIDF), "500 1");
}

static void t_on_running_other_pid_in_file_restarts(void)
{
    pids("vpn_pps", 3, 500, 600, 600);
    pids("iked", 1, 600);
    fs_put(PIDF, "499");
    start_with_wifi(1);
    EXPECT_EVENTS("find vpn_pps 0", "wifi_patches_link_epdg_adapter", "slay vpn_pps 5000", EV_IKED_STOP, EV_RESTART_OK(1001), "find iked 0",
                  EV_RRM(1002));
    CHECK_STR("pid file", fs_get(PIDF), "600 0");
}

static void t_on_running_garbage_pid_file_restarts(void)
{
    pids("vpn_pps", 3, 500, 600, 600);
    pids("iked", 1, 600);
    fs_put(PIDF, "abc");
    start_with_wifi(1);
    EXPECT_EVENTS("find vpn_pps 0", "wifi_patches_link_epdg_adapter", "slay vpn_pps 5000", EV_IKED_STOP, EV_RESTART_OK(1001), "find iked 0",
                  EV_RRM(1002));
}

/* slay finding nothing (0) is not a failure. */
static void t_on_slay_found_none_continues(void)
{
    g_slay_ret = 0;
    pids("vpn_pps", 3, 500, 600, 600);
    pids("iked", 1, 600);
    start_with_wifi(1);
    EXPECT_EVENTS("find vpn_pps 0", "wifi_patches_link_epdg_adapter", "slay vpn_pps 5000", "slay iked 5000", EV_RESTART_OK(1001), "find iked 0",
                  EV_RRM(1002));
}

/* A marker older than the daemon binary is stale: epdg is tried again, and the success removes it. */
static void t_on_marker_older_than_binary_retries(void)
{
    fs_put_mt(FAILED, "", 100);
    fs_put_mt(BIN, "", 200);
    pids("vpn_pps", 3, 500, 600, 600);
    pids("iked", 1, 600);
    start_with_wifi(1);
    EXPECT_EVENTS("find vpn_pps 0", "wifi_patches_link_epdg_adapter", "slay vpn_pps 5000", EV_IKED_STOP, EV_RESTART_OK(1001), "find iked 0",
                  EV_RRM(1002));
    CHECK_STR("failed marker removed", fs_get(FAILED), NULL);
}

static void t_on_stale_status_wait(void)
{
    fs_put(STATUS, "");
    g_status_gone_after = 3;
    pids("vpn_pps", 3, 500, 600, 600);
    pids("iked", 1, 600);
    start_with_wifi(1);
    EXPECT_EVENTS("find vpn_pps 0", "wifi_patches_link_epdg_adapter", "slay vpn_pps 5000", EV_IKED_STOP, "usleep 100000", "usleep 100000",
                  "usleep 100000", EV_RESTART_OK(1001), "find iked 0", EV_RRM(1002));
}

/* The wait for the status object ends after 50 tries of 100 ms, then the start goes on. */
static void t_on_stale_status_never_goes(void)
{
    fs_put(STATUS, "");
    pids("vpn_pps", 3, 500, 600, 600);
    pids("iked", 1, 600);
    start_with_wifi(1);
    int usleeps = 0;
    for (int i = 0; i < g_nev; i++)
        usleeps += strcmp(g_ev[i], "usleep 100000") == 0;
    CHECK_INT("usleeps", usleeps, 50);
    CHECK_STR("first usleep", g_ev[5], "usleep 100000"); /* after the vpn_pps and iked stops */
    CHECK_STR("last usleep", g_ev[54], "usleep 100000");
    int n = 0; /* drop them, then the rest must be the ordinary sequence */
    for (int i = 0; i < g_nev; i++)
        if (strcmp(g_ev[i], "usleep 100000") != 0)
            memmove(g_ev[n++], g_ev[i], sizeof(g_ev[0]));
    g_nev = n;
    EXPECT_EVENTS("find vpn_pps 0", "wifi_patches_link_epdg_adapter", "slay vpn_pps 5000", EV_IKED_STOP, EV_RESTART_OK(1001), "find iked 0",
                  EV_RRM(1002));
}

static void t_on_down_no_marker_starts_epdg_without_slay(void)
{
    pids("vpn_pps", 3, 0, 600, 600);
    pids("iked", 1, 600);
    start_with_wifi(1);
    EXPECT_EVENTS("find vpn_pps 0", "wifi_patches_link_epdg_adapter", EV_IKED_STOP, EV_RESTART_OK(1001), "find iked 0", EV_RRM(1002));
    CHECK_STR("pid file", fs_get(PIDF), "600 0");
}

/* ---- the epdg start does not stay up ---- */
static void t_on_epdg_fails_stock_back(void)
{
    pids("vpn_pps", 3, 500, 0, 700);
    pids("iked", 1, 600);
    start_with_wifi(1);
    EXPECT_EVENTS("find vpn_pps 0", "wifi_patches_link_epdg_adapter", "slay vpn_pps 5000", EV_IKED_STOP, EV_PPS_EPDG(1001),
                  "log [BBE] VPN_PPS: start output: --- " L_EPDG "\n", "write " FAILED " 0644", EV_PPS_STOCK(1002),
                  "log [BBE] VPN_PPS: epdg failed, stock adapters back", "find iked 0", EV_RRM(1003));
    CHECK_STR("failed marker", fs_get(FAILED), "");
    CHECK_STR("pid file", fs_get(PIDF), NULL);
}

static void t_on_epdg_fails_stock_fails_too(void)
{
    pids("vpn_pps", 3, 500, 0, 0);
    pids("iked", 1, 600);
    start_with_wifi(1);
    EXPECT_EVENTS("find vpn_pps 0", "wifi_patches_link_epdg_adapter", "slay vpn_pps 5000", EV_IKED_STOP, EV_PPS_EPDG(1001),
                  "log [BBE] VPN_PPS: start output: --- " L_EPDG "\n", "write " FAILED " 0644", EV_PPS_STOCK(1002),
                  "log [BBE] VPN_PPS: start output: --- " L_EPDG "\n--- " L_STOCK "\n",
                  "log [BBE] VPN_PPS: down, a reboot restores it", "find iked 0", EV_RRM(1003));
    CHECK_STR("failed marker", fs_get(FAILED), "");
}

static void t_on_epdg_spawn_error(void)
{
    g_spawn_err[1] = EPERM;
    pids("vpn_pps", 2, 500, 700);
    pids("iked", 1, 600);
    start_with_wifi(1);
    EXPECT_EVENTS("find vpn_pps 0", "wifi_patches_link_epdg_adapter", "slay vpn_pps 5000", EV_IKED_STOP, EV_PPS_EPDG_SPAWN,
                  "log [BBE] VPN_PPS: start failed: Operation not permitted", "write " FAILED " 0644",
                  EV_PPS_STOCK(1002), "log [BBE] VPN_PPS: epdg failed, stock adapters back", "find iked 0",
                  EV_RRM(1003));
}

static void t_on_epdg_exits_with_status(void)
{
    g_wait_exits = 1;
    g_wait_status = 3 << 8;
    pids("vpn_pps", 3, 500, 0, 700);
    pids("iked", 1, 600);
    start_with_wifi(1);
    EXPECT_EVENTS("find vpn_pps 0", "wifi_patches_link_epdg_adapter", "slay vpn_pps 5000", EV_IKED_STOP, EV_PPS_EPDG(1001),
                  "log [BBE] VPN_PPS: exited with status 3", "log [BBE] VPN_PPS: start output: --- " L_EPDG "\n",
                  "write " FAILED " 0644", EV_PPS_STOCK(1002), "log [BBE] VPN_PPS: epdg failed, stock adapters back",
                  "find iked 0", EV_RRM(1003));
}

static void t_on_epdg_killed_by_signal(void)
{
    g_wait_exits = 1;
    g_wait_status = SIGSEGV;
    pids("vpn_pps", 3, 500, 0, 700);
    pids("iked", 1, 600);
    start_with_wifi(1);
    EXPECT_EVENTS("find vpn_pps 0", "wifi_patches_link_epdg_adapter", "slay vpn_pps 5000", EV_IKED_STOP, EV_PPS_EPDG(1001),
                  "log [BBE] VPN_PPS: killed by signal 11", "log [BBE] VPN_PPS: start output: --- " L_EPDG "\n",
                  "write " FAILED " 0644", EV_PPS_STOCK(1002), "log [BBE] VPN_PPS: epdg failed, stock adapters back",
                  "find iked 0", EV_RRM(1003));
}

/* A child that exited but whose vpn_pps is found running (started) logs nothing. */
static void t_on_started_child_exited_is_quiet(void)
{
    g_wait_exits = 1;
    g_wait_status = 0;
    pids("vpn_pps", 3, 500, 600, 600);
    pids("iked", 1, 600);
    start_with_wifi(1);
    EXPECT_EVENTS("find vpn_pps 0", "wifi_patches_link_epdg_adapter", "slay vpn_pps 5000", EV_IKED_STOP, EV_RESTART_OK(1001), "find iked 0",
                  EV_RRM(1002));
}

/* ---- the failed marker ---- */
static void t_on_marker_newer_running_nothing(void)
{
    fs_put_mt(FAILED, "", 200);
    fs_put_mt(BIN, "", 100);
    pids("vpn_pps", 1, 500);
    pids("iked", 1, 600);
    start_with_wifi(1);
    EXPECT_EVENTS("find vpn_pps 0", "find iked 0", EV_RRM(1001));
}

static void t_on_marker_same_age_as_binary_counts(void)
{
    fs_put_mt(FAILED, "", 150);
    fs_put_mt(BIN, "", 150);
    pids("vpn_pps", 1, 500);
    pids("iked", 1, 600);
    start_with_wifi(1);
    EXPECT_EVENTS("find vpn_pps 0", "find iked 0", EV_RRM(1001));
}

/* With the daemon binary unreadable, the marker's age is unknown: epdg is tried again. */
static void t_on_marker_binary_missing_retries(void)
{
    fs_put_mt(FAILED, "", 100);
    pids("vpn_pps", 3, 500, 600, 600);
    pids("iked", 1, 600);
    start_with_wifi(1);
    EXPECT_EVENTS("find vpn_pps 0", "wifi_patches_link_epdg_adapter", "slay vpn_pps 5000", EV_IKED_STOP, EV_RESTART_OK(1001),
                  "find iked 0", EV_RRM(1002));
}

/* A marker kept in data/ by an older build, from before a reboot, no longer stops Wi-Fi calling. */
static void t_on_old_marker_ignored(void)
{
    fs_put_mt(FAILED_OLD, "", 200);
    fs_put_mt(BIN, "", 100);
    pids("vpn_pps", 3, 500, 600, 600);
    pids("iked", 1, 600);
    start_with_wifi(1);
    EXPECT_EVENTS("find vpn_pps 0", "wifi_patches_link_epdg_adapter", "slay vpn_pps 5000", EV_IKED_STOP, EV_RESTART_OK(1001),
                  "find iked 0", EV_RRM(1002));
}

static void t_on_marker_newer_running_ours_nothing(void)
{
    fs_put_mt(FAILED, "", 200);
    fs_put_mt(BIN, "", 100);
    fs_put(PIDF, "500");
    pids("vpn_pps", 1, 500);
    pids("iked", 1, 600);
    start_with_wifi(1);
    EXPECT_EVENTS("find vpn_pps 0", "find iked 0", EV_RRM(1001));
}

static void t_on_marker_valid_down_starts_stock(void)
{
    fs_put_mt(FAILED, "", 200);
    fs_put_mt(BIN, "", 100);
    pids("vpn_pps", 2, 0, 600);
    pids("iked", 1, 600);
    start_with_wifi(1);
    EXPECT_EVENTS("find vpn_pps 0", EV_PPS_STOCK(1001), "log [BBE] VPN_PPS: was down, stock adapters back",
                  "find iked 0", EV_RRM(1002));
}

static void t_on_marker_valid_down_stock_fails(void)
{
    fs_put_mt(FAILED, "", 200);
    fs_put_mt(BIN, "", 100);
    pids("vpn_pps", 1, 0);
    pids("iked", 1, 600);
    start_with_wifi(1);
    EXPECT_EVENTS("find vpn_pps 0", EV_PPS_STOCK(1001), "log [BBE] VPN_PPS: start output: --- " L_STOCK "\n",
                  "log [BBE] VPN_PPS: down, a reboot restores it", "find iked 0", EV_RRM(1002));
}

/* ---- the patched adapter cannot be linked ---- */
static void t_on_link_fails_running_untouched(void)
{
    g_link_ok = 0;
    pids("vpn_pps", 1, 500);
    pids("iked", 1, 600);
    start_with_wifi(1);
    EXPECT_EVENTS("find vpn_pps 0", "wifi_patches_link_epdg_adapter", "find iked 0", EV_RRM(1001));
    CHECK_STR("failed marker", fs_get(FAILED), NULL);
}

static void t_on_link_fails_down_starts_stock(void)
{
    g_link_ok = 0;
    pids("vpn_pps", 2, 0, 600);
    pids("iked", 1, 600);
    start_with_wifi(1);
    EXPECT_EVENTS("find vpn_pps 0", "wifi_patches_link_epdg_adapter", EV_PPS_STOCK(1001),
                  "log [BBE] VPN_PPS: was down, stock adapters back", "find iked 0", EV_RRM(1002));
    CHECK_STR("failed marker", fs_get(FAILED), NULL);
}

static void t_on_link_fails_down_stock_fails(void)
{
    g_link_ok = 0;
    pids("vpn_pps", 1, 0);
    pids("iked", 1, 600);
    start_with_wifi(1);
    EXPECT_EVENTS("find vpn_pps 0", "wifi_patches_link_epdg_adapter", EV_PPS_STOCK(1001),
                  "log [BBE] VPN_PPS: start output: --- " L_STOCK "\n",
                  "log [BBE] VPN_PPS: down, a reboot restores it", "find iked 0", EV_RRM(1002));
}

/* ---- stopping vpn_pps fails: nothing started, iked and ims_rrm still follow ---- */
static void t_on_stop_fails(void)
{
    g_slay_ret = -1;
    pids("vpn_pps", 1, 500);
    pids("iked", 1, 600);
    start_with_wifi(1);
    EXPECT_EVENTS("find vpn_pps 0", "wifi_patches_link_epdg_adapter", "slay vpn_pps 5000", "log [BBE] VPN_PPS: stop failed",
                  "find iked 0", EV_RRM(1001));
    CHECK_STR("failed marker", fs_get(FAILED), NULL);
    CHECK_STR("pid file", fs_get(PIDF), NULL);
}

/* ====================================================================================== */
/* Wi-Fi calling on: iked                                                                  */
/* ====================================================================================== */
static void t_iked_running_not_spawned(void)
{
    pids("vpn_pps", 1, 500);
    pids("iked", 1, 600);
    fs_put(PIDF, "500");
    start_with_wifi(1);
    EXPECT_EVENTS("find vpn_pps 0", "find iked 0", EV_RRM(1001));
}

static void t_iked_not_running_started(void)
{
    pids("vpn_pps", 1, 500);
    pids("iked", 2, 0, 700);
    fs_put(PIDF, "500");
    start_with_wifi(1);
    EXPECT_EVENTS("find vpn_pps 0", "find iked 0", EV_IKED(1001), "log [BBE] IKED: started", EV_RRM(1002));
    CHECK_STR("vpn-start.log", fs_get(VLOG), "--- iked\n");
}

/* The debug package ships data/iked-verbose: it selects iked patches (wifi_patches.c), and iked still logs at -v3. */
static void t_iked_verbose_file_v3(void)
{
    pids("vpn_pps", 1, 500);
    pids("iked", 2, 0, 700);
    fs_put(PIDF, "500");
    fs_put("/data/iked-verbose", "");
    start_with_wifi(1);
    EXPECT_EVENTS("find vpn_pps 0", "find iked 0", EV_IKED(1001), "log [BBE] IKED: started", EV_RRM(1002));
}

static void t_iked_spawn_error(void)
{
    g_spawn_err[1] = EPERM;
    pids("vpn_pps", 1, 500);
    pids("iked", 1, 0);
    fs_put(PIDF, "500");
    start_with_wifi(1);
    EXPECT_EVENTS("find vpn_pps 0", "find iked 0", EV_IKED_SPAWN, "log [BBE] IKED: start failed: Operation not permitted",
                  EV_IKED_RETRY, EV_IKED(1002), "log [BBE] IKED: exited at start",
                  "log [BBE] IKED: start output: --- iked\n--- iked\n", EV_RRM(1003));
}

static void t_iked_exits_at_start(void)
{
    g_wait_exits = 1;
    g_wait_status = 1 << 8;
    g_spawn_out[1] = "boom\n";
    pids("vpn_pps", 1, 500);
    pids("iked", 1, 0);
    fs_put(PIDF, "500");
    start_with_wifi(1);
    EXPECT_EVENTS("find vpn_pps 0", "find iked 0", EV_IKED(1001), "log [BBE] IKED: exited with status 1",
                  "log [BBE] IKED: exited at start", "log [BBE] IKED: start output: --- iked\nboom\n", EV_IKED_RETRY,
                  EV_IKED(1002), "log [BBE] IKED: exited with status 1", "log [BBE] IKED: exited at start",
                  "log [BBE] IKED: start output: --- iked\nboom\n--- iked\n", EV_RRM(1003));
}

static void t_iked_killed_by_signal(void)
{
    g_wait_exits = 1;
    g_wait_status = SIGKILL;
    pids("vpn_pps", 1, 500);
    pids("iked", 1, 0);
    fs_put(PIDF, "500");
    start_with_wifi(1);
    EXPECT_EVENTS("find vpn_pps 0", "find iked 0", EV_IKED(1001), "log [BBE] IKED: killed by signal 9",
                  "log [BBE] IKED: exited at start", "log [BBE] IKED: start output: --- iked\n", EV_IKED_RETRY,
                  EV_IKED(1002), "log [BBE] IKED: killed by signal 9", "log [BBE] IKED: exited at start",
                  "log [BBE] IKED: start output: --- iked\n--- iked\n", EV_RRM(1003));
}

static void t_iked_gone_but_not_reaped(void)
{
    pids("vpn_pps", 1, 500);
    pids("iked", 1, 0);
    fs_put(PIDF, "500");
    start_with_wifi(1);
    EXPECT_EVENTS("find vpn_pps 0", "find iked 0", EV_IKED(1001), "log [BBE] IKED: exited at start",
                  "log [BBE] IKED: start output: --- iked\n", EV_IKED_RETRY, EV_IKED(1002),
                  "log [BBE] IKED: exited at start", "log [BBE] IKED: start output: --- iked\n--- iked\n", EV_RRM(1003));
}

/* The first iked is gone at once (as after an install on Vodafone UA), the second stays. */
static void t_iked_second_try_works(void)
{
    pids("vpn_pps", 1, 500);
    pids("iked", 3, 0, 0, 700);
    fs_put(PIDF, "500");
    start_with_wifi(1);
    EXPECT_EVENTS("find vpn_pps 0", "find iked 0", EV_IKED(1001), "log [BBE] IKED: exited at start",
                  "log [BBE] IKED: start output: --- iked\n", EV_IKED_RETRY, EV_IKED(1002), "log [BBE] IKED: started",
                  EV_RRM(1003));
}

/* The start output in the log is its last 300 bytes: "--- iked\n" is 9, so 291 more is 300 whole. */
static void t_iked_output_exactly_300(void)
{
    g_spawn_out[1] = repeat("a", 291);
    pids("vpn_pps", 1, 500);
    pids("iked", 1, 0);
    fs_put(PIDF, "500");
    start_with_wifi(1);
    char want[400];
    snprintf(want, sizeof(want), "log [BBE] IKED: start output: --- iked\n%s", repeat("a", 291));
    int found = 0;
    for (int i = 0; i < g_nev; i++)
        found += strcmp(g_ev[i], want) == 0;
    CHECK_INT("whole text logged", found, 1);
}

static void t_iked_output_301_loses_first_byte(void)
{
    g_spawn_out[1] = repeat("a", 292);
    pids("vpn_pps", 1, 500);
    pids("iked", 1, 0);
    fs_put(PIDF, "500");
    start_with_wifi(1);
    char want[400];
    snprintf(want, sizeof(want), "log [BBE] IKED: start output: -- iked\n%s", repeat("a", 292));
    int found = 0;
    for (int i = 0; i < g_nev; i++)
        found += strcmp(g_ev[i], want) == 0;
    CHECK_INT("last 300 bytes logged", found, 1);
}

static void t_iked_output_long_keeps_tail(void)
{
    char out[500];
    snprintf(out, sizeof(out), "%s%s", repeat("x", 100), repeat("y", 300));
    g_spawn_out[1] = out;
    pids("vpn_pps", 1, 500);
    pids("iked", 1, 0);
    fs_put(PIDF, "500");
    start_with_wifi(1);
    char want[400];
    snprintf(want, sizeof(want), "log [BBE] IKED: start output: %s", repeat("y", 300));
    int found = 0;
    for (int i = 0; i < g_nev; i++)
        found += strcmp(g_ev[i], want) == 0;
    CHECK_INT("tail logged", found, 1);
}

/* ====================================================================================== */
/* Wi-Fi calling off                                                                       */
/* ====================================================================================== */
static void t_off_not_ours_no_profile_untouched(void)
{
    pids("vpn_pps", 1, 500);
    fs_put(CONF, CONF_CLEAN);
    start_with_wifi(0);
    EXPECT_EVENTS("find vpn_pps 0", EV_RRM(1001));
    CHECK_STR("conf", fs_get(CONF), CONF_CLEAN);
}

static void t_off_pid_file_names_another_pid(void)
{
    pids("vpn_pps", 1, 500);
    fs_put(PIDF, "499");
    fs_put(CONF, CONF_CLEAN);
    start_with_wifi(0);
    EXPECT_EVENTS("find vpn_pps 0", EV_RRM(1001));
    CHECK_STR("pid file", fs_get(PIDF), "499");
}

static void t_off_no_conf_file_untouched(void)
{
    pids("vpn_pps", 1, 500);
    start_with_wifi(0);
    EXPECT_EVENTS("find vpn_pps 0", EV_RRM(1001));
}

/* The profile is found by the exact text "owner":"RoveMgr". */
static void t_off_spaced_json_is_not_a_profile(void)
{
    pids("vpn_pps", 1, 500);
    fs_put(CONF, CONF_SPACED);
    start_with_wifi(0);
    EXPECT_EVENTS("find vpn_pps 0", EV_RRM(1001));
    CHECK_STR("conf", fs_get(CONF), CONF_SPACED);
}

static void t_off_ours_dropped(void)
{
    pids("vpn_pps", 3, 500, 0, 600);
    fs_put(PIDF, "500");
    fs_put(CONF, CONF_MIXED);
    start_with_wifi(0);
    EXPECT_EVENTS("find vpn_pps 0", "slay vpn_pps 5000", "unlink " PIDF, "slay iked 5000", "log [BBE] IKED: stopped",
                  EV_CONF_REPLACED, "log [BBE] VPN_PPS: ePDG profile removed",
                  "find vpn_pps 0", EV_PPS_STOCK(1001), "log [BBE] VPN_PPS: stock adapters back", EV_RRM(1002));
    CHECK_STR("conf", fs_get(CONF), CONF_CLEAN);
    CHECK_STR("pid file", fs_get(PIDF), NULL);
    CHECK_STR("vpn-start.log", fs_get(VLOG), "--- " L_STOCK "\n");
}

/* Another vpn_pps came up meanwhile: no stock one is started. */
static void t_off_ours_dropped_other_vpn_pps_running(void)
{
    pids("vpn_pps", 2, 500, 700);
    fs_put(PIDF, "500");
    fs_put(CONF, CONF_MIXED);
    start_with_wifi(0);
    EXPECT_EVENTS("find vpn_pps 0", "slay vpn_pps 5000", "unlink " PIDF, "slay iked 5000", "log [BBE] IKED: stopped",
                  EV_CONF_REPLACED, "log [BBE] VPN_PPS: ePDG profile removed",
                  "find vpn_pps 0", EV_RRM(1001));
}

static void t_off_ours_slay_found_none_continues(void)
{
    g_slay_ret = 0;
    pids("vpn_pps", 3, 500, 0, 600);
    fs_put(PIDF, "500");
    fs_put(CONF, CONF_MIXED);
    start_with_wifi(0);
    EXPECT_EVENTS("find vpn_pps 0", "slay vpn_pps 5000", "unlink " PIDF, "slay iked 5000",
                  EV_CONF_REPLACED, "log [BBE] VPN_PPS: ePDG profile removed",
                  "find vpn_pps 0", EV_PPS_STOCK(1001), "log [BBE] VPN_PPS: stock adapters back", EV_RRM(1002));
}

static void t_off_ours_stop_fails(void)
{
    g_slay_ret = -1;
    pids("vpn_pps", 1, 500);
    fs_put(PIDF, "500");
    fs_put(CONF, CONF_MIXED);
    start_with_wifi(0);
    EXPECT_EVENTS("find vpn_pps 0", "slay vpn_pps 5000", "log [BBE] VPN_PPS: stop failed", EV_RRM(1001));
    CHECK_STR("conf", fs_get(CONF), CONF_MIXED);
    CHECK_STR("pid file", fs_get(PIDF), "500");
}

static void t_off_ours_waits_for_status_object(void)
{
    fs_put(STATUS, "");
    g_status_gone_after = 2;
    pids("vpn_pps", 3, 500, 0, 600);
    fs_put(PIDF, "500");
    fs_put(CONF, CONF_CLEAN);
    start_with_wifi(0);
    EXPECT_EVENTS("find vpn_pps 0", "slay vpn_pps 5000", "usleep 100000", "usleep 100000", "unlink " PIDF, "slay iked 5000", "log [BBE] IKED: stopped",
                  "find vpn_pps 0", EV_PPS_STOCK(1001), "log [BBE] VPN_PPS: stock adapters back", EV_RRM(1002));
}

/* Ours, but the profile is already gone from the file: no rewrite, no log about it. */
static void t_off_ours_profile_already_gone(void)
{
    pids("vpn_pps", 3, 500, 0, 600);
    fs_put(PIDF, "500");
    fs_put(CONF, CONF_CLEAN);
    start_with_wifi(0);
    EXPECT_EVENTS("find vpn_pps 0", "slay vpn_pps 5000", "unlink " PIDF, "slay iked 5000", "log [BBE] IKED: stopped", "find vpn_pps 0", EV_PPS_STOCK(1001),
                  "log [BBE] VPN_PPS: stock adapters back", EV_RRM(1002));
    CHECK_STR("conf", fs_get(CONF), CONF_CLEAN);
}

static void t_off_ours_stock_start_fails(void)
{
    pids("vpn_pps", 3, 500, 0, 0);
    fs_put(PIDF, "500");
    fs_put(CONF, CONF_MIXED);
    start_with_wifi(0);
    EXPECT_EVENTS("find vpn_pps 0", "slay vpn_pps 5000", "unlink " PIDF, "slay iked 5000", "log [BBE] IKED: stopped",
                  EV_CONF_REPLACED, "log [BBE] VPN_PPS: ePDG profile removed",
                  "find vpn_pps 0", EV_PPS_STOCK(1001), "log [BBE] VPN_PPS: start output: --- " L_STOCK "\n",
                  "log [BBE] VPN_PPS: down, a reboot restores it", EV_RRM(1002));
}

/* Pinned: a running vpn_pps that is not ours still has the profile dropped from the file; it is not stopped. */
static void t_off_not_ours_running_with_profile_rewrites(void)
{
    pids("vpn_pps", 2, 500, 500);
    fs_put(CONF, CONF_MIXED);
    start_with_wifi(0);
    EXPECT_EVENTS("find vpn_pps 0", EV_CONF_REPLACED,
                  "log [BBE] VPN_PPS: ePDG profile removed", "find vpn_pps 0", EV_RRM(1001));
    CHECK_STR("conf", fs_get(CONF), CONF_CLEAN);
}

static void t_off_down_with_profile_rewrites_and_starts_stock(void)
{
    pids("vpn_pps", 3, 0, 0, 600);
    fs_put(CONF, CONF_MIXED);
    start_with_wifi(0);
    EXPECT_EVENTS("find vpn_pps 0", EV_CONF_REPLACED,
                  "log [BBE] VPN_PPS: ePDG profile removed", "find vpn_pps 0", EV_PPS_STOCK(1001),
                  "log [BBE] VPN_PPS: stock adapters back", EV_RRM(1002));
    CHECK_STR("conf", fs_get(CONF), CONF_CLEAN);
}

/* ---- the file fills the read buffer: never rewritten ---- */
static void conf_big(int size, int expect_rewrite)
{
    const char *first = "{\"owner\":\"RoveMgr\"}\n";
    char *conf = malloc(70100);
    snprintf(conf, 70100, "%s%s", first, repeat("x", size - (int)strlen(first)));
    pids("vpn_pps", 3, 0, 0, 600);
    fs_put(CONF, conf);
    start_with_wifi(0);
    if (expect_rewrite)
    {
        EXPECT_EVENTS("find vpn_pps 0", EV_CONF_REPLACED,
                      "log [BBE] VPN_PPS: ePDG profile removed", "find vpn_pps 0", EV_PPS_STOCK(1001),
                      "log [BBE] VPN_PPS: stock adapters back", EV_RRM(1002));
        CHECK_STR("conf", fs_get(CONF), repeat("x", size - (int)strlen(first)));
    }
    else
    {
        EXPECT_EVENTS("find vpn_pps 0", "find vpn_pps 0", EV_PPS_STOCK(1001),
                      "log [BBE] VPN_PPS: stock adapters back", EV_RRM(1002));
        CHECK_STR("conf", fs_get(CONF), conf);
    }
}
static void t_off_conf_65534_is_rewritten(void) { conf_big(65534, 1); }
static void t_off_conf_65535_fills_buffer_not_rewritten(void) { conf_big(65535, 0); }
static void t_off_conf_70000_not_rewritten(void) { conf_big(70000, 0); }

static void t_off_all_lines_dropped_leaves_empty_file(void)
{
    pids("vpn_pps", 3, 0, 0, 600);
    fs_put(CONF, "{\"owner\":\"RoveMgr\"}\n");
    start_with_wifi(0);
    EXPECT_EVENTS("find vpn_pps 0", EV_CONF_REPLACED,
                  "log [BBE] VPN_PPS: ePDG profile removed", "find vpn_pps 0", EV_PPS_STOCK(1001),
                  "log [BBE] VPN_PPS: stock adapters back", EV_RRM(1002));
    CHECK_STR("conf", fs_get(CONF), "");
}

/* A failed write leaves the file as it was. */
static void t_off_conf_replace_fails(void)
{
    g_replace_fail = 1;
    pids("vpn_pps", 3, 0, 0, 600);
    fs_put(CONF, CONF_MIXED);
    start_with_wifi(0);
    EXPECT_EVENTS("find vpn_pps 0", "replace " CONF " 0640",
                  "log [BBE] VPN_PPS: could not remove the ePDG profile", "find vpn_pps 0", EV_PPS_STOCK(1001),
                  "log [BBE] VPN_PPS: stock adapters back", EV_RRM(1002));
    CHECK_STR("conf", fs_get(CONF), CONF_MIXED);
}

/* The profile is gone, but the file may now have the daemon's owner. */
static void t_off_conf_chown_fails(void)
{
    g_chown_fail = 1;
    pids("vpn_pps", 3, 0, 0, 600);
    fs_put(CONF, CONF_MIXED);
    start_with_wifi(0);
    EXPECT_EVENTS("find vpn_pps 0", EV_CONF_REPLACED,
                  "log [BBE] VPN_PPS: could not remove the ePDG profile", "find vpn_pps 0", EV_PPS_STOCK(1001),
                  "log [BBE] VPN_PPS: stock adapters back", EV_RRM(1002));
    CHECK_STR("conf", fs_get(CONF), CONF_CLEAN);
}

/* ---- vpn_pps down, not ours, no profile ---- */
static void t_off_down_no_profile_no_adapter_nothing(void)
{
    pids("vpn_pps", 1, 0);
    fs_put(CONF, CONF_CLEAN);
    start_with_wifi(0);
    EXPECT_EVENTS("find vpn_pps 0", EV_RRM(1001));
}

static void t_off_down_no_conf_no_adapter_nothing(void)
{
    pids("vpn_pps", 1, 0);
    start_with_wifi(0);
    EXPECT_EVENTS("find vpn_pps 0", EV_RRM(1001));
}

static void t_off_down_no_profile_adapter_present_starts_stock(void)
{
    fs_put(ADAPTER, "");
    pids("vpn_pps", 3, 0, 0, 600);
    fs_put(CONF, CONF_CLEAN);
    start_with_wifi(0);
    EXPECT_EVENTS("find vpn_pps 0", "find vpn_pps 0", EV_PPS_STOCK(1001), "log [BBE] VPN_PPS: stock adapters back",
                  EV_RRM(1002));
    CHECK_STR("conf", fs_get(CONF), CONF_CLEAN);
}

static void t_off_down_no_conf_adapter_present_starts_stock(void)
{
    fs_put(ADAPTER, "");
    pids("vpn_pps", 3, 0, 0, 600);
    start_with_wifi(0);
    EXPECT_EVENTS("find vpn_pps 0", "find vpn_pps 0", EV_PPS_STOCK(1001), "log [BBE] VPN_PPS: stock adapters back",
                  EV_RRM(1002));
}

static void t_off_down_adapter_present_stock_fails(void)
{
    fs_put(ADAPTER, "");
    pids("vpn_pps", 1, 0);
    start_with_wifi(0);
    EXPECT_EVENTS("find vpn_pps 0", "find vpn_pps 0", EV_PPS_STOCK(1001),
                  "log [BBE] VPN_PPS: start output: --- " L_STOCK "\n",
                  "log [BBE] VPN_PPS: down, a reboot restores it", EV_RRM(1002));
}

/* The adapter copy only matters when vpn_pps is down. */
static void t_off_running_adapter_present_untouched(void)
{
    fs_put(ADAPTER, "");
    pids("vpn_pps", 1, 500);
    fs_put(CONF, CONF_CLEAN);
    start_with_wifi(0);
    EXPECT_EVENTS("find vpn_pps 0", EV_RRM(1001));
}

/* ====================================================================================== */
/* The ims_rrm spawn                                                                       */
/* ====================================================================================== */
static void t_rrm_log_open_fails(void)
{
    g_open_fail = RRMLOG;
    pids("vpn_pps", 1, 500);
    start_with_wifi(0);
    EXPECT_EVENTS("find vpn_pps 0", EV_IPSEC_CLEAR, EV_RRM_LOG, EV_RRM_ATTR, "ims_patch_rrm_binary",
                  EV_RRM_SPAWN, "verbose Spawned ims_rrm successfully with PID 1001");
}

static void t_rrm_spawn_fails(void)
{
    g_spawn_err[1] = ENOENT;
    pids("vpn_pps", 1, 500);
    start_with_wifi(0);
    EXPECT_EVENTS("find vpn_pps 0", EV_RRM_OPEN, EV_RRM_ATTR, "ims_patch_rrm_binary", EV_RRM_SPAWN,
                  "verbose Failed to spawn ims_rrm process, error: 2", "close 50");
}

/* The second start reaps the first ims_rrm child (nobody waits on it otherwise). */
static void t_rrm_second_start_reaps_first(void)
{
    pids("vpn_pps", 1, 500);
    start_with_wifi(0);
    CHECK_INT("events after first", g_nev, 15);
    g_nev = 0;
    start_with_wifi(0);
    EXPECT_EVENTS("find vpn_pps 0", EV_RRM_OPEN, EV_RRM_ATTR, "ims_patch_rrm_binary", "waitpid 1001 NULL WNOHANG",
                  EV_RRM_SPAWN, "verbose Spawned ims_rrm successfully with PID 1002", "close 50");
}

/* An ims_rrm that is still running may be using its SAs: they are left alone. */
static void t_rrm_running_keeps_ipsec(void)
{
    pids("vpn_pps", 1, 500);
    pids("ims_rrm", 1, 700);
    start_with_wifi(0);
    EXPECT_EVENTS("find vpn_pps 0", "find ims_rrm 0", EV_RRM_LOG, "fa adddup2 50 1", "fa adddup2 50 2", "fa addclose 50",
                  EV_RRM_ATTR, "ims_patch_rrm_binary", EV_RRM_SPAWN, "verbose Spawned ims_rrm successfully with PID 1001",
                  "close 50");
}

/* A start that failed to spawn leaves nothing to reap. */
static void t_rrm_second_start_after_failed_spawn_reaps_nothing(void)
{
    g_spawn_err[1] = ENOENT;
    pids("vpn_pps", 1, 500);
    start_with_wifi(0);
    g_nev = 0;
    start_with_wifi(0);
    EXPECT_EVENTS("find vpn_pps 0", EV_RRM_OPEN, EV_RRM_ATTR, "ims_patch_rrm_binary", EV_RRM_SPAWN,
                  "verbose Spawned ims_rrm successfully with PID 1002", "close 50");
}

/* NAT-T tag fix: the io-pkt module is mounted with its option, and the outcome logged */
#define NATT_MAP "capture pidin -p io-pkt-v6-hc mem 2>/dev/null | grep -e io-pkt -e volte-natt"
static void t_natt_fix_on(void)
{
    wifi_epdg_vpn_natt_fix();
    EXPECT_EVENTS(NATT_MAP, "run [mount][-T][io-pkt][-o][natt][/init/devnp-volte-natt3.so] log=" RUNP "/natt.log",
                  "log [BBE] NATT_FIX: on");
}
static void t_natt_fix_failed(void)
{
    g_run_ret = 1;
    wifi_epdg_vpn_natt_fix();
    EXPECT_EVENTS(NATT_MAP, "run [mount][-T][io-pkt][-o][natt][/init/devnp-volte-natt3.so] log=" RUNP "/natt.log",
                  "log [BBE] NATT_FIX: failed");
}
/* data/crypto-iv: the other mount option, then a read-only mount that says whether the driver took it */
#define NATT_IV_RUN "run [mount][-T][io-pkt][-o][natt-iv][/init/devnp-volte-natt3.so] log=" RUNP "/natt.log"
#define NATT_IV_STATUS "run [mount][-T][io-pkt][-o][iv-status][/init/devnp-volte-natt3.so] log=(null)"
static void t_natt_fix_own_iv(void)
{
    fs_put("/data/crypto-iv", "");
    wifi_epdg_vpn_natt_fix();
    EXPECT_EVENTS(NATT_MAP, NATT_IV_RUN, NATT_IV_STATUS, "log [BBE] NATT_FIX: on, stock crypto with own IVs");
}
static void t_natt_fix_own_iv_mount_failed(void)
{
    fs_put("/data/crypto-iv", "");
    g_run_ret = 1;
    wifi_epdg_vpn_natt_fix();
    EXPECT_EVENTS(NATT_MAP, NATT_IV_RUN, "log [BBE] NATT_FIX: failed");
}
/* The module did not recognise the driver and moved the algorithms instead: the log says so. */
static void t_natt_fix_own_iv_fell_back(void)
{
    fs_put("/data/crypto-iv", "");
    g_run_ret_later = 1;
    wifi_epdg_vpn_natt_fix();
    EXPECT_EVENTS(NATT_MAP, NATT_IV_RUN, NATT_IV_STATUS,
                  "log [BBE] NATT_FIX: on, crypto moved to swcr (driver not recognised)");
}
/* Already in io-pkt (as pidin truncates the name): never mounted again. */
static void t_natt_fix_already_loaded(void)
{
    g_capture_text = "            evnp-volte-natt.so @355ff000             4096  4096\n";
    wifi_epdg_vpn_natt_fix();
    EXPECT_EVENTS(NATT_MAP, "log [BBE] NATT_FIX: already loaded");
}
/* The module of an earlier build (other file name) is still in io-pkt after an update: same answer. */
static void t_natt_fix_older_revision_loaded(void)
{
    g_capture_text = "            vnp-volte-natt3.so @355ff000             4096  4096\n";
    wifi_epdg_vpn_natt_fix();
    EXPECT_EVENTS(NATT_MAP, "log [BBE] NATT_FIX: already loaded");
}
static void t_natt_fix_map_unreadable(void)
{
    g_capture_text = NULL;
    wifi_epdg_vpn_natt_fix();
    EXPECT_EVENTS(NATT_MAP, "log [BBE] NATT_FIX: io-pkt map unreadable, not loaded");
}

int main(void)
{
    RUN(t_natt_fix_on);
    RUN(t_natt_fix_failed);
    RUN(t_natt_fix_own_iv);
    RUN(t_natt_fix_own_iv_mount_failed);
    RUN(t_natt_fix_own_iv_fell_back);
    RUN(t_natt_fix_already_loaded);
    RUN(t_natt_fix_older_revision_loaded);
    RUN(t_natt_fix_map_unreadable);
    RUN(t_on_ours_running_no_restart);
    RUN(t_on_ours_pid_file_with_newline);
    RUN(t_on_ours_older_than_install_restarts);
    RUN(t_on_ours_other_login_settings_restarts);
    RUN(t_on_ours_settings_gone_restarts);
    RUN(t_on_ours_same_login_settings_no_restart);
    RUN(t_on_running_no_pid_file_restarts);
    RUN(t_on_running_other_pid_in_file_restarts);
    RUN(t_on_running_garbage_pid_file_restarts);
    RUN(t_on_slay_found_none_continues);
    RUN(t_on_marker_older_than_binary_retries);
    RUN(t_on_stale_status_wait);
    RUN(t_on_stale_status_never_goes);
    RUN(t_on_down_no_marker_starts_epdg_without_slay);
    RUN(t_on_epdg_fails_stock_back);
    RUN(t_on_epdg_fails_stock_fails_too);
    RUN(t_on_epdg_spawn_error);
    RUN(t_on_epdg_exits_with_status);
    RUN(t_on_epdg_killed_by_signal);
    RUN(t_on_started_child_exited_is_quiet);
    RUN(t_on_marker_newer_running_nothing);
    RUN(t_on_marker_same_age_as_binary_counts);
    RUN(t_on_marker_binary_missing_retries);
    RUN(t_on_old_marker_ignored);
    RUN(t_on_marker_newer_running_ours_nothing);
    RUN(t_on_marker_valid_down_starts_stock);
    RUN(t_on_marker_valid_down_stock_fails);
    RUN(t_on_link_fails_running_untouched);
    RUN(t_on_link_fails_down_starts_stock);
    RUN(t_on_link_fails_down_stock_fails);
    RUN(t_on_stop_fails);
    RUN(t_iked_running_not_spawned);
    RUN(t_iked_not_running_started);
    RUN(t_iked_verbose_file_v3);
    RUN(t_iked_spawn_error);
    RUN(t_iked_exits_at_start);
    RUN(t_iked_killed_by_signal);
    RUN(t_iked_gone_but_not_reaped);
    RUN(t_iked_second_try_works);
    RUN(t_iked_output_exactly_300);
    RUN(t_iked_output_301_loses_first_byte);
    RUN(t_iked_output_long_keeps_tail);
    RUN(t_off_not_ours_no_profile_untouched);
    RUN(t_off_pid_file_names_another_pid);
    RUN(t_off_no_conf_file_untouched);
    RUN(t_off_spaced_json_is_not_a_profile);
    RUN(t_off_ours_dropped);
    RUN(t_off_ours_dropped_other_vpn_pps_running);
    RUN(t_off_ours_slay_found_none_continues);
    RUN(t_off_ours_stop_fails);
    RUN(t_off_ours_waits_for_status_object);
    RUN(t_off_ours_profile_already_gone);
    RUN(t_off_ours_stock_start_fails);
    RUN(t_off_not_ours_running_with_profile_rewrites);
    RUN(t_off_down_with_profile_rewrites_and_starts_stock);
    RUN(t_off_conf_65534_is_rewritten);
    RUN(t_off_conf_65535_fills_buffer_not_rewritten);
    RUN(t_off_conf_70000_not_rewritten);
    RUN(t_off_all_lines_dropped_leaves_empty_file);
    RUN(t_off_conf_replace_fails);
    RUN(t_off_conf_chown_fails);
    RUN(t_off_down_no_profile_no_adapter_nothing);
    RUN(t_off_down_no_conf_no_adapter_nothing);
    RUN(t_off_down_no_profile_adapter_present_starts_stock);
    RUN(t_off_down_no_conf_adapter_present_starts_stock);
    RUN(t_off_down_adapter_present_stock_fails);
    RUN(t_off_running_adapter_present_untouched);
    RUN(t_rrm_log_open_fails);
    RUN(t_rrm_spawn_fails);
    RUN(t_rrm_second_start_reaps_first);
    RUN(t_rrm_running_keeps_ipsec);
    RUN(t_rrm_second_start_after_failed_spawn_reaps_nothing);
    printf("%d of %d scenarios failed\n", g_failed, g_run);
    if (!g_failed)
        printf("wifi_epdg_vpn: all ok\n");
    return g_failed ? 1 : 0;
}
