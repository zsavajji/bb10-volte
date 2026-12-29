/* Characterization test for main() in src/daemon_main.c: the command line, the actions and the
 * order of the startup steps.
 *
 * It pins today's behaviour so the file can be split without changing it. It only calls main()
 * (renamed daemon_main) and the public globals of daemon_monitor.h. Every neighbour module and the
 * libc calls main() makes are replaced by fakes that record one event line each; the trace of a
 * scenario is compared whole. Queries (is it connected, is VoLTE off, ...) are scripted, never
 * traced. Each scenario runs in a forked child: getopt's state and the signal handlers start fresh.
 *
 * Build and run (from the repo root):
 *   cc -std=gnu99 -Wall -Wno-unused-function -Isrc -Itests/qnx tests/test_daemon_startup.c -o build/test_daemon_startup && ./build/test_daemon_startup
 */
#include "daemon_fake.h"
#include <devctl.h>
#include <sys/procfs.h>

/* ---- The libc calls main() makes, scripted and recorded ---- */
static long g_open_max = 3; /* descriptors from 3 up are closed: none by default */
static int g_proc_fd = 77; /* what open("/proc/self/as") gives; -1 fails */
static int g_devctl_ret; /* EOK */
static unsigned g_appid = 1; /* appid the process sees: 1 is boot */
static int g_attr_init_ret, g_setx_ret, g_spawn_ret;
static int g_kill_ret;
static gid_t g_gid = 5, g_egid = 5;
static int g_setregid_ret;
static int g_xml_exists; /* access(g_ims_xml_path) */

static long fake_sysconf(int name)
{
    if (name != _SC_OPEN_MAX)
        ev("sysconf_unexpected %d", name);
    return g_open_max;
}
static int fake_close(int fd)
{
    ev("close %d", fd);
    return 0;
}
static const char *signame(int sig)
{
    switch (sig)
    {
    case SIGUSR1: return "USR1";
    case SIGHUP: return "HUP";
    case SIGTERM: return "TERM";
    default: return "OTHER";
    }
}
static int fake_kill(pid_t pid, int sig)
{
    ev("kill %d %s", (int)pid, signame(sig));
    return g_kill_ret;
}
static int fake_setenv(const char *name, const char *value, int overwrite)
{
    ev("setenv %s=%s overwrite=%d", name, value, overwrite);
    return setenv(name, value, overwrite);
}
static gid_t fake_getgid(void) { return g_gid; }
static gid_t fake_getegid(void) { return g_egid; }
static int fake_setregid(gid_t r, gid_t e)
{
    ev("setregid %d %d", (int)r, (int)e);
    return g_setregid_ret;
}
static int fake_open(const char *path, int flags, ...)
{
    if (strcmp(path, "/proc/self/as") != 0 || flags != O_RDONLY)
        ev("open_unexpected %s %d", path, flags);
    return g_proc_fd;
}
static void fake_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void fake_printf(const char *fmt, ...)
{
    char text[400];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    ev("stdout %s", esc(text));
}
static unsigned fake_sleep(unsigned s)
{
    ev("sleep %u", s);
    return 0;
}
static int fake_access(const char *path, int mode);
static void fake_exit(int code)
{
    ev("_exit %d", code);
    longjmp(g_exit_jmp, 1);
}
static int fake_attr_init(posix_spawnattr_t *a)
{
    (void)a;
    ev("spawnattr_init");
    return g_attr_init_ret;
}
static int fake_attr_destroy(posix_spawnattr_t *a)
{
    (void)a;
    ev("spawnattr_destroy");
    return 0;
}
static int fake_spawn(pid_t *pid, const char *path, const void *fa, const void *attr, char *const argv[], char *const envp[])
{
    (void)pid;
    (void)fa;
    (void)attr;
    char line[400];
    int off = snprintf(line, sizeof(line), "spawn %s ", path);
    for (int i = 0; argv[i]; i++)
        off += snprintf(line + off, sizeof(line) - off, "[%s]", argv[i]);
    ev("%s env=%s", line, envp == environ ? "inherit" : "other");
    return g_spawn_ret;
}

#define sysconf(n) fake_sysconf(n)
#define close(fd) fake_close(fd)
#define kill(p, s) fake_kill(p, s)
#define setenv(n, v, o) fake_setenv(n, v, o)
#define getgid() fake_getgid()
#define getegid() fake_getegid()
#define setregid(r, e) fake_setregid(r, e)
#define open(p, ...) fake_open(p, __VA_ARGS__)
#define printf(...) fake_printf(__VA_ARGS__)
#define sleep(s) fake_sleep(s)
#define access(p, m) fake_access(p, m)
#define _exit(c) fake_exit(c)
#define posix_spawnattr_init(a) fake_attr_init(a)
#define posix_spawnattr_destroy(a) fake_attr_destroy(a)
#define posix_spawn(pid, path, fa, attr, argv, envp) fake_spawn(pid, path, fa, attr, argv, envp)

#define main daemon_main
#include "../src/daemon_main.c"
#undef main
#include "../src/daemon_startup.c"
#include "../src/platform_lifecycle.c"

#undef sysconf
#undef close
#undef kill
#undef setenv
#undef getgid
#undef getegid
#undef setregid
#undef open
#undef printf
#undef sleep
#undef access
#undef _exit
#undef posix_spawnattr_init
#undef posix_spawnattr_destroy
#undef posix_spawn

/* ---- The neighbour modules ---- */
int g_verbose;
char g_init_path[512] = "/init";
char g_data_path[512] = "/data";
sim_identity_t g_sim = {"262", "01", "", 0};
char g_ims_xml_path[256] = "/var/ims/carrier/imsconfig_70.xml";
int g_wifi_calling;
volatile int g_lte_monitor_running; /* unused: daemon_monitor.h only declares it */

static int g_connected, g_incoming[3] = {0, 0, 0}, g_voice_off, g_daemon_pid;
static dial_selection_t g_selection = DIAL_SELECT_AUTO;
static int g_wc[2] = {1, 1}, g_wc_n;
static int g_push_ret, g_axml_ret = 1, g_refresh_ret, g_run_ret, g_wifi_decided;
static int g_start_ims_n; /* ims_status_incoming_ready() answers g_incoming[ims_service_start calls so far] */
static int g_self_test_ret, g_voice_self_test_ret, g_berry_check_ret;
static void (*g_ready_hook)(void);
static pid_t g_sender_pid;

static int fake_access(const char *path, int mode)
{
    if (strcmp(path, g_ims_xml_path) != 0 || mode != F_OK)
        ev("access_unexpected %s %d", path, mode);
    return g_xml_exists ? 0 : -1;
}

int devctl(int fd, int dcmd, void *data, size_t n, int *info)
{
    (void)info;
    if (fd != 77 || dcmd != DCMD_PROC_INFO || n != sizeof(debug_process_t))
        ev("devctl_unexpected %d %d %zu", fd, dcmd, n);
    ((debug_process_t *)data)->appid = g_appid;
    return g_devctl_ret;
}
int posix_spawnattr_setxflags(posix_spawnattr_t *attr, uint32_t flags)
{
    (void)attr;
    char b[96] = "";
    uint32_t rest = flags;
    if (flags & POSIX_SPAWN_NEWAPP)
        strcat(b, "NEWAPP|"), rest &= ~(uint32_t)POSIX_SPAWN_NEWAPP;
    if (flags & POSIX_SPAWN_SETSID)
        strcat(b, "SETSID|"), rest &= ~(uint32_t)POSIX_SPAWN_SETSID;
    if (flags & POSIX_SPAWN_NOZOMBIE)
        strcat(b, "NOZOMBIE|"), rest &= ~(uint32_t)POSIX_SPAWN_NOZOMBIE;
    if (rest)
        strcat(b, "OTHER|");
    b[strlen(b) ? strlen(b) - 1 : 0] = '\0';
    ev("spawnattr_setxflags %s", b);
    return g_setx_ret;
}

void exe_name_signal_safe(pid_t pid, char *out, size_t size)
{
    g_sender_pid = pid; /* no event: runs inside a signal handler */
    snprintf(out, size, "fake-exe");
}
void init_slog2_logging(const char *name) { ev("init_slog2_logging %s", name); }
void init_addon_paths(void) { ev("init_addon_paths"); }
void radio_power_restore(void) { ev("radio_power_restore"); }
int mkdir_p(const char *path, mode_t mode)
{
    ev("mkdir %s %04o", path, (unsigned)mode);
    return 0;
}
int append_file(const char *path, const char *text)
{
    ev("append %s %s", path, esc(text));
    return 0;
}
int daemon_indicator_pid(void) { return g_daemon_pid; }
void ims_stats_reset(void) { ev("ims_stats_reset"); }
void ims_stats_export_to_file(void) { ev("ims_stats_export_to_file"); }
int daemon_handover_flag_send(const char *apn, int flag) { (void)apn; (void)flag; return 0; }
int modem_log_print_files(char *const paths[], int n)
{
    (void)paths;
    (void)n;
    return 0;
}
void ims_stats_print_cli(void) { ev("ims_stats_print_cli"); }
int daemon_self_test_ims_status(void)
{
    ev("daemon_self_test_ims_status");
    return g_self_test_ret;
}
int daemon_self_test_voice_flag_and_routes(void)
{
    ev("daemon_self_test_voice_flag_and_routes");
    return g_voice_self_test_ret;
}
int daemon_indicator_check(void)
{
    ev("daemon_indicator_check");
    return g_berry_check_ret;
}
/* Changes nothing outside the process, so no event: it only keeps the pointer and how many events
   had happened by then. */
static void (*g_idle_hook)(void);
static int g_idle_hook_at = -1;
void ims_registration_set_idle_hook(void (*hook)(void))
{
    g_idle_hook = hook;
    g_idle_hook_at = g_nev;
}
static int g_busy_polls, g_flag_checks;
void app_requests_poll_busy(void) { g_busy_polls++; }
void daemon_handover_flag_check(void) { g_flag_checks++; }
void daemon_ready_check(void)
{
    ev("daemon_ready_check");
    if (g_ready_hook)
        g_ready_hook();
}
int ims_status_registered(void) { return g_connected; }
int ims_status_incoming_ready(void) { return g_incoming[g_start_ims_n < 2 ? g_start_ims_n : 2]; }
int dial_state_voice_off(void) { return g_voice_off; }
dial_selection_t dial_state_selection(void) { return g_selection; }
int carrier_publish_refresh_list(int force)
{
    ev("carrier_publish_refresh_list %d", force);
    return g_refresh_ret;
}
void carrier_publish_link_list(void) { ev("carrier_publish_link_list"); }
int daemon_ready_wait(void) { ev("daemon_ready_wait"); return 0; }
bool wifi_calling_decide(bool lookup)
{
    ev("wifi_calling_decide %d", lookup);
    g_wifi_calling = g_wifi_decided;
    return g_wifi_calling;
}
void ims_service_enable_crypto_provider(void) { ev("ims_service_enable_crypto_provider"); }
void app_requests_init(void) { ev("app_requests_init"); }
void ims_dca_write(void) { ev("ims_dca_write"); }
int ims_dca_push(void)
{
    ev("ims_dca_push");
    return g_push_ret;
}
int carrier_publish_apply(void)
{
    ev("carrier_publish_apply");
    return g_axml_ret;
}
int carrier_publish_reload(void)
{
    ev("carrier_publish_reload");
    return g_axml_ret;
}
void ims_service_stop(void) { ev("ims_service_stop"); }
void ims_tunnel_close(void) { ev("ims_tunnel_close"); }
void ims_tunnel_restore_wifi(void) {}
void ims_service_start(void)
{
    ev("ims_service_start");
    g_start_ims_n++;
}
void ims_service_allow_provisioning(void) { ev("ims_service_allow_provisioning"); }
void wifi_epdg_vpn_natt_fix(void) { ev("wifi_epdg_vpn_natt_fix"); }
int wifi_alias_raise(void) { ev("wifi_alias_raise"); return 0; }
int wifi_alias_repair(void)
{
    ev("wifi_alias_repair");
    return 0;
}
int wifi_alias_add_fib(void)
{
    ev("wifi_alias_add_fib");
    return 0;
}
void daemon_indicator_start(void) { ev("daemon_indicator_start"); }
void daemon_indicator_stop(void) { ev("daemon_indicator_stop"); }
void daemon_indicator_hide_wifi_calling(void) { ev("daemon_indicator_hide_wifi_calling"); }
void daemon_monitor_start(void) { ev("daemon_monitor_start"); }
int ims_registration_wait(void)
{
    ev("ims_registration_wait");
    return g_wc[g_wc_n < 1 ? g_wc_n++ : 1];
}
void daemon_monitor_exit_if_stopped(void) { ev("daemon_monitor_exit_if_stopped"); }
void ims_registration_configure_epdg(void) { ev("ims_registration_configure_epdg"); }
int daemon_monitor_run_until_stopped(int with_berry)
{
    ev("daemon_monitor_run_until_stopped %d", with_berry);
    return g_run_ret;
}

/* ---- Running main() ---- */
#define END NULL
static int g_ret = -1000;

/* argv is NULL-terminated. Returns main's value, or -1000 when it ended in an exit. */
static int go(const char *a0, ...)
{
    char *argv[16];
    int argc = 0;
    va_list ap;
    va_start(ap, a0);
    for (const char *a = a0; a; a = va_arg(ap, const char *))
        argv[argc++] = (char *)a;
    va_end(ap);
    argv[argc] = NULL;
    opterr = 0; /* keep getopt's own complaint off stderr */
    g_ret = -1000;
    if (setjmp(g_exit_jmp) == 0)
    {
        g_ret = daemon_main(argc, argv);
        ev("return %d", g_ret);
    }
    return g_ret;
}

#define LDP "/base/usr/lib:/base/lib:/proc/boot:/base/lib/dll:/base/usr/lib/qt4/lib:/radio/lib:/radio/lib/dll:/radio/usr/lib"
#define OPEN_FD "init_slog2_logging bb10_volte"
#define PRE OPEN_FD, "init_addon_paths", "setenv LD_LIBRARY_PATH=" LDP " overwrite=1", "mkdir /var/tmp/bb10-volte 0755"
/* An enable run up to settings init, appid 1 */
#define EN_PRE PRE, "close 77", "radio_power_restore", "carrier_publish_link_list", "daemon_ready_wait", "wifi_calling_decide 1", "carrier_publish_refresh_list 0", "ims_service_enable_crypto_provider", "app_requests_init"
#define EN_PRE_N 12 /* events in EN_PRE */
#define APPEND "append /pps/services/escreens/config voice_domain_preference_EUTRAN_override::5\\n"
#define APPLYING "log [BBE] APPLYING", "ims_tunnel_close", "ims_dca_write", "ims_service_allow_provisioning", "ims_dca_push"
#define MONITOR_END "daemon_monitor_start", "daemon_monitor_run_until_stopped 1", "return 0"
#define ALREADY "carrier_publish_apply", "daemon_indicator_start", "daemon_monitor_start", "log [BBE] ALREADY_CONNECTED", "daemon_monitor_run_until_stopped 1", "return 0"
#define USAGE                                                                                         \
    "stdout Usage: ims_manager [options]\\n",                                                         \
    "stdout Options:\\n",                                                                             \
    "stdout   -a, --action <check|probe|enable|provision>\\n",                                        \
    "stdout                                       Action to perform (default: check)\\n",             \
    "stdout   -r, --refresh                       Force refresh settings during enable\\n",           \
    "stdout   -v, --verbose                       Enable verbose logging output\\n",                  \
    "stdout       --self-test                     Run built-in PPS decoder unit tests\\n",            \
    "stdout       --berry-check                   Check current IMS and Berry indicator status\\n",   \
    "stdout       --stats                         Print connection statistics\\n",                    \
    "stdout       --reset-stats                   Reset statistics counters\\n",                      \
    "stdout   -h, --help                          Show this help message\\n"

/* ====================================================================================== */
/* Command line                                                                            */
/* ====================================================================================== */
static void t_help(void)
{
    go("ims_manager", "-h", END);
    EXPECT_EVENTS(OPEN_FD, USAGE, "return 0");
}
static void t_help_long_and_verbose(void)
{
    go("ims_manager", "-v", "--help", END);
    EXPECT_EVENTS(OPEN_FD, USAGE, "return 0");
    CHECK_INT("-v sets g_verbose", g_verbose, 1);
}
static void t_usage_uses_program_name(void)
{
    go("/init/ims_manager", "-h", END);
    CHECK_INT("usage line 1 names argv[0]", strcmp(g_ev[1], "stdout Usage: /init/ims_manager [options]\\n"), 0);
}
static void t_unknown_option(void)
{
    go("ims_manager", "-x", END);
    EXPECT_EVENTS(OPEN_FD, USAGE, "exit_fail INVALID_ARGUMENTS 1");
}
static void t_unknown_long_option(void)
{
    go("ims_manager", "--bogus", END);
    EXPECT_EVENTS(OPEN_FD, USAGE, "exit_fail INVALID_ARGUMENTS 1");
}
static void t_action_without_value(void)
{
    go("ims_manager", "-a", END);
    EXPECT_EVENTS(OPEN_FD, USAGE, "exit_fail INVALID_ARGUMENTS 1");
}
static void t_verbose_alone_runs_check(void)
{
    go("ims_manager", "-v", END);
    CHECK_INT("g_verbose", g_verbose, 1);
    EXPECT_EVENTS(PRE, "log [BBE] COMPATIBLE", "daemon_ready_check", "log [BBE] SIM_LTE_OK", "log [BBE] NOT_CONNECTED",
                  "log [BBE] BERRY_STOPPED", "log [BBE] INCOMING_NOT_READY", "return 0");
}
static void t_no_args_runs_check(void)
{
    go("ims_manager", END);
    CHECK_INT("g_verbose", g_verbose, 0);
    EXPECT_EVENTS(PRE, "log [BBE] COMPATIBLE", "daemon_ready_check", "log [BBE] SIM_LTE_OK", "log [BBE] NOT_CONNECTED",
                  "log [BBE] BERRY_STOPPED", "log [BBE] INCOMING_NOT_READY", "return 0");
}
/* A case index for the scenarios that run once per table row: each row gets its own process. */
static int g_case;
static void t_action_forms_probe(void)
{
    /* -a, --action <v>, --action=<v>, -a<v>, positional: all probe, none calls daemon_ready_check */
    static const char *forms[][2] = {
        {"-a", "probe"}, {"--action", "probe"}, {"--action=probe", NULL}, {"-aprobe", NULL}, {"probe", NULL}, {"PROBE", NULL},
    };
    go("ims_manager", forms[g_case][0], forms[g_case][1], END);
    EXPECT_EVENTS(PRE, "log [BBE] COMPATIBLE", "log [BBE] NOT_CONNECTED", "log [BBE] BERRY_STOPPED",
                  "log [BBE] INCOMING_NOT_READY", "return 0");
}
static void t_last_action_wins(void)
{
    go("ims_manager", "-a", "probe", "-a", "check", END);
    EXPECT_EVENTS(PRE, "log [BBE] COMPATIBLE", "daemon_ready_check", "log [BBE] SIM_LTE_OK", "log [BBE] NOT_CONNECTED",
                  "log [BBE] BERRY_STOPPED", "log [BBE] INCOMING_NOT_READY", "return 0");
}
static void t_positional_ignores_dash_options(void)
{
    /* The positional form never runs getopt: -v is not seen */
    go("ims_manager", "probe", "-v", END);
    CHECK_INT("g_verbose stays 0", g_verbose, 0);
    EXPECT_EVENTS(PRE, "log [BBE] COMPATIBLE", "log [BBE] NOT_CONNECTED", "log [BBE] BERRY_STOPPED",
                  "log [BBE] INCOMING_NOT_READY", "return 0");
}
static void t_self_test(void)
{
    go("ims_manager", "--self-test", END);
    EXPECT_EVENTS(OPEN_FD, "daemon_self_test_ims_status", "daemon_self_test_voice_flag_and_routes", "return 0");
}
static void t_self_test_voice_fails(void)
{
    g_voice_self_test_ret = 3;
    go("ims_manager", "--self-test", END);
    EXPECT_EVENTS(OPEN_FD, "daemon_self_test_ims_status", "daemon_self_test_voice_flag_and_routes", "return 1");
}
static void t_self_test_first_fails(void)
{
    g_self_test_ret = 4;
    go("ims_manager", "--self-test", END);
    EXPECT_EVENTS(OPEN_FD, "daemon_self_test_ims_status", "return 1");
}
static void t_berry_check(void)
{
    g_berry_check_ret = 3;
    go("ims_manager", "--berry-check", END);
    EXPECT_EVENTS(OPEN_FD, "daemon_indicator_check", "return 3");
}
static void t_stats(void)
{
    go("ims_manager", "--stats", END);
    EXPECT_EVENTS(OPEN_FD, "ims_stats_print_cli", "return 0");
}
static void t_reset_stats_daemon_running(void)
{
    g_daemon_pid = 4321;
    go("ims_manager", "--reset-stats", END);
    EXPECT_EVENTS(OPEN_FD, "kill 4321 USR1", "stdout [BBE] Statistics reset requested from daemon PID 4321.\\n", "return 0");
}
static void t_reset_stats_daemon_not_running(void)
{
    g_daemon_pid = 0;
    go("ims_manager", "--reset-stats", END);
    EXPECT_EVENTS(OPEN_FD, "ims_stats_reset", "ims_stats_export_to_file", "stdout [BBE] Statistics reset successfully.\\n", "return 0");
}
static void t_reset_stats_kill_fails(void)
{
    g_daemon_pid = 4321;
    g_kill_ret = -1;
    go("ims_manager", "--reset-stats", END);
    EXPECT_EVENTS(OPEN_FD, "kill 4321 USR1", "ims_stats_reset", "ims_stats_export_to_file",
                  "stdout [BBE] Statistics reset successfully.\\n", "return 0");
}
static void t_reset_stats_negative_pid(void)
{
    g_daemon_pid = -1; /* only a pid above 0 counts: no kill */
    go("ims_manager", "--reset-stats", END);
    EXPECT_EVENTS(OPEN_FD, "ims_stats_reset", "ims_stats_export_to_file", "stdout [BBE] Statistics reset successfully.\\n", "return 0");
}
static void t_invalid_action(void)
{
    go("ims_manager", "-a", "bogus", END);
    EXPECT_EVENTS(PRE, "exit_fail ACTION_INVALID 1");
}
static void t_invalid_action_positional(void)
{
    go("ims_manager", "bogus", END);
    EXPECT_EVENTS(PRE, "exit_fail ACTION_INVALID 1");
}
static void t_empty_positional_is_invalid(void)
{
    go("ims_manager", "", END);
    EXPECT_EVENTS(PRE, "exit_fail ACTION_INVALID 1");
}
static void t_fds_closed_from_3(void)
{
    g_open_max = 6;
    go("ims_manager", "-a", "probe", END);
    EXPECT_EVENTS("close 3", "close 4", "close 5", PRE, "log [BBE] COMPATIBLE", "log [BBE] NOT_CONNECTED",
                  "log [BBE] BERRY_STOPPED", "log [BBE] INCOMING_NOT_READY", "return 0");
}
static void t_environment(void)
{
    go("ims_manager", "-a", "probe", END);
    CHECK_STR("LD_LIBRARY_PATH", getenv("LD_LIBRARY_PATH"), LDP);
    CHECK_STR("trace has mkdir of the run directory", g_ev[3], "mkdir /var/tmp/bb10-volte 0755");
}
static void t_environment_overwrites(void)
{
    setenv("LD_LIBRARY_PATH", "/elsewhere", 1);
    go("ims_manager", "-a", "probe", END);
    CHECK_STR("LD_LIBRARY_PATH replaced", getenv("LD_LIBRARY_PATH"), LDP);
}

/* ====================================================================================== */
/* check and probe                                                                         */
/* ====================================================================================== */
static void t_check_probe_table(void)
{
    static const struct
    {
        int connected, berry, incoming;
        const char *l1, *l2, *l3;
    } t[] = {
        {0, 0, 0, "log [BBE] NOT_CONNECTED", "log [BBE] BERRY_STOPPED", "log [BBE] INCOMING_NOT_READY"},
        {0, 0, 1, "log [BBE] NOT_CONNECTED", "log [BBE] BERRY_STOPPED", "log [BBE] INCOMING_READY"},
        {0, 1, 0, "log [BBE] NOT_CONNECTED", "log [BBE] BERRY_RUNNING", "log [BBE] INCOMING_NOT_READY"},
        {0, 1, 1, "log [BBE] NOT_CONNECTED", "log [BBE] BERRY_RUNNING", "log [BBE] INCOMING_READY"},
        {1, 0, 0, "log [BBE] CONNECTED", "log [BBE] BERRY_STOPPED", "log [BBE] INCOMING_NOT_READY"},
        {1, 0, 1, "log [BBE] CONNECTED", "log [BBE] BERRY_STOPPED", "log [BBE] INCOMING_READY"},
        {1, 1, 0, "log [BBE] CONNECTED", "log [BBE] BERRY_RUNNING", "log [BBE] INCOMING_NOT_READY"},
        {1, 1, 1, "log [BBE] CONNECTED", "log [BBE] BERRY_RUNNING", "log [BBE] INCOMING_READY"},
    };
    size_t i = (size_t)g_case / 2;
    int is_check = g_case % 2;
    g_connected = t[i].connected;
    g_daemon_pid = t[i].berry ? 4321 : 0;
    g_incoming[0] = t[i].incoming;
    go("ims_manager", "-a", is_check ? "check" : "probe", END);
    if (is_check)
        EXPECT_EVENTS(PRE, "log [BBE] COMPATIBLE", "daemon_ready_check", "log [BBE] SIM_LTE_OK", t[i].l1, t[i].l2, t[i].l3, "return 0");
    else
        EXPECT_EVENTS(PRE, "log [BBE] COMPATIBLE", t[i].l1, t[i].l2, t[i].l3, "return 0");
}
static void t_check_berry_pid_negative(void)
{
    g_daemon_pid = -1;
    go("ims_manager", "-a", "probe", END);
    EXPECT_EVENTS(PRE, "log [BBE] COMPATIBLE", "log [BBE] NOT_CONNECTED", "log [BBE] BERRY_STOPPED",
                  "log [BBE] INCOMING_NOT_READY", "return 0");
}
static void t_check_uppercase(void)
{
    go("ims_manager", "-a", "CHECK", END);
    EXPECT_EVENTS(PRE, "log [BBE] COMPATIBLE", "daemon_ready_check", "log [BBE] SIM_LTE_OK", "log [BBE] NOT_CONNECTED",
                  "log [BBE] BERRY_STOPPED", "log [BBE] INCOMING_NOT_READY", "return 0");
}

/* ====================================================================================== */
/* The real-group fix                                                                      */
/* ====================================================================================== */
static void t_real_gid_fixed(void)
{
    g_gid = 32;
    g_egid = 0;
    go("ims_manager", "-a", "probe", END);
    EXPECT_EVENTS(PRE, "setregid 0 0", "log [BBE] REAL_GID: 32 to 0 ok", "log [BBE] COMPATIBLE", "log [BBE] NOT_CONNECTED",
                  "log [BBE] BERRY_STOPPED", "log [BBE] INCOMING_NOT_READY", "return 0");
}
static void t_real_gid_failed(void)
{
    g_gid = 32;
    g_egid = 0;
    g_setregid_ret = -1;
    go("ims_manager", "-a", "probe", END);
    EXPECT_EVENTS(PRE, "setregid 0 0", "log [BBE] REAL_GID: 32 to 0 failed", "log [BBE] COMPATIBLE", "log [BBE] NOT_CONNECTED",
                  "log [BBE] BERRY_STOPPED", "log [BBE] INCOMING_NOT_READY", "return 0");
}
static void t_real_gid_same_untouched(void)
{
    g_gid = 0;
    g_egid = 0;
    go("ims_manager", "-a", "probe", END);
    CHECK_INT("no setregid, no log", g_nev, 9);
}
static void t_real_gid_before_provision(void)
{
    g_gid = 32;
    g_egid = 0;
    go("ims_manager", "-a", "provision", END);
    EXPECT_EVENTS(PRE, "setregid 0 0", "log [BBE] REAL_GID: 32 to 0 ok", "carrier_publish_refresh_list 1", "return 0");
}

/* ====================================================================================== */
/* provision                                                                               */
/* ====================================================================================== */
static void t_provision(void)
{
    static const int ret[] = {1, 0, -1};
    static const int want[] = {0, 0, 1};
    static const char *const line[] = {"return 0", "return 0", "return 1"};
    g_refresh_ret = ret[g_case];
    CHECK_INT("exit code", go("ims_manager", "-a", "provision", END), want[g_case]);
    EXPECT_EVENTS(PRE, "carrier_publish_refresh_list 1", line[g_case]);
}

/* ====================================================================================== */
/* Signals: real signals raised at the process while main runs                              */
/* ====================================================================================== */
static void raise_usr1(void) { kill(getpid(), SIGUSR1); }
static void raise_hup(void) { kill(getpid(), SIGHUP); }
static void raise_term(void) { kill(getpid(), SIGTERM); }
static void raise_int(void) { kill(getpid(), SIGINT); }
static void raise_term_then_int(void)
{
    kill(getpid(), SIGTERM);
    kill(getpid(), SIGINT);
}
static void raise_usr1_hup(void)
{
    raise_usr1();
    raise_hup();
}
#define CHECK_TAIL "log [BBE] NOT_CONNECTED", "log [BBE] BERRY_STOPPED", "log [BBE] INCOMING_NOT_READY", "return 0"
static void flags_only(void (*hook)(void), int usr1, int hup, int stop)
{
    g_ready_hook = hook;
    go("ims_manager", "-a", "check", END);
    CHECK_INT("g_reset_stats_requested", g_reset_stats_requested, usr1);
    CHECK_INT("g_restart_requested", g_restart_requested, hup);
    CHECK_INT("g_stop_requested", g_stop_requested, stop);
    EXPECT_EVENTS(PRE, "log [BBE] COMPATIBLE", "daemon_ready_check", "log [BBE] SIM_LTE_OK", CHECK_TAIL);
}
static void t_sigusr1(void) { flags_only(raise_usr1, 1, 0, 0); }
static void t_sighup(void) { flags_only(raise_hup, 0, 1, 0); }
static void t_both_usr1_hup(void) { flags_only(raise_usr1_hup, 1, 1, 0); }
static void t_no_signal(void) { flags_only(NULL, 0, 0, 0); }
static void stop_line(int sig, const char *want_sig)
{
    char line[200];
    g_nev = 0;
    daemon_log_stop_sender();
    snprintf(line, sizeof(line), "log [BBE] STOP_SIGNAL: sig=%s from pid=%d exe=fake-exe", want_sig, (int)getpid());
    EXPECT_EVENTS(line);
    CHECK_INT("sender pid read in the handler", g_sender_pid, getpid());
    (void)sig;
}
static void t_sigterm(void)
{
    g_ready_hook = raise_term;
    go("ims_manager", "-a", "check", END);
    CHECK_INT("g_stop_requested", g_stop_requested, 1);
    CHECK_INT("g_restart_requested", g_restart_requested, 0);
    stop_line(SIGTERM, "15");
}
static void t_sigint(void)
{
    g_ready_hook = raise_int;
    go("ims_manager", "-a", "check", END);
    CHECK_INT("g_stop_requested", g_stop_requested, 1);
    stop_line(SIGINT, "2");
}
static void t_first_stop_signal_kept(void)
{
    g_ready_hook = raise_term_then_int;
    go("ims_manager", "-a", "check", END);
    CHECK_INT("g_stop_requested", g_stop_requested, 1);
    stop_line(SIGTERM, "15"); /* the second signal does not overwrite the sender */
}
static void t_stop_line_before_any_signal(void)
{
    daemon_log_stop_sender();
    EXPECT_EVENTS("log [BBE] STOP_SIGNAL: sig=0 from pid=0 exe=");
}

/* ====================================================================================== */
/* enable                                                                                  */
/* ====================================================================================== */
static void t_voice_off_by_user(void)
{
    g_voice_off = 1;
    g_selection = DIAL_SELECT_OFF;
    g_run_ret = 9;
    go("ims_manager", "-a", "enable", END);
    EXPECT_EVENTS(EN_PRE, "log [BBE] VOLTE_OFF: turned off in the settings app; calls use 3G or 2G", "ims_dca_write",
                  "ims_dca_push", "carrier_publish_apply", APPEND, "ims_service_stop", "daemon_indicator_hide_wifi_calling", "daemon_monitor_start", "daemon_monitor_run_until_stopped 0",
                  "return 9");
}
static void t_voice_off_all_formats_refused(void)
{
    g_voice_off = 1;
    g_selection = DIAL_SELECT_AUTO;
    go("ims_manager", "-a", "enable", END);
    EXPECT_EVENTS(EN_PRE, "log [BBE] VOLTE_OFF: network refused every dial format; calls use 3G or 2G", "ims_dca_write",
                  "ims_dca_push", "carrier_publish_apply", APPEND, "ims_service_stop", "daemon_indicator_hide_wifi_calling", "daemon_monitor_start", "daemon_monitor_run_until_stopped 0",
                  "return 0");
}
static void t_voice_off_manual_selection_is_refused_text(void)
{
    g_voice_off = 1;
    g_selection = DIAL_SELECT_MANUAL; /* only "off" gets the first line */
    go("ims_manager", "-a", "enable", END);
    CHECK_STR("log", g_ev[EN_PRE_N], "log [BBE] VOLTE_OFF: network refused every dial format; calls use 3G or 2G");
}
static void t_voice_off_push_fails(void)
{
    g_voice_off = 1;
    g_selection = DIAL_SELECT_OFF;
    g_push_ret = -1;
    go("ims_manager", "-a", "enable", END);
    EXPECT_EVENTS(EN_PRE, "log [BBE] VOLTE_OFF: turned off in the settings app; calls use 3G or 2G", "ims_dca_write",
                  "ims_dca_push", "log [BBE] DCA_FAILED: VoLTE off", "carrier_publish_apply", APPEND, "ims_service_stop", "daemon_indicator_hide_wifi_calling",
                  "daemon_monitor_start", "daemon_monitor_run_until_stopped 0", "return 0");
}
static void t_voice_off_wins_over_connected(void)
{
    g_voice_off = 1;
    g_selection = DIAL_SELECT_OFF;
    g_connected = 1;
    g_incoming[0] = 1;
    go("ims_manager", "-a", "enable", END);
    EXPECT_EVENTS(EN_PRE, "log [BBE] VOLTE_OFF: turned off in the settings app; calls use 3G or 2G", "ims_dca_write",
                  "ims_dca_push", "carrier_publish_apply", APPEND, "ims_service_stop", "daemon_indicator_hide_wifi_calling", "daemon_monitor_start", "daemon_monitor_run_until_stopped 0",
                  "return 0");
}
static void t_voice_off_with_wifi_calling_skips_wifi_steps(void)
{
    g_voice_off = 1;
    g_selection = DIAL_SELECT_OFF;
    g_wifi_decided = 1;
    go("ims_manager", "-a", "enable", END);
    EXPECT_EVENTS(EN_PRE, "log [BBE] VOLTE_OFF: turned off in the settings app; calls use 3G or 2G", "ims_dca_write",
                  "ims_dca_push", "carrier_publish_apply", APPEND, "ims_service_stop", "daemon_indicator_hide_wifi_calling", "daemon_monitor_start", "daemon_monitor_run_until_stopped 0",
                  "return 0");
}

static void t_already_connected(void)
{
    g_connected = 1;
    g_incoming[0] = 1;
    g_run_ret = 9;
    go("ims_manager", "-a", "enable", END);
    EXPECT_EVENTS(EN_PRE, "carrier_publish_apply", "daemon_indicator_start", "daemon_monitor_start", "log [BBE] ALREADY_CONNECTED",
                  "daemon_monitor_run_until_stopped 1", "return 9");
}
static void t_already_connected_positional(void)
{
    g_connected = 1;
    g_incoming[0] = 1;
    go("ims_manager", "enable", END);
    EXPECT_EVENTS(EN_PRE, ALREADY);
}
static void t_already_connected_positional_dash_r_ignored(void)
{
    /* The positional form only looks for the word "refresh" */
    g_connected = 1;
    g_incoming[0] = 1;
    go("ims_manager", "enable", "-r", END);
    EXPECT_EVENTS(EN_PRE, ALREADY);
}
static void t_already_connected_positional_other_word(void)
{
    g_connected = 1;
    g_incoming[0] = 1;
    go("ims_manager", "enable", "now", END);
    EXPECT_EVENTS(EN_PRE, ALREADY);
}
static void t_already_connected_xml_result_ignored(void)
{
    g_connected = 1;
    g_incoming[0] = 1;
    g_axml_ret = 0; /* no log line on this path */
    go("ims_manager", "-a", "enable", END);
    EXPECT_EVENTS(EN_PRE, ALREADY);
}
/* No DCA write on this path: g_wifi_calling is still decided, so the monitor and the profile see it. */
static void t_already_connected_wifi_calling_decided(void)
{
    g_connected = 1;
    g_incoming[0] = 1;
    g_wifi_decided = 1;
    go("ims_manager", "-a", "enable", END);
    EXPECT_EVENTS(EN_PRE, ALREADY);
    CHECK_INT("g_wifi_calling", g_wifi_calling, 1);
}

#define NORMAL_OK_TAIL                                                                                      \
    "carrier_publish_apply", APPEND, "ims_service_stop", "ims_service_start", "daemon_indicator_start", "ims_registration_wait", "daemon_monitor_exit_if_stopped", \
    "log [BBE] CONNECTED", MONITOR_END
static void t_already_connected_with_refresh_short(void)
{
    g_connected = 1;
    g_incoming[0] = 1;
    g_incoming[1] = 1;
    g_incoming[2] = 1;
    go("ims_manager", "-a", "enable", "-r", END);
    EXPECT_EVENTS(EN_PRE, APPLYING, NORMAL_OK_TAIL);
}
static void t_already_connected_with_refresh_long(void)
{
    g_connected = 1;
    g_incoming[0] = g_incoming[1] = g_incoming[2] = 1;
    go("ims_manager", "--action", "enable", "--refresh", END);
    EXPECT_EVENTS(EN_PRE, APPLYING, NORMAL_OK_TAIL);
}
static void t_already_connected_with_refresh_positional(void)
{
    g_connected = 1;
    g_incoming[0] = g_incoming[1] = g_incoming[2] = 1;
    go("ims_manager", "enable", "refresh", END);
    EXPECT_EVENTS(EN_PRE, APPLYING, NORMAL_OK_TAIL);
}
static void t_already_connected_with_refresh_positional_case(void)
{
    g_connected = 1;
    g_incoming[0] = g_incoming[1] = g_incoming[2] = 1;
    go("ims_manager", "ENABLE", "Refresh", END);
    EXPECT_EVENTS(EN_PRE, APPLYING, NORMAL_OK_TAIL);
}
static void t_connected_but_incoming_not_ready_applies(void)
{
    g_connected = 1;
    g_incoming[0] = 0;
    g_incoming[1] = g_incoming[2] = 1;
    go("ims_manager", "-a", "enable", END);
    EXPECT_EVENTS(EN_PRE, APPLYING, NORMAL_OK_TAIL);
}
static void t_incoming_ready_but_not_connected_applies(void)
{
    g_connected = 0;
    g_incoming[0] = g_incoming[1] = g_incoming[2] = 1;
    go("ims_manager", "-a", "enable", END);
    EXPECT_EVENTS(EN_PRE, APPLYING, NORMAL_OK_TAIL);
}

/* Normal path, Wi-Fi calling off */
static void t_normal_connects_first_time(void)
{
    g_incoming[0] = 0;
    g_incoming[1] = g_incoming[2] = 1;
    g_run_ret = 9;
    go("ims_manager", "-a", "enable", END);
    EXPECT_EVENTS(EN_PRE, APPLYING, "carrier_publish_apply", APPEND, "ims_service_stop", "ims_service_start", "daemon_indicator_start", "ims_registration_wait",
                  "daemon_monitor_exit_if_stopped", "log [BBE] CONNECTED", "daemon_monitor_start", "daemon_monitor_run_until_stopped 1", "return 9");
}
static void t_normal_incoming_retry_succeeds(void)
{
    g_xml_exists = 1;
    g_incoming[0] = g_incoming[1] = 0;
    g_incoming[2] = 1;
    go("ims_manager", "-a", "enable", END);
    EXPECT_EVENTS(EN_PRE, APPLYING, "carrier_publish_apply", APPEND, "ims_service_stop", "ims_service_start", "daemon_indicator_start", "ims_registration_wait",
                  "daemon_monitor_exit_if_stopped", "log [BBE] INCOMING_RETRY", "ims_service_stop", "ims_service_allow_provisioning", "ims_service_start",
                  "ims_registration_configure_epdg", "ims_registration_wait", "daemon_monitor_exit_if_stopped", "log [BBE] CONNECTED", MONITOR_END);
}
static void t_normal_incoming_retry_still_not_ready(void)
{
    g_xml_exists = 1;
    go("ims_manager", "-a", "enable", END);
    EXPECT_EVENTS(EN_PRE, APPLYING, "carrier_publish_apply", APPEND, "ims_service_stop", "ims_service_start", "daemon_indicator_start", "ims_registration_wait",
                  "daemon_monitor_exit_if_stopped", "log [BBE] INCOMING_RETRY", "ims_service_stop", "ims_service_allow_provisioning", "ims_service_start",
                  "ims_registration_configure_epdg", "ims_registration_wait", "daemon_monitor_exit_if_stopped", "log [BBE] CONNECTED", "log [BBE] INCOMING_NOT_READY", MONITOR_END);
}
static void t_normal_incoming_retry_loses_connection(void)
{
    g_xml_exists = 1;
    g_wc[0] = 1;
    g_wc[1] = 0;
    go("ims_manager", "-a", "enable", END);
    EXPECT_EVENTS(EN_PRE, APPLYING, "carrier_publish_apply", APPEND, "ims_service_stop", "ims_service_start", "daemon_indicator_start", "ims_registration_wait",
                  "daemon_monitor_exit_if_stopped", "log [BBE] INCOMING_RETRY", "ims_service_stop", "ims_service_allow_provisioning", "ims_service_start",
                  "ims_registration_configure_epdg", "ims_registration_wait", "daemon_monitor_exit_if_stopped", "log [BBE] NOT_CONNECTED: monitor will retry", MONITOR_END);
}
static void t_normal_no_imsconfig_no_retry(void)
{
    g_xml_exists = 0;
    go("ims_manager", "-a", "enable", END);
    EXPECT_EVENTS(EN_PRE, APPLYING, "carrier_publish_apply", APPEND, "ims_service_stop", "ims_service_start", "daemon_indicator_start", "ims_registration_wait",
                  "daemon_monitor_exit_if_stopped", "log [BBE] CONNECTED", "log [BBE] INCOMING_NOT_READY", MONITOR_END);
}
static void t_normal_never_connects(void)
{
    g_xml_exists = 1; /* a retry needs a first connection: none here */
    g_wc[0] = g_wc[1] = 0;
    go("ims_manager", "-a", "enable", END);
    EXPECT_EVENTS(EN_PRE, APPLYING, "carrier_publish_apply", APPEND, "ims_service_stop", "ims_service_start", "daemon_indicator_start", "ims_registration_wait",
                  "daemon_monitor_exit_if_stopped", "log [BBE] NOT_CONNECTED: monitor will retry", MONITOR_END);
}

/* Normal path, Wi-Fi calling on: decided by wifi_calling_decide() */
static void t_wifi_calling_on(void)
{
    g_wifi_decided = 1;
    g_incoming[0] = 0;
    g_incoming[1] = g_incoming[2] = 1;
    go("ims_manager", "-a", "enable", END);
    EXPECT_EVENTS(EN_PRE, APPLYING, "wifi_epdg_vpn_natt_fix", "wifi_alias_repair", "wifi_alias_add_fib", "ims_service_stop", "ims_service_start", "sleep 3", "carrier_publish_reload", "wifi_alias_raise", APPEND,
                  "daemon_indicator_start", "ims_registration_wait", "daemon_monitor_exit_if_stopped", "log [BBE] CONNECTED", MONITOR_END);
}
static void t_wifi_calling_on_retry(void)
{
    g_wifi_decided = 1;
    g_xml_exists = 1;
    g_incoming[0] = g_incoming[1] = g_incoming[2] = 0;
    go("ims_manager", "-a", "enable", END);
    EXPECT_EVENTS(EN_PRE, APPLYING, "wifi_epdg_vpn_natt_fix", "wifi_alias_repair", "wifi_alias_add_fib", "ims_service_stop", "ims_service_start", "sleep 3", "carrier_publish_reload", "wifi_alias_raise", APPEND,
                  "daemon_indicator_start", "ims_registration_wait", "daemon_monitor_exit_if_stopped", "log [BBE] INCOMING_RETRY", "ims_service_stop",
                  "ims_service_allow_provisioning", "ims_service_start", "ims_registration_configure_epdg", "ims_registration_wait",
                  "daemon_monitor_exit_if_stopped", "log [BBE] CONNECTED", "log [BBE] INCOMING_NOT_READY", MONITOR_END);
}
static void t_wifi_calling_on_xml_not_found(void)
{
    g_wifi_decided = 1;
    g_axml_ret = 0;
    go("ims_manager", "-a", "enable", END);
    EXPECT_EVENTS(EN_PRE, APPLYING, "wifi_epdg_vpn_natt_fix", "wifi_alias_repair", "wifi_alias_add_fib", "ims_service_stop", "ims_service_start", "sleep 3", "carrier_publish_reload",
                  "log [BBE] CARRIER_XML_NOT_FOUND: mcc=262 mnc=01", "wifi_alias_raise", APPEND, "daemon_indicator_start", "ims_registration_wait",
                  "daemon_monitor_exit_if_stopped", "log [BBE] CONNECTED", "log [BBE] INCOMING_NOT_READY", MONITOR_END);
}
static void t_wifi_calling_stale_flag_is_rewritten(void)
{
    /* g_wifi_calling is what wifi_calling_decide() set, even if it was 1 before */
    g_wifi_calling = 1;
    g_wifi_decided = 0;
    go("ims_manager", "-a", "enable", END);
    EXPECT_EVENTS(EN_PRE, APPLYING, "carrier_publish_apply", APPEND, "ims_service_stop", "ims_service_start", "daemon_indicator_start", "ims_registration_wait",
                  "daemon_monitor_exit_if_stopped", "log [BBE] CONNECTED", "log [BBE] INCOMING_NOT_READY", MONITOR_END);
}

/* On every start path Wi-Fi calling is decided once, with a lookup, right after the ready wait (LTE is up),
   before the settings app is answered and before the DCA write or the profile read it.
   g_case: 0 VoLTE off, 1 already connected, 2 start and register. */
static int ev_at(const char *line)
{
    for (int i = 0; i < g_nev; i++)
        if (strcmp(g_ev[i], line) == 0)
            return i;
    return g_nev; /* absent: after everything */
}
static void t_wifi_decided_after_ready_wait(void)
{
    g_wifi_decided = 1;
    if (g_case == 0)
        g_voice_off = 1;
    else if (g_case == 1)
        g_connected = g_incoming[0] = 1;
    go("ims_manager", "-a", "enable", END);
    int decisions = 0;
    for (int i = 0; i < g_nev; i++)
        decisions += strncmp(g_ev[i], "wifi_calling_decide", 19) == 0;
    int at = ev_at("wifi_calling_decide 1");
    CHECK_INT("decided once", decisions, 1);
    CHECK_INT("right after the ready wait", at, ev_at("daemon_ready_wait") + 1);
    CHECK_INT("before the settings app", at < ev_at("app_requests_init"), 1);
    CHECK_INT("before the DCA write", at < ev_at("ims_dca_write"), 1);
    CHECK_INT("before the profile", at < ev_at("carrier_publish_apply") && at < ev_at("carrier_publish_reload"), 1);
    static const char *const path_marker[] = {"daemon_monitor_run_until_stopped 0", "log [BBE] ALREADY_CONNECTED",
                                              "log [BBE] APPLYING"};
    CHECK_INT("path taken", ev_at(path_marker[g_case]) < g_nev, 1);
}

static void t_push_fails_on_normal_path(void)
{
    g_push_ret = -1;
    go("ims_manager", "-a", "enable", END);
    EXPECT_EVENTS(EN_PRE, APPLYING, "exit_fail DCA_FAILED 1");
}
static void t_apply_carrier_xml_zero(void)
{
    g_axml_ret = 0;
    g_incoming[0] = 0;
    g_incoming[1] = g_incoming[2] = 1;
    go("ims_manager", "-a", "enable", END);
    EXPECT_EVENTS(EN_PRE, APPLYING, "carrier_publish_apply", "log [BBE] CARRIER_XML_NOT_FOUND: mcc=262 mnc=01", APPEND, "ims_service_stop",
                  "ims_service_start", "daemon_indicator_start", "ims_registration_wait", "daemon_monitor_exit_if_stopped", "log [BBE] CONNECTED", MONITOR_END);
}
static void t_apply_carrier_xml_zero_other_carrier(void)
{
    strcpy(g_sim.mcc, "310");
    strcpy(g_sim.mnc, "260");
    g_axml_ret = 0;
    g_incoming[1] = g_incoming[2] = 1;
    go("ims_manager", "-a", "enable", END);
    CHECK_STR("log", g_ev[EN_PRE_N + 6], "log [BBE] CARRIER_XML_NOT_FOUND: mcc=310 mnc=260");
}

/* Environment of an enable run: same as the others, and the run directory is made once */
static void t_enable_environment(void)
{
    go("ims_manager", "-a", "enable", END);
    CHECK_STR("LD_LIBRARY_PATH", getenv("LD_LIBRARY_PATH"), LDP);
    CHECK_STR("setenv", g_ev[2], "setenv LD_LIBRARY_PATH=" LDP " overwrite=1");
    CHECK_STR("mkdir", g_ev[3], "mkdir /var/tmp/bb10-volte 0755");
}

/* The enable action first registers the settings poll as the registration wait's idle hook,
   before any startup step */
static void t_enable_registers_idle_hook(void)
{
    go("ims_manager", "-a", "enable", END);
    CHECK_INT("registered", g_idle_hook != NULL, 1);
    int polls = g_busy_polls, checks = g_flag_checks;
    g_idle_hook();
    CHECK_INT("answers the app", g_busy_polls - polls, 1);
    CHECK_INT("clears a stuck handover flag", g_flag_checks - checks, 1);
    CHECK_INT("registered before the first step", g_idle_hook_at >= 0 && g_idle_hook_at < g_nev, 1);
    CHECK_STR("first step after it", g_ev[g_idle_hook_at], "carrier_publish_link_list");
}

/* Becoming its own application (enable only) */
static void t_appid_boot(void)
{
    g_appid = 1;
    g_connected = 1;
    g_incoming[0] = 1;
    go("ims_manager", "-a", "enable", END);
    EXPECT_EVENTS(PRE, "close 77", "radio_power_restore", "carrier_publish_link_list", "daemon_ready_wait", "wifi_calling_decide 1", "carrier_publish_refresh_list 0", "ims_service_enable_crypto_provider",
                  "app_requests_init", ALREADY);
}
static void t_appid_own_pid(void)
{
    g_appid = (unsigned)getpid();
    g_connected = 1;
    g_incoming[0] = 1;
    go("ims_manager", "-a", "enable", END);
    EXPECT_EVENTS(EN_PRE, ALREADY);
}
static void t_appid_other_spawn_ok(void)
{
    g_appid = (unsigned)getpid() + 1;
    go("/init/ims_manager", "-a", "enable", "-r", END);
    EXPECT_EVENTS(PRE, "close 77", "spawnattr_init", "spawnattr_setxflags NEWAPP|SETSID|NOZOMBIE",
                  "spawn /init/ims_manager [/init/ims_manager][-a][enable][-r] env=inherit", "spawnattr_destroy", "_exit 0");
}
static void t_appid_other_spawn_ok_positional(void)
{
    g_appid = 12;
    go("ims_manager", "enable", END);
    EXPECT_EVENTS(PRE, "close 77", "spawnattr_init", "spawnattr_setxflags NEWAPP|SETSID|NOZOMBIE",
                  "spawn ims_manager [ims_manager][enable] env=inherit", "spawnattr_destroy", "_exit 0");
}
static void t_appid_other_spawn_fails(void)
{
    g_appid = 12;
    g_spawn_ret = ENOENT;
    g_connected = 1;
    g_incoming[0] = 1;
    go("ims_manager", "-a", "enable", END);
    EXPECT_EVENTS(PRE, "close 77", "spawnattr_init", "spawnattr_setxflags NEWAPP|SETSID|NOZOMBIE",
                  "spawn ims_manager [ims_manager][-a][enable] env=inherit", "spawnattr_destroy",
                  "log [BBE] NEWAPP_FAILED: No such file or directory", "radio_power_restore", "carrier_publish_link_list", "daemon_ready_wait", "wifi_calling_decide 1",
                  "carrier_publish_refresh_list 0", "ims_service_enable_crypto_provider", "app_requests_init", ALREADY);
}
static void t_appid_other_setxflags_fails(void)
{
    g_appid = 12;
    g_setx_ret = EINVAL;
    g_connected = 1;
    g_incoming[0] = 1;
    go("ims_manager", "-a", "enable", END);
    EXPECT_EVENTS(PRE, "close 77", "spawnattr_init", "spawnattr_setxflags NEWAPP|SETSID|NOZOMBIE", "spawnattr_destroy",
                  "log [BBE] NEWAPP_FAILED: Invalid argument", "radio_power_restore", "carrier_publish_link_list", "daemon_ready_wait", "wifi_calling_decide 1", "carrier_publish_refresh_list 0",
                  "ims_service_enable_crypto_provider", "app_requests_init", ALREADY);
}
static void t_appid_other_attr_init_fails(void)
{
    g_appid = 12;
    g_attr_init_ret = ENOMEM;
    g_connected = 1;
    g_incoming[0] = 1;
    go("ims_manager", "-a", "enable", END);
    EXPECT_EVENTS(PRE, "close 77", "spawnattr_init", "radio_power_restore", "carrier_publish_link_list", "daemon_ready_wait", "wifi_calling_decide 1", "carrier_publish_refresh_list 0",
                  "ims_service_enable_crypto_provider", "app_requests_init", ALREADY);
}
static void t_appid_proc_open_fails(void)
{
    g_proc_fd = -1;
    g_appid = 12;
    g_connected = 1;
    g_incoming[0] = 1;
    go("ims_manager", "-a", "enable", END);
    EXPECT_EVENTS(PRE, "radio_power_restore", "carrier_publish_link_list", "daemon_ready_wait", "wifi_calling_decide 1", "carrier_publish_refresh_list 0", "ims_service_enable_crypto_provider", "app_requests_init",
                  ALREADY);
}
static void t_appid_devctl_fails(void)
{
    g_devctl_ret = 5; /* EIO */
    g_appid = 12;
    g_connected = 1;
    g_incoming[0] = 1;
    go("ims_manager", "-a", "enable", END);
    EXPECT_EVENTS(PRE, "close 77", "radio_power_restore", "carrier_publish_link_list", "daemon_ready_wait", "wifi_calling_decide 1", "carrier_publish_refresh_list 0", "ims_service_enable_crypto_provider",
                  "app_requests_init", ALREADY);
}
static void t_appid_not_checked_for_check_probe_provision(void)
{
    g_appid = 12;
    go("ims_manager", "-a", "provision", END);
    EXPECT_EVENTS(PRE, "carrier_publish_refresh_list 1", "return 0");
}

int main(void)
{
    RUN(t_help);
    RUN(t_help_long_and_verbose);
    RUN(t_usage_uses_program_name);
    RUN(t_unknown_option);
    RUN(t_unknown_long_option);
    RUN(t_action_without_value);
    RUN(t_verbose_alone_runs_check);
    RUN(t_no_args_runs_check);
    for (g_case = 0; g_case < 6; g_case++)
        RUN(t_action_forms_probe);
    RUN(t_last_action_wins);
    RUN(t_positional_ignores_dash_options);
    RUN(t_self_test);
    RUN(t_self_test_voice_fails);
    RUN(t_self_test_first_fails);
    RUN(t_berry_check);
    RUN(t_stats);
    RUN(t_reset_stats_daemon_running);
    RUN(t_reset_stats_daemon_not_running);
    RUN(t_reset_stats_kill_fails);
    RUN(t_reset_stats_negative_pid);
    RUN(t_invalid_action);
    RUN(t_invalid_action_positional);
    RUN(t_empty_positional_is_invalid);
    RUN(t_fds_closed_from_3);
    RUN(t_environment);
    RUN(t_environment_overwrites);
    for (g_case = 0; g_case < 16; g_case++)
        RUN(t_check_probe_table);
    RUN(t_check_berry_pid_negative);
    RUN(t_check_uppercase);
    RUN(t_real_gid_fixed);
    RUN(t_real_gid_failed);
    RUN(t_real_gid_same_untouched);
    RUN(t_real_gid_before_provision);
    for (g_case = 0; g_case < 3; g_case++)
        RUN(t_provision);
    RUN(t_no_signal);
    RUN(t_sigusr1);
    RUN(t_sighup);
    RUN(t_both_usr1_hup);
    RUN(t_sigterm);
    RUN(t_sigint);
    RUN(t_first_stop_signal_kept);
    RUN(t_stop_line_before_any_signal);
    RUN(t_voice_off_by_user);
    RUN(t_voice_off_all_formats_refused);
    RUN(t_voice_off_manual_selection_is_refused_text);
    RUN(t_voice_off_push_fails);
    RUN(t_voice_off_wins_over_connected);
    RUN(t_voice_off_with_wifi_calling_skips_wifi_steps);
    RUN(t_already_connected);
    RUN(t_already_connected_positional);
    RUN(t_already_connected_positional_dash_r_ignored);
    RUN(t_already_connected_positional_other_word);
    RUN(t_already_connected_xml_result_ignored);
    RUN(t_already_connected_wifi_calling_decided);
    RUN(t_already_connected_with_refresh_short);
    RUN(t_already_connected_with_refresh_long);
    RUN(t_already_connected_with_refresh_positional);
    RUN(t_already_connected_with_refresh_positional_case);
    RUN(t_connected_but_incoming_not_ready_applies);
    RUN(t_incoming_ready_but_not_connected_applies);
    RUN(t_normal_connects_first_time);
    RUN(t_normal_incoming_retry_succeeds);
    RUN(t_normal_incoming_retry_still_not_ready);
    RUN(t_normal_incoming_retry_loses_connection);
    RUN(t_normal_no_imsconfig_no_retry);
    RUN(t_normal_never_connects);
    RUN(t_wifi_calling_on);
    RUN(t_wifi_calling_on_retry);
    RUN(t_wifi_calling_on_xml_not_found);
    RUN(t_wifi_calling_stale_flag_is_rewritten);
    for (g_case = 0; g_case < 3; g_case++)
        RUN(t_wifi_decided_after_ready_wait);
    RUN(t_push_fails_on_normal_path);
    RUN(t_apply_carrier_xml_zero);
    RUN(t_apply_carrier_xml_zero_other_carrier);
    RUN(t_enable_environment);
    RUN(t_enable_registers_idle_hook);
    RUN(t_appid_boot);
    RUN(t_appid_own_pid);
    RUN(t_appid_other_spawn_ok);
    RUN(t_appid_other_spawn_ok_positional);
    RUN(t_appid_other_spawn_fails);
    RUN(t_appid_other_setxflags_fails);
    RUN(t_appid_other_attr_init_fails);
    RUN(t_appid_proc_open_fails);
    RUN(t_appid_devctl_fails);
    RUN(t_appid_not_checked_for_check_probe_provision);

    printf("%d of %d scenarios failed\n", g_failed, g_run);
    return g_failed ? 1 : 0;
}
