/* Characterization test for src/daemon_monitor.c: the monitor thread's loop (reached through
 * daemon_monitor_start()), daemon_monitor_run_until_stopped(), daemon_monitor_exit_if_stopped() and lifecycle_request_restart().
 *
 * It pins today's behaviour so the file can be split without changing it. It only calls the
 * functions of daemon_monitor.h. The libc calls and every neighbour module are replaced by fakes
 * that record one event line each; a scenario's trace is compared whole. Queries are scripted,
 * never traced.
 *
 * The world is scripted by poll(): poll call number k is "time passing", and step k says what
 * poll returns and what changes in the world meanwhile (a callback). The fake lifecycle_start_worker runs
 * the monitor in a real thread but waits for it to finish, so a scenario is deterministic and
 * never sleeps; a scripted step ends the loop. Each scenario runs in a forked child, since
 * daemon_monitor.c keeps state in statics.
 *
 * Build and run (from the repo root):
 *   cc -std=gnu99 -Wall -Wno-unused-function -Isrc -Itests/qnx tests/test_daemon_monitor.c -lpthread -o build/test_daemon_monitor && ./build/test_daemon_monitor
 */
#include "daemon_fake.h"

#define P_RADIO "/pps/services/cellular/radioctrl/status_public"
#define P_UICC "/pps/services/cellular/uicc/card0/status_private"
#define P_DATA "/pps/services/cds/cnice/status_persistent"
#define P_PHONE "/pps/services/phone/public/status?delta"

/* ---- The world the fakes answer from ---- */
typedef struct
{
    int lte_ok, sim_ok, data_ok, wifi_ok;
} st3;
static struct
{
    st3 state;
    int ims_connected, rrm_pid, voice_off, db_present, data_on, wifi_default, refresh_ret, sim_changed, reconnect_ret;
    time_t now;
    int health_ready; /* ims_registration_check_health() sets *was_ready to this when >= 0 */
    int force_flag; /* <data>/force-ims-voice exists */
    int uptime; /* added to the monotonic clock */
    int screen_off, in_call, sms_pending;
    int settings_restart; /* the next app_requests_poll() requests a restart */
} w;
static int g_open_fails[5]; /* the first N opens of each path fail */
static int g_open_n[5];

/* Declared by daemon_monitor.h, which comes after the fakes */
extern volatile int g_lte_monitor_running;
extern volatile sig_atomic_t g_stop_requested;

/* ---- The libc calls daemon_monitor.c makes ---- */
static int path_index(const char *p)
{
    const char *all[5] = {P_RADIO, P_UICC, P_DATA, P_PHONE, "/pps/services/networking/status_public"};
    for (int i = 0; i < 5; i++)
        if (strcmp(p, all[i]) == 0)
            return i;
    return -1;
}
static int fake_open(const char *path, int flags, ...)
{
    int i = path_index(path);
    ev("open %s", path);
    if (i < 0 || flags != (O_RDONLY | O_NONBLOCK))
    {
        ev("open_unexpected %d", flags);
        return -1;
    }
    return g_open_n[i]++ < g_open_fails[i] ? -1 : 10 + i;
}
static ssize_t fake_read(int fd, void *buf, size_t n)
{
    (void)buf;
    (void)n;
    ev("read %d", fd);
    return 0;
}
static int fake_close(int fd)
{
    ev("close %d", fd);
    return 0;
}
static int fake_access(const char *path, int mode)
{
    if (strcmp(path, "/data/force-ims-voice") != 0 || mode != F_OK)
        ev("access_unexpected %s %d", path, mode);
    return w.force_flag ? 0 : -1;
}
static time_t fake_time(time_t *t)
{
    if (t)
        *t = w.now;
    return w.now;
}
static int fake_clock(clockid_t id, struct timespec *ts)
{
    if (id != CLOCK_MONOTONIC)
        ev("clock_unexpected");
    ts->tv_sec = 777 + w.uptime;
    ts->tv_nsec = 5;
    return 0;
}
static int fake_kill(pid_t pid, int sig)
{
    ev("kill %s %s", pid == getpid() ? "self" : "other", sig == SIGHUP ? "HUP" : "OTHER");
    return 0;
}
static void (*g_sleep_hook[8])(void);
static int g_sleep_n;
static unsigned fake_sleep(unsigned s)
{
    ev("sleep %u", s);
    if (g_sleep_n < 8 && g_sleep_hook[g_sleep_n])
        g_sleep_hook[g_sleep_n++]();
    else
    {
        ev("sleep_overrun");
        g_stop_requested = 1;
    }
    return 0;
}
static void fake_exit(int code)
{
    ev("exit %d", code);
    longjmp(g_exit_jmp, 1);
}
static int g_execv_returns = 1;
static int fake_execv(const char *path, char *const argv[])
{
    char line[300];
    int off = snprintf(line, sizeof(line), "execv %s ", path);
    for (int i = 0; argv[i]; i++)
        off += snprintf(line + off, sizeof(line) - off, "[%s]", argv[i]);
    ev("%s", line);
    if (!g_execv_returns)
    {
        ev("process replaced");
        longjmp(g_exit_jmp, 1);
    }
    errno = ENOENT;
    return -1;
}
static int fake_join(pthread_t t, void **r)
{
    ev("pthread_join running=%d", g_lte_monitor_running);
    return pthread_join(t, r);
}

/* The monitor's poll(): scripted */
struct step
{
    int ret, err;
    short rev[5];
    void (*apply)(void);
};
static const struct step *g_steps;
static int g_nsteps, g_poll_i;
static void end_loop(void);
extern int g_wifi_calling;
static int fake_poll(struct pollfd *p, nfds_t n, int timeout)
{
    char line[120];
    int off = snprintf(line, sizeof(line), "poll timeout=%d fds=", timeout);
    for (nfds_t i = 0; i < n; i++)
    {
        off += snprintf(line + off, sizeof(line) - off, "%s%d", i ? "," : "", p[i].fd);
        if (p[i].events != (POLLIN | POLLPRI))
            ev("poll_events_unexpected %d", (int)i);
    }
    ev("%s", line);
    if (n != (g_wifi_calling ? 5 : 4) + (timeout == 30000 ? 3 : 0))
        ev("poll_nfds_unexpected %d", (int)n);
    if (g_poll_i >= g_nsteps)
    {
        ev("poll_overrun");
        end_loop();
        return 0;
    }
    const struct step *s = &g_steps[g_poll_i++];
    for (int i = 0; i < (int)n; i++)
        p[i].revents = i < 5 ? s->rev[i] : 0;
    if (s->apply)
        s->apply();
    errno = s->err;
    return s->ret;
}

#define open(p, ...) fake_open(p, __VA_ARGS__)
#define read(fd, b, n) fake_read(fd, b, n)
#define close(fd) fake_close(fd)
#define poll(p, n, t) fake_poll(p, n, t)
#define access(p, m) fake_access(p, m)
#define time(p) fake_time(p)
#define clock_gettime(id, ts) fake_clock(id, ts)
#define kill(p, s) fake_kill(p, s)
#define sleep(s) fake_sleep(s)
#define exit(c) fake_exit(c)
#define execv(p, a) fake_execv(p, a)
#define pthread_join(t, r) fake_join(t, r)

#include "../src/daemon_monitor.c"
#include "../src/switches.c"
/* The real lifecycle_request_restart() and flags run under the fake kill; lifecycle_start_worker is the
   fake further down, so the real one is renamed out of the way. */
#define lifecycle_start_worker real_start_worker
#include "../src/platform_lifecycle.c"
#undef lifecycle_start_worker

/* switches.c links write_file(); only switch_set() calls it and this test never does. */
int write_file(const char *path, const char *content, mode_t mode)
{
    (void)path;
    (void)content;
    (void)mode;
    return -1;
}

#undef open
#undef read
#undef close
#undef poll
#undef access
#undef time
#undef clock_gettime
#undef kill
#undef sleep
#undef exit
#undef execv
#undef pthread_join

/* ---- The neighbour modules ---- */
volatile sig_atomic_t g_stop_requested;
volatile sig_atomic_t g_restart_requested;
volatile sig_atomic_t g_reset_stats_requested;
volatile sig_atomic_t g_daemon_indicator_running;
connection_stats_t g_stats;
int g_drop_pending;
int g_force_ims_voice;
radio_state_t g_radio_state;
char g_data_path[512] = "/data";
char g_init_path[512] = "/init";
int g_verbose;
int g_wifi_calling;
void init_slog2_logging(const char *n) { (void)n; }

/* lifecycle_start_worker(): a real thread, waited for, so the scenario never races it */
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cv = PTHREAD_COND_INITIALIZER;
static int g_done;
static void *(*g_fn)(void *);
static void *trampoline(void *arg)
{
    (void)arg;
    g_fn(NULL);
    pthread_mutex_lock(&g_mu);
    g_done = 1;
    pthread_cond_signal(&g_cv);
    pthread_mutex_unlock(&g_mu);
    return NULL;
}
int lifecycle_start_worker(pthread_t *thread, void *(*fn)(void *))
{
    ev("lifecycle_start_worker");
    g_fn = fn;
    g_done = 0;
    pthread_create(thread, NULL, trampoline, NULL);
    pthread_mutex_lock(&g_mu);
    while (!g_done)
        pthread_cond_wait(&g_cv, &g_mu);
    pthread_mutex_unlock(&g_mu);
    return 0;
}

radio_state_t radio_state_read(void)
{
    radio_state_t s = {w.state.lte_ok, w.state.sim_ok, w.state.data_ok, w.state.wifi_ok};
    return s;
}
int radio_state_ready(const radio_state_t *st) { return (st->lte_ok || st->wifi_ok) && st->sim_ok && st->data_ok; }
int ims_status_registered(void) { return w.ims_connected; }
int sim_identity_changed(void) { return w.sim_changed; }
int carrier_publish_list_present(void) { return w.db_present; }
int pps_attr_contains(const char *path, const char *attr, const char *expected)
{
    if (strcmp(path, P_DATA) == 0 && strcmp(attr, "data_service_mode") == 0 && strcmp(expected, "ON") == 0)
        return w.data_on;
    if (strcmp(path, "/pps/services/networking/status_public") == 0 && strcmp(attr, "default_interface") == 0 &&
        strcmp(expected, "bcm") == 0)
        return w.wifi_default;
    ev("pps_check_unexpected %s %s %s", path, attr, expected);
    return 0;
}
int find_pid_by_name(const char *name, int strict)
{
    if (strcmp(name, "ims_rrm") == 0 && strict == 0)
        return w.rrm_pid;
    ev("find_unexpected %s %d", name, strict);
    return 0;
}
int dial_call_active(void) { return w.in_call; }
int daemon_idle_open(struct pollfd *fds)
{
    if (!w.screen_off)
        return 0;
    for (int i = 0; i < 3; i++)
        fds[i] = (struct pollfd){.fd = 20 + i, .events = POLLIN | POLLPRI};
    return 3;
}
void daemon_idle_close(struct pollfd *fds, int count) { (void)fds, (void)count; }
int dial_state_voice_off(void) { return w.voice_off; }
void radio_state_log_transition(radio_state_t o, radio_state_t n)
{
    ev("radio_state_log_transition %d%d%d -> %d%d%d", o.lte_ok, o.sim_ok, o.data_ok, n.lte_ok, n.sim_ok, n.data_ok);
}
void ims_stats_reset(void) { ev("ims_stats_reset"); }
void ims_stats_export_to_file(void) { ev("ims_stats_export_to_file"); }
void ims_stats_on_drop(void) { ev("ims_stats_on_drop"); }
void ims_stats_on_success(void) { ev("ims_stats_on_success"); }
void ims_stats_on_failure(void) { ev("ims_stats_on_failure"); }
void ims_routes_add_missing(void) { ev("ims_routes_add_missing"); }
void ims_snapshot_poll(void) {}
void ims_snapshot_phone(const char *delta) { (void)delta; }
void app_requests_poll(void)
{
    ev("app_requests_poll");
    if (w.settings_restart)
    {
        w.settings_restart = 0;
        g_restart_requested = 1;
    }
}
void app_requests_phone_changed(void) { ev("app_requests_phone_changed"); }
int carrier_publish_refresh_list(int force)
{
    ev("carrier_publish_refresh_list %d", force);
    return w.refresh_ret;
}
void ims_voice_flag_sync(int allowed) { ev("ims_voice_flag_sync %d", allowed); }
void ims_registration_check_health(int *was_ready)
{
    ev("ims_registration_check_health was_ready=%d", *was_ready);
    if (w.health_ready >= 0)
        *was_ready = w.health_ready;
}
void ims_watchdog_check(void) { ev("ims_watchdog_check"); }
void ims_watchdog_check_sms(void) { ev("ims_watchdog_check_sms"); }
int ims_watchdog_sms_pending(void) { return w.sms_pending; }
void daemon_handover_flag_check(void) {}
void radio_gps_check(void) {}
void daemon_ims_unload_check(void) {}
int ims_routes_tunnel_up(void) { return 0; }
void wifi_epdg_login_check(int tunnel_up) { (void)tunnel_up; }
void data_dns_check(void) { ev("data_dns_check"); }
void data_reattach_check(void) { ev("data_reattach_check"); }
void ims_service_stop(void) { ev("ims_service_stop"); }
void daemon_indicator_stop(void) { ev("daemon_indicator_stop"); }
int ims_registration_reconnect(void)
{
    ev("ims_registration_reconnect");
    return w.reconnect_ret;
}
void daemon_log_stop_sender(void) { ev("daemon_log_stop_sender"); }

/* ---- Scenario helpers ---- */
static void begin(void)
{
    memset(&w, 0, sizeof(w));
    w.state = (st3){1, 1, 1};
    w.ims_connected = 1;
    w.rrm_pid = 1234;
    w.db_present = 1;
    w.data_on = 1;
    w.health_ready = -1;
    w.now = 1000;
    g_stats.drop_time.tv_sec = 1;
    g_stats.drop_time.tv_nsec = 2;
}
static void end_loop(void) { g_lte_monitor_running = 0; }
#define STATE_FN(name, l, s, d) static void name(void) { w.state = (st3){l, s, d}; }
STATE_FN(st_111, 1, 1, 1)
STATE_FN(st_011, 0, 1, 1)
STATE_FN(st_101, 1, 0, 1)
STATE_FN(st_110, 1, 1, 0)
STATE_FN(st_001, 0, 0, 1)
STATE_FN(st_010, 0, 1, 0)
STATE_FN(st_000, 0, 0, 0)
static void a_rrm_gone(void) { w.rrm_pid = 0; }
static void a_sim_changed(void) { w.sim_changed = 1; }
static void a_sim_changed_and_lte_lost(void) { w.sim_changed = 1, w.state = (st3){0, 1, 1}; }
static void a_sim_changed_and_sim_lost(void) { w.sim_changed = 1, w.state = (st3){1, 0, 1}; }
static void a_reset_request(void) { g_reset_stats_requested = 1; }
static void a_data_on(void) { w.data_on = 1; }
static void a_db_missing(void) { w.db_present = 0; }
static void a_ready_and_rrm_running(void) { w.state = (st3){1, 1, 1}; w.rrm_pid = 99; }
#define NOW_FN(name, t) static void name(void) { w.now = t; }
NOW_FN(now_1299, 1299)
NOW_FN(now_1300, 1300)
static void a_now_1600_downloaded(void) { w.now = 1600, w.refresh_ret = 1; }

#define TMO(f) {.ret = 0, .apply = f}
#define EVT(a, b, c, d, f) {.ret = 1, .rev = {a, b, c, d}, .apply = f}
#define EVT_ALL(f) EVT(POLLIN, POLLIN, POLLIN, POLLIN, f)
#define ERR(e) {.ret = -1, .err = e}
#define STOP {.ret = 0, .apply = end_loop}
#define STEPS(...)                                                  \
    static const struct step s_[] = {__VA_ARGS__};                   \
    g_steps = s_;                                                    \
    g_nsteps = (int)(sizeof(s_) / sizeof(s_[0]))

#define OPENS "lifecycle_start_worker", "open " P_RADIO, "open " P_UICC, "open " P_DATA, "open " P_PHONE
#define EXIT4 "ims_voice_flag_sync 0", "close 10", "close 11", "close 12", "close 13"
#define EXIT3 "ims_voice_flag_sync 0", "close 10", "close 11", "close 12"
/* One pass without a state change: the checks in their order */
#define PASS(wr)                                                                                     \
    "ims_routes_add_missing", "app_requests_poll", "ims_voice_flag_sync 1", "ims_registration_check_health was_ready=" #wr, \
    "ims_watchdog_check", "ims_watchdog_check_sms", "data_dns_check", "data_reattach_check"
#define POLL(t) "poll timeout=" #t " fds=10,11,12,13"
#define REOPENS                                                                                      \
    "open " P_RADIO, "log [BBE] PPS_OPENED: " P_RADIO, "open " P_UICC, "log [BBE] PPS_OPENED: " P_UICC, \
        "open " P_DATA, "log [BBE] PPS_OPENED: " P_DATA, "open " P_PHONE, "log [BBE] PPS_OPENED: " P_PHONE
#define OPEN_FAILED_LOG "log [BBE] PPS_OPEN_FAILED: " P_PHONE

static void run_monitor(void) { daemon_monitor_start(); }
static int guarded_call(void (*fn)(void))
{
    if (setjmp(g_exit_jmp) == 0)
    {
        fn();
        return 0;
    }
    return 1;
}
static int g_case;

/* ====================================================================================== */
/* Start                                                                                   */
/* ====================================================================================== */
/* Any object that fails to open is logged, skipped by poll() and opened again on the next pass. */
static void t_open_fails_radio_then_reopens(void)
{
    begin();
    g_open_fails[0] = 1;
    STEPS(STOP);
    run_monitor();
    EXPECT_EVENTS("lifecycle_start_worker", "open " P_RADIO, "log [BBE] PPS_OPEN_FAILED: " P_RADIO,
                  "open " P_UICC, "open " P_DATA, "open " P_PHONE, "open " P_RADIO, "log [BBE] PPS_OPENED: " P_RADIO, PASS(1), POLL(5000), EXIT4);
}
static void t_open_fails_uicc_then_reopens(void)
{
    begin();
    g_open_fails[1] = 2;
    STEPS(TMO(NULL), STOP);
    run_monitor();
    EXPECT_EVENTS("lifecycle_start_worker", "open " P_RADIO, "open " P_UICC, "log [BBE] PPS_OPEN_FAILED: " P_UICC,
                  "open " P_DATA, "open " P_PHONE, "open " P_UICC, PASS(1), "poll timeout=5000 fds=10,-1,12,13",
                  "open " P_UICC, "log [BBE] PPS_OPENED: " P_UICC, PASS(1), POLL(5000), EXIT4);
}
static void t_open_fails_data_stays_closed(void)
{
    begin();
    g_open_fails[2] = 99;
    STEPS(EVT_ALL(NULL), STOP);
    run_monitor();
    EXPECT_EVENTS("lifecycle_start_worker", "open " P_RADIO, "open " P_UICC, "open " P_DATA,
                  "log [BBE] PPS_OPEN_FAILED: " P_DATA, "open " P_PHONE, "open " P_DATA, PASS(1), "poll timeout=5000 fds=10,11,-1,13", "read 10",
                  "read 11", "read 13", "app_requests_phone_changed", "open " P_DATA, PASS(1),
                  "poll timeout=5000 fds=10,11,-1,13", "ims_voice_flag_sync 0", "close 10", "close 11", "close 13");
}
static void t_open_fails_phone_then_reopens(void)
{
    begin();
    g_open_fails[3] = 2; /* the start and the first pass fail, the second pass opens it */
    STEPS(TMO(NULL), STOP);
    run_monitor();
    EXPECT_EVENTS(OPENS, OPEN_FAILED_LOG,
                  "open " P_PHONE, PASS(1), "poll timeout=5000 fds=10,11,12,-1",
                  "open " P_PHONE, "log [BBE] PPS_OPENED: " P_PHONE, PASS(1), POLL(5000),
                  EXIT4);
}
static void t_phone_closed_events_not_read(void)
{
    begin();
    g_open_fails[3] = 99;
    STEPS(EVT_ALL(NULL), STOP);
    run_monitor();
    EXPECT_EVENTS(OPENS, OPEN_FAILED_LOG,
                  "open " P_PHONE, PASS(1), "poll timeout=5000 fds=10,11,12,-1", "read 10", "read 11", "read 12",
                  "open " P_PHONE, PASS(1), "poll timeout=5000 fds=10,11,12,-1",
                  EXIT3);
}
static void t_start_again_after_the_flag_was_cleared(void)
{
    begin();
    STEPS(STOP);
    daemon_monitor_start();
    CHECK_INT("flag cleared by the scripted end", g_lte_monitor_running, 0);
    daemon_monitor_start(); /* the flag is 0 again: a second thread starts */
    int starts = 0;
    for (int i = 0; i < g_nev; i++)
        starts += strcmp(g_ev[i], "lifecycle_start_worker") == 0;
    CHECK_INT("two starts after the flag was cleared", starts, 2);
}
static void t_start_is_noop_while_flag_set(void)
{
    begin();
    g_lte_monitor_running = 1;
    run_monitor();
    EXPECT_NONE();
}
static void t_flag_set_after_a_dead_thread_blocks_restart(void)
{
    begin();
    w.settings_restart = 1; /* the loop breaks, the flag stays set */
    run_monitor();
    g_nev = 0;
    run_monitor(); /* the flag is still 1: no new thread */
    EXPECT_NONE();
}
static void t_initial_state_and_force_flag(void)
{
    begin();
    w.state = (st3){1, 1, 0};
    w.ims_connected = 1;
    w.force_flag = 1;
    g_force_ims_voice = 0;
    STEPS(STOP);
    run_monitor();
    CHECK_INT("g_radio_state.lte", g_radio_state.lte_ok, 1);
    CHECK_INT("g_radio_state.sim", g_radio_state.sim_ok, 1);
    CHECK_INT("g_radio_state.data", g_radio_state.data_ok, 0);
    CHECK_INT("force flag file read into g_force_ims_voice", g_force_ims_voice, 1);
}
static void t_force_flag_cleared_when_file_missing(void)
{
    begin();
    w.force_flag = 0;
    g_force_ims_voice = 1;
    STEPS(STOP);
    run_monitor();
    CHECK_INT("g_force_ims_voice", g_force_ims_voice, 0);
}
/* Initial was_ready: ready and connected; ready only; connected only */
static void t_initial_was_ready(void)
{
    begin();
    STEPS(STOP);
    run_monitor();
    EXPECT_EVENTS(OPENS, PASS(1), POLL(5000), EXIT4);
    CHECK_INT("drop_time untouched when ready", g_stats.drop_time.tv_sec, 1);
    CHECK_INT("drop_time untouched when ready (ns)", g_stats.drop_time.tv_nsec, 2);
}
static void t_initial_not_connected_times_recovery(void)
{
    begin();
    w.ims_connected = 0;
    STEPS(STOP);
    run_monitor();
    EXPECT_EVENTS(OPENS, PASS(0), POLL(1000), EXIT4);
    CHECK_INT("drop_time set from the monotonic clock", g_stats.drop_time.tv_sec, 777);
    CHECK_INT("drop_time set from the monotonic clock (ns)", g_stats.drop_time.tv_nsec, 5);
}
static void t_initial_state_not_ready(void)
{
    begin();
    w.state = (st3){0, 1, 1};
    STEPS(STOP);
    run_monitor();
    EXPECT_EVENTS(OPENS, PASS(0), POLL(5000), EXIT4);
    CHECK_INT("drop_time set", g_stats.drop_time.tv_sec, 777);
}

/* ====================================================================================== */
/* One pass: the order of the checks                                                        */
/* ====================================================================================== */
static void t_pass_order(void)
{
    begin();
    g_reset_stats_requested = 1;
    g_open_fails[3] = 1;
    w.db_present = 0; /* retry runs, downloads nothing */
    w.refresh_ret = 0;
    STEPS(STOP);
    run_monitor();
    EXPECT_EVENTS(OPENS, OPEN_FAILED_LOG,
                  "ims_stats_reset", "ims_stats_export_to_file", "open " P_PHONE, "log [BBE] PPS_OPENED: " P_PHONE,
                  "ims_routes_add_missing", "app_requests_poll", "carrier_publish_refresh_list 0", "ims_voice_flag_sync 1",
                  "ims_registration_check_health was_ready=1", "ims_watchdog_check", "ims_watchdog_check_sms", "data_dns_check", "data_reattach_check", POLL(5000),
                  EXIT4);
    CHECK_INT("reset request consumed", g_reset_stats_requested, 0);
}
static void t_stats_reset_arrives_while_polling(void)
{
    begin();
    STEPS(TMO(a_reset_request), STOP);
    run_monitor();
    EXPECT_EVENTS(OPENS, PASS(1), POLL(5000), "ims_stats_reset", "ims_stats_export_to_file", PASS(1), POLL(5000), EXIT4);
    CHECK_INT("reset request consumed", g_reset_stats_requested, 0);
}
static void t_stop_flag_does_not_end_the_loop(void)
{
    begin();
    g_stop_requested = 1;
    STEPS(TMO(NULL), STOP);
    run_monitor();
    EXPECT_EVENTS(OPENS, PASS(1), POLL(5000), PASS(1), POLL(5000), EXIT4);
}
static void t_poll_timeout_goes_straight_to_next_pass(void)
{
    begin();
    STEPS(TMO(NULL), TMO(NULL), STOP);
    run_monitor();
    EXPECT_EVENTS(OPENS, PASS(1), POLL(5000), PASS(1), POLL(5000), PASS(1), POLL(5000), EXIT4);
}

/* Poll timeout: 1000 only while waiting for IMS (not ready before, state ready, VoLTE not off) */
static void t_poll_timeout_choice(void)
{
    static const struct
    {
        int ims_connected, voice_off;
        st3 state;
        const char *pass;
        const char *poll;
    } t[] = {
        {0, 0, {1, 1, 1}, "ims_registration_check_health was_ready=0", "poll timeout=1000 fds=10,11,12,13"},
        {0, 1, {1, 1, 1}, "ims_registration_check_health was_ready=0", "poll timeout=5000 fds=10,11,12,13"},
        {1, 0, {1, 1, 1}, "ims_registration_check_health was_ready=1", "poll timeout=5000 fds=10,11,12,13"},
        {1, 1, {1, 1, 1}, "ims_registration_check_health was_ready=1", "poll timeout=5000 fds=10,11,12,13"},
        {1, 0, {0, 1, 1}, "ims_registration_check_health was_ready=0", "poll timeout=5000 fds=10,11,12,13"},
        {0, 0, {1, 0, 1}, "ims_registration_check_health was_ready=0", "poll timeout=5000 fds=10,11,12,13"},
        {0, 0, {1, 1, 0}, "ims_registration_check_health was_ready=0", "poll timeout=5000 fds=10,11,12,13"},
    };
    begin();
    w.ims_connected = t[g_case].ims_connected;
    w.voice_off = t[g_case].voice_off;
    w.state = t[g_case].state;
    STEPS(STOP);
    run_monitor();
    EXPECT_EVENTS(OPENS, "ims_routes_add_missing", "app_requests_poll", "ims_voice_flag_sync 1", t[g_case].pass,
                  "ims_watchdog_check", "ims_watchdog_check_sms", "data_dns_check", "data_reattach_check", t[g_case].poll, EXIT4);
}
#define POLL_IDLE "poll timeout=30000 fds=10,11,12,13,20,21,22"
static void a_59s(void) { w.uptime += 59; }
static void a_1s(void) { w.uptime += 1; }
static void a_60s(void) { w.uptime += 60; }
/* The screen off and nothing happening for 60 s: long waits, until any event. */
static void t_idle_after_a_quiet_minute(void)
{
    begin();
    w.screen_off = 1;
    STEPS(TMO(a_59s), TMO(a_1s), TMO(NULL), EVT(0, 0, 0, 0, NULL), TMO(a_60s), STOP);
    run_monitor();
    EXPECT_EVENTS(OPENS, PASS(1), POLL(5000), PASS(1), POLL(5000), PASS(1), POLL_IDLE, PASS(1), POLL_IDLE,
                  PASS(1), POLL(5000), PASS(1), POLL_IDLE, EXIT4);
}
static void t_idle_ends_when_registration_changes(void)
{
    begin();
    w.screen_off = 1;
    w.ims_connected = 0;
    w.health_ready = 1; /* registered by the first pass */
    STEPS(TMO(a_60s), STOP);
    w.uptime = 0;
    run_monitor();
    EXPECT_EVENTS(OPENS, PASS(0), POLL(5000), PASS(1), POLL_IDLE, EXIT4);
}
/* Each of these keeps the short timeout, however long it is quiet. */
static void t_never_idle(void)
{
    begin();
    w.screen_off = 1;
    if (g_case == 0)
        w.screen_off = 0;
    else if (g_case == 1)
        w.in_call = 1;
    else if (g_case == 2)
        w.rrm_pid = 0;
    else if (g_case == 3)
        w.sms_pending = 1;
    STEPS(TMO(a_60s), STOP);
    run_monitor();
    EXPECT_EVENTS(OPENS, PASS(1), POLL(5000), PASS(1), POLL(5000), EXIT4);
}
/* A network that refuses IMS for good was polled every second. */
static void t_idle_while_ims_stays_refused(void)
{
    begin();
    w.screen_off = 1;
    w.ims_connected = 0;
    STEPS(TMO(a_60s), STOP);
    run_monitor();
    EXPECT_EVENTS(OPENS, PASS(0), POLL(1000), PASS(0), POLL_IDLE, EXIT4);
}
static void t_never_idle_with_wifi_calling(void)
{
    begin();
    w.screen_off = 1;
    g_wifi_calling = 1;
    STEPS(TMO(a_60s), TMO(NULL), STOP);
    run_monitor();
    for (int i = 0; i < g_nev; i++)
        if (strstr(g_ev[i], "poll timeout=30000"))
            CHECK_INT("long wait with Wi-Fi calling on", 1, 0);
}
static void t_poll_timeout_follows_health_check(void)
{
    /* ims_registration_check_health() may set was_ready: the timeout is read after it */
    begin();
    w.ims_connected = 0;
    w.health_ready = 1;
    STEPS(TMO(NULL), STOP);
    run_monitor();
    EXPECT_EVENTS(OPENS, PASS(0), POLL(5000), PASS(1), POLL(5000), EXIT4);
}
static void t_poll_timeout_back_to_1000_when_health_clears(void)
{
    begin();
    w.health_ready = 0;
    STEPS(STOP);
    run_monitor();
    EXPECT_EVENTS(OPENS, PASS(1), POLL(1000), EXIT4);
}

/* ====================================================================================== */
/* Events                                                                                  */
/* ====================================================================================== */
static void t_events_read_and_phone_notified(void)
{
    begin();
    STEPS(EVT(POLLIN, 0, 0, 0, NULL), EVT(0, POLLPRI, 0, 0, NULL), EVT(0, 0, POLLIN | POLLPRI, 0, NULL),
          EVT(0, 0, 0, POLLIN, NULL), EVT(POLLPRI, 0, 0, POLLPRI, NULL), EVT_ALL(NULL),
          EVT(POLLHUP | POLLERR, POLLHUP, POLLERR, POLLHUP | POLLERR, NULL), STOP);
    run_monitor();
    EXPECT_EVENTS(OPENS,
                  PASS(1), POLL(5000), "read 10",
                  PASS(1), POLL(5000), "read 11",
                  PASS(1), POLL(5000), "read 12",
                  PASS(1), POLL(5000), "read 13", "app_requests_phone_changed",
                  PASS(1), POLL(5000), "read 10", "read 13", "app_requests_phone_changed",
                  PASS(1), POLL(5000), "read 10", "read 11", "read 12", "read 13", "app_requests_phone_changed",
                  PASS(1), POLL(5000), "close 10", "close 11", "close 12", "close 13", REOPENS,
                  PASS(1), POLL(5000),
                  EXIT4);
}
/* Data and a hang-up together: read first, then closed. POLLNVAL closes too. */
static void t_hangup_with_data_read_then_closed(void)
{
    begin();
    STEPS(EVT(POLLIN | POLLHUP, POLLNVAL, 0, POLLPRI | POLLERR, NULL), STOP);
    run_monitor();
    EXPECT_EVENTS(OPENS, PASS(1), POLL(5000), "read 10", "close 10", "close 11", "read 13",
                  "app_requests_phone_changed", "close 13", "open " P_RADIO, "log [BBE] PPS_OPENED: " P_RADIO,
                  "open " P_UICC, "log [BBE] PPS_OPENED: " P_UICC, "open " P_PHONE, "log [BBE] PPS_OPENED: " P_PHONE,
                  PASS(1), POLL(5000), EXIT4);
}
static void t_poll_eintr_continues(void)
{
    begin();
    STEPS(ERR(EINTR), STOP);
    run_monitor();
    EXPECT_EVENTS(OPENS, PASS(1), POLL(5000), PASS(1), POLL(5000), EXIT4);
}
static void s_noop(void) {}
/* A poll error is logged once per run of errors, waits 1 s, and the loop goes on. */
static void t_poll_error_keeps_running(void)
{
    begin();
    g_sleep_hook[0] = g_sleep_hook[1] = g_sleep_hook[2] = s_noop;
    STEPS(ERR(EIO), ERR(EBADF), TMO(NULL), ERR(EIO), STOP);
    run_monitor();
    char eio[80];
    snprintf(eio, sizeof(eio), "log [BBE] POLL_FAILED: %s", strerror(EIO));
    EXPECT_EVENTS(OPENS, PASS(1), POLL(5000), eio, "sleep 1", PASS(1), POLL(5000), "sleep 1", PASS(1), POLL(5000),
                  PASS(1), POLL(5000), eio, "sleep 1", PASS(1), POLL(5000), EXIT4);
    CHECK_INT("the scripted end cleared the flag", g_lte_monitor_running, 0);
}
static void t_exit_closes_open_descriptors_only(void)
{
    begin();
    g_open_fails[3] = 99;
    STEPS(STOP);
    run_monitor();
    EXPECT_EVENTS(OPENS, OPEN_FAILED_LOG, "open " P_PHONE, PASS(1), "poll timeout=5000 fds=10,11,12,-1", EXIT3);
}

/* ====================================================================================== */
/* State changes                                                                           */
/* ====================================================================================== */
/* ready -> something lost: ims_rrm stopped only when the SIM or mobile data went */
static void t_ready_to_lost(void)
{
    static const struct
    {
        void (*apply)(void);
        const char *transition;
        int stops;
    } t[] = {
        {st_011, "radio_state_log_transition 111 -> 011", 0}, {st_101, "radio_state_log_transition 111 -> 101", 1},
        {st_110, "radio_state_log_transition 111 -> 110", 1}, {st_001, "radio_state_log_transition 111 -> 001", 1},
        {st_010, "radio_state_log_transition 111 -> 010", 1}, {st_000, "radio_state_log_transition 111 -> 000", 1},
    };
    begin();
    const struct step s_[] = {EVT(POLLIN, 0, 0, 0, t[g_case].apply), STOP};
    g_steps = s_;
    g_nsteps = 2;
    run_monitor();
    if (t[g_case].stops)
        EXPECT_EVENTS(OPENS, PASS(1), POLL(5000), "read 10", t[g_case].transition, "ims_stats_on_drop", "ims_service_stop", PASS(0), POLL(5000), EXIT4);
    else
        EXPECT_EVENTS(OPENS, PASS(1), POLL(5000), "read 10", t[g_case].transition, "ims_stats_on_drop", PASS(0), POLL(5000), EXIT4);
    CHECK_INT("g_radio_state replaced", g_radio_state.lte_ok, w.state.lte_ok);
    CHECK_INT("g_radio_state replaced (sim)", g_radio_state.sim_ok, w.state.sim_ok);
    CHECK_INT("g_radio_state replaced (data)", g_radio_state.data_ok, w.state.data_ok);
}
static void t_lost_while_not_was_ready_counts_nothing(void)
{
    begin();
    w.ims_connected = 0; /* ready, but IMS was not up: no drop to count */
    STEPS(EVT(POLLIN, 0, 0, 0, st_101), STOP);
    run_monitor();
    EXPECT_EVENTS(OPENS, PASS(0), POLL(1000), "read 10", "radio_state_log_transition 111 -> 101", PASS(0), POLL(5000), EXIT4);
}
static void t_event_without_change_does_nothing(void)
{
    begin();
    STEPS(EVT(POLLIN, 0, 0, 0, st_111), STOP);
    run_monitor();
    EXPECT_EVENTS(OPENS, PASS(1), POLL(5000), "read 10", PASS(1), POLL(5000), EXIT4);
}
static void t_restored_reconnect_succeeds(void)
{
    begin();
    w.state = (st3){0, 1, 1};
    w.rrm_pid = 0;
    w.reconnect_ret = 1;
    STEPS(EVT(POLLIN, 0, 0, 0, st_111), STOP);
    run_monitor();
    EXPECT_EVENTS(OPENS, PASS(0), POLL(5000), "read 10", "radio_state_log_transition 011 -> 111",
                  "log [BBE] RESTORED: STARTING_RECONNECT", "ims_registration_reconnect", "ims_stats_on_success",
                  PASS(1), POLL(5000), EXIT4);
}
static void t_restored_reconnect_fails(void)
{
    begin();
    w.state = (st3){0, 1, 1};
    w.rrm_pid = 0;
    w.reconnect_ret = 0;
    STEPS(EVT(POLLIN, 0, 0, 0, st_111), STOP);
    run_monitor();
    EXPECT_EVENTS(OPENS, PASS(0), POLL(5000), "read 10", "radio_state_log_transition 011 -> 111",
                  "log [BBE] RESTORED: STARTING_RECONNECT", "ims_registration_reconnect", "ims_stats_on_failure",
                  PASS(0), POLL(1000), EXIT4);
}
static void t_restored_rrm_running_no_reconnect(void)
{
    begin();
    w.state = (st3){0, 1, 1};
    w.rrm_pid = 555;
    STEPS(EVT(POLLIN, 0, 0, 0, st_111), STOP);
    run_monitor();
    EXPECT_EVENTS(OPENS, PASS(0), POLL(5000), "read 10", "radio_state_log_transition 011 -> 111", PASS(0), POLL(1000), EXIT4);
}
static void t_restored_voice_off_no_reconnect(void)
{
    begin();
    w.state = (st3){0, 1, 1};
    w.rrm_pid = 0;
    w.voice_off = 1;
    STEPS(EVT(POLLIN, 0, 0, 0, st_111), STOP);
    run_monitor();
    EXPECT_EVENTS(OPENS, PASS(0), POLL(5000), "read 10", "radio_state_log_transition 011 -> 111", PASS(0), POLL(5000), EXIT4);
}
static void t_not_ready_stays_not_ready(void)
{
    begin();
    w.state = (st3){0, 1, 1};
    w.rrm_pid = 0;
    STEPS(EVT(POLLIN, 0, 0, 0, st_001), EVT(0, POLLIN, 0, 0, st_000), STOP);
    run_monitor();
    EXPECT_EVENTS(OPENS, PASS(0), POLL(5000), "read 10", "radio_state_log_transition 011 -> 001", PASS(0), POLL(5000), "read 11",
                  "radio_state_log_transition 001 -> 000", PASS(0), POLL(5000), EXIT4);
}
static void t_drop_then_restore_full_cycle(void)
{
    begin();
    w.reconnect_ret = 1;
    STEPS(EVT(POLLIN, 0, 0, 0, st_101), EVT(0, POLLIN, 0, 0, a_rrm_gone), EVT(0, POLLIN, 0, 0, st_111), STOP);
    run_monitor();
    /* The third event is the restore: the state change was applied by the second step's world */
    EXPECT_EVENTS(OPENS, PASS(1), POLL(5000), "read 10", "radio_state_log_transition 111 -> 101", "ims_stats_on_drop", "ims_service_stop",
                  PASS(0), POLL(5000), "read 11",
                  PASS(0), POLL(5000), "read 11", "radio_state_log_transition 101 -> 111", "log [BBE] RESTORED: STARTING_RECONNECT",
                  "ims_registration_reconnect", "ims_stats_on_success", PASS(1), POLL(5000), EXIT4);
}

/* ====================================================================================== */
/* SIM from another carrier, restart requests                                              */
/* ====================================================================================== */
static void t_other_carrier_sim_restarts(void)
{
    begin();
    STEPS(EVT(0, POLLIN, 0, 0, a_sim_changed));
    run_monitor();
    EXPECT_EVENTS(OPENS, PASS(1), POLL(5000), "read 11", "kill self HUP", EXIT4);
    CHECK_INT("g_restart_requested", g_restart_requested, 1);
    CHECK_INT("the flag is still set: the thread ended itself", g_lte_monitor_running, 1);
}
static void t_other_carrier_sim_wins_over_state_change(void)
{
    begin();
    STEPS(EVT(POLLIN, 0, 0, 0, a_sim_changed_and_lte_lost));
    run_monitor();
    EXPECT_EVENTS(OPENS, PASS(1), POLL(5000), "read 10", "kill self HUP", EXIT4);
    CHECK_INT("state not replaced", g_radio_state.lte_ok, 1);
}
static void t_other_carrier_ignored_when_sim_lost(void)
{
    begin();
    STEPS(EVT(0, POLLIN, 0, 0, a_sim_changed_and_sim_lost), STOP);
    run_monitor();
    EXPECT_EVENTS(OPENS, PASS(1), POLL(5000), "read 11", "radio_state_log_transition 111 -> 101", "ims_stats_on_drop", "ims_service_stop",
                  PASS(0), POLL(5000), EXIT4);
    CHECK_INT("no restart", g_restart_requested, 0);
}
static void t_restart_in_settings_poll_ends_before_other_checks(void)
{
    begin();
    w.settings_restart = 1;
    w.db_present = 0; /* would retry, if it got that far */
    STEPS(STOP);
    run_monitor();
    EXPECT_EVENTS(OPENS, "ims_routes_add_missing", "app_requests_poll", EXIT4);
    CHECK_INT("g_restart_requested", g_restart_requested, 1);
    CHECK_INT("the flag is still set", g_lte_monitor_running, 1);
}
static void t_restart_requested_before_start_ends_after_settings_poll(void)
{
    begin();
    g_restart_requested = 1;
    STEPS(STOP);
    run_monitor();
    EXPECT_EVENTS(OPENS, "ims_routes_add_missing", "app_requests_poll", EXIT4);
}
static void t_stats_reset_before_restart_check(void)
{
    begin();
    g_reset_stats_requested = 1;
    g_restart_requested = 1;
    run_monitor();
    EXPECT_EVENTS(OPENS, "ims_stats_reset", "ims_stats_export_to_file", "ims_routes_add_missing", "app_requests_poll", EXIT4);
}

/* ====================================================================================== */
/* Carrier list retry                                                                      */
/* ====================================================================================== */
static void t_db_retry_timeline(void)
{
    begin();
    w.db_present = 0;
    w.now = 1000;
    w.refresh_ret = 0;
    STEPS(TMO(now_1299), TMO(now_1300), TMO(a_now_1600_downloaded), STOP);
    run_monitor();
    EXPECT_EVENTS(OPENS,
                  /* 1000: first try */
                  "ims_routes_add_missing", "app_requests_poll", "carrier_publish_refresh_list 0", "ims_voice_flag_sync 1",
                  "ims_registration_check_health was_ready=1", "ims_watchdog_check", "ims_watchdog_check_sms", "data_dns_check", "data_reattach_check", POLL(5000),
                  /* 1299: 299 s later, not yet */
                  PASS(1), POLL(5000),
                  /* 1300: 300 s later, again */
                  "ims_routes_add_missing", "app_requests_poll", "carrier_publish_refresh_list 0", "ims_voice_flag_sync 1",
                  "ims_registration_check_health was_ready=1", "ims_watchdog_check", "ims_watchdog_check_sms", "data_dns_check", "data_reattach_check", POLL(5000),
                  /* 1600: 300 s later, downloaded: restart, nothing else this pass */
                  "ims_routes_add_missing", "app_requests_poll", "carrier_publish_refresh_list 0",
                  "log [BBE] CARRIER_DB_RETRY: downloaded, restarting", "kill self HUP",
                  EXIT4);
    CHECK_INT("g_restart_requested", g_restart_requested, 1);
    CHECK_INT("the flag is still set", g_lte_monitor_running, 1);
}
static void t_db_retry_negative_result_is_not_a_download(void)
{
    begin();
    w.db_present = 0;
    w.refresh_ret = -1;
    STEPS(STOP);
    run_monitor();
    EXPECT_EVENTS(OPENS, "ims_routes_add_missing", "app_requests_poll", "carrier_publish_refresh_list 0", "ims_voice_flag_sync 1",
                  "ims_registration_check_health was_ready=1", "ims_watchdog_check", "ims_watchdog_check_sms", "data_dns_check", "data_reattach_check", POLL(5000), EXIT4);
    CHECK_INT("no restart", g_restart_requested, 0);
}
static void t_db_retry_download_on_first_try(void)
{
    begin();
    w.db_present = 0;
    w.refresh_ret = 3; /* any count above 0 */
    run_monitor();
    EXPECT_EVENTS(OPENS, "ims_routes_add_missing", "app_requests_poll", "carrier_publish_refresh_list 0",
                  "log [BBE] CARRIER_DB_RETRY: downloaded, restarting", "kill self HUP", EXIT4);
}
static void t_db_not_retried_when_present(void)
{
    begin();
    w.db_present = 1;
    STEPS(TMO(a_db_missing), STOP);
    run_monitor();
    EXPECT_EVENTS(OPENS, PASS(1), POLL(5000),
                  "ims_routes_add_missing", "app_requests_poll", "carrier_publish_refresh_list 0", "ims_voice_flag_sync 1",
                  "ims_registration_check_health was_ready=1", "ims_watchdog_check", "ims_watchdog_check_sms", "data_dns_check", "data_reattach_check", POLL(5000),
                  EXIT4);
}
static void t_db_not_retried_when_data_off(void)
{
    begin();
    w.db_present = 0;
    w.data_on = 0;
    STEPS(TMO(a_data_on), STOP);
    run_monitor();
    EXPECT_EVENTS(OPENS, PASS(1), POLL(5000),
                  "ims_routes_add_missing", "app_requests_poll", "carrier_publish_refresh_list 0", "ims_voice_flag_sync 1",
                  "ims_registration_check_health was_ready=1", "ims_watchdog_check", "ims_watchdog_check_sms", "data_dns_check", "data_reattach_check", POLL(5000),
                  EXIT4);
}
/* Mobile data off but Wi-Fi up (a reinstall deletes the list): the download goes over Wi-Fi. */
static void t_db_retried_over_wifi_with_data_off(void)
{
    begin();
    w.db_present = 0;
    w.data_on = 0;
    w.wifi_default = 1;
    w.refresh_ret = 1;
    run_monitor();
    EXPECT_EVENTS(OPENS, "ims_routes_add_missing", "app_requests_poll", "carrier_publish_refresh_list 0",
                  "log [BBE] CARRIER_DB_RETRY: downloaded, restarting", "kill self HUP", EXIT4);
}
static void t_db_not_retried_when_state_not_ready(void)
{
    begin();
    w.db_present = 0;
    w.state = (st3){0, 1, 1};
    STEPS(EVT(POLLIN, 0, 0, 0, a_ready_and_rrm_running), STOP);
    run_monitor();
    EXPECT_EVENTS(OPENS, PASS(0), POLL(5000), "read 10", "radio_state_log_transition 011 -> 111",
                  "ims_routes_add_missing", "app_requests_poll", "carrier_publish_refresh_list 0", "ims_voice_flag_sync 1",
                  "ims_registration_check_health was_ready=0", "ims_watchdog_check", "ims_watchdog_check_sms", "data_dns_check", "data_reattach_check", POLL(1000),
                  EXIT4);
}

/* ====================================================================================== */
/* lifecycle_request_restart, daemon_monitor_exit_if_stopped, daemon_monitor_run_until_stopped                              */
/* ====================================================================================== */
static void t_request_daemon_restart(void)
{
    begin();
    lifecycle_request_restart();
    EXPECT_EVENTS("kill self HUP");
    CHECK_INT("g_restart_requested", g_restart_requested, 1);
}
static void t_exit_if_stopped_not_stopped(void)
{
    begin();
    STEPS(STOP);
    run_monitor();
    g_nev = 0;
    daemon_monitor_exit_if_stopped();
    EXPECT_NONE();
}
static void do_exit_if_stopped(void) { daemon_monitor_exit_if_stopped(); }
static void t_exit_if_stopped_stopped(void)
{
    begin();
    STEPS(STOP); /* the thread ended and cleared the flag: no join */
    run_monitor();
    g_nev = 0;
    g_stop_requested = 1;
    CHECK_INT("exit reached", guarded_call(do_exit_if_stopped), 1);
    EXPECT_EVENTS("daemon_log_stop_sender", "daemon_indicator_stop", "exit 0");
}
static void t_exit_if_stopped_joins_running_monitor(void)
{
    begin();
    w.settings_restart = 1; /* the thread ended by itself: flag still 1 */
    run_monitor();
    g_restart_requested = 0;
    g_nev = 0;
    g_stop_requested = 1;
    CHECK_INT("exit reached", guarded_call(do_exit_if_stopped), 1);
    EXPECT_EVENTS("daemon_log_stop_sender", "pthread_join running=0", "daemon_indicator_stop", "exit 0");
    CHECK_INT("flag cleared", g_lte_monitor_running, 0);
}
static void t_exit_if_stopped_without_monitor(void)
{
    begin();
    g_stop_requested = 1;
    CHECK_INT("exit reached", guarded_call(do_exit_if_stopped), 1);
    EXPECT_EVENTS("daemon_log_stop_sender", "daemon_indicator_stop", "exit 0");
}
static void t_exit_if_stopped_restart_alone_does_not_exit(void)
{
    begin();
    g_restart_requested = 1;
    daemon_monitor_exit_if_stopped();
    EXPECT_NONE();
}

static int g_rus_ret = -1;
static void rus1(void) { g_rus_ret = daemon_monitor_run_until_stopped(1); }
static void rus0(void) { g_rus_ret = daemon_monitor_run_until_stopped(0); }
static void h_noop(void) {}
static void h_berry_down(void) { g_daemon_indicator_running = 0; }
static void h_stop(void) { g_stop_requested = 1; }
static void h_restart(void) { g_restart_requested = 1; }
#define RESTART_LINES "log [BBE] RESTARTING: startup path again (new SIM, new carrier list or settings app)", \
                      "execv /init/ims_manager [/init/ims_manager][-a][enable][-r]"

static void t_rus1_berry_not_running_returns_at_once(void)
{
    begin();
    g_daemon_indicator_running = 0;
    guarded_call(rus1);
    EXPECT_EVENTS("daemon_indicator_stop");
    CHECK_INT("return", g_rus_ret, 0);
}
static void t_rus1_ends_when_berry_stops(void)
{
    begin();
    g_daemon_indicator_running = 1;
    g_sleep_hook[0] = h_noop;
    g_sleep_hook[1] = h_berry_down;
    guarded_call(rus1);
    EXPECT_EVENTS("sleep 60", "sleep 60", "daemon_indicator_stop");
    CHECK_INT("return", g_rus_ret, 0);
}
static void t_rus0_ignores_berry(void)
{
    begin();
    g_daemon_indicator_running = 0;
    g_sleep_hook[0] = h_noop;
    g_sleep_hook[1] = h_stop;
    guarded_call(rus0);
    EXPECT_EVENTS("sleep 60", "sleep 60", "daemon_log_stop_sender", "daemon_indicator_stop");
    CHECK_INT("return", g_rus_ret, 0);
}
static void t_rus0_berry_stopping_does_not_end_it(void)
{
    begin();
    g_daemon_indicator_running = 1;
    g_sleep_hook[0] = h_berry_down;
    g_sleep_hook[1] = h_restart;
    g_execv_returns = 1;
    guarded_call(rus0);
    EXPECT_EVENTS("sleep 60", "sleep 60", "daemon_indicator_stop", RESTART_LINES, "log [BBE] RESTART_FAILED: 2");
    CHECK_INT("return", g_rus_ret, 0);
}
static void t_rus1_stop_ends_and_logs_sender(void)
{
    begin();
    g_daemon_indicator_running = 1;
    g_sleep_hook[0] = h_stop;
    guarded_call(rus1);
    EXPECT_EVENTS("sleep 60", "daemon_log_stop_sender", "daemon_indicator_stop");
    CHECK_INT("return", g_rus_ret, 0);
}
static void t_rus1_restart_execs_and_logs_failure(void)
{
    begin();
    g_daemon_indicator_running = 1;
    g_restart_requested = 1;
    guarded_call(rus1);
    EXPECT_EVENTS("daemon_indicator_stop", RESTART_LINES, "log [BBE] RESTART_FAILED: 2");
    CHECK_INT("return", g_rus_ret, 0);
}
static void t_rus1_restart_execv_replaces_process(void)
{
    begin();
    g_daemon_indicator_running = 1;
    g_restart_requested = 1;
    g_execv_returns = 0;
    guarded_call(rus1);
    EXPECT_EVENTS("daemon_indicator_stop", RESTART_LINES, "process replaced");
}
static void t_rus_stop_wins_over_restart(void)
{
    begin();
    g_daemon_indicator_running = 1;
    g_stop_requested = 1;
    g_restart_requested = 1;
    guarded_call(rus1);
    EXPECT_EVENTS("daemon_log_stop_sender", "daemon_indicator_stop");
    CHECK_INT("return", g_rus_ret, 0);
}
static void t_rus0_stop_wins_over_restart(void)
{
    begin();
    g_stop_requested = 1;
    g_restart_requested = 1;
    guarded_call(rus0);
    EXPECT_EVENTS("daemon_log_stop_sender", "daemon_indicator_stop");
}
static void t_rus_joins_monitor_before_stopping_berry(void)
{
    begin();
    g_daemon_indicator_running = 1;
    w.settings_restart = 1; /* the thread ended by itself: flag still 1 */
    run_monitor();
    g_restart_requested = 0;
    g_nev = 0;
    g_restart_requested = 1;
    guarded_call(rus1);
    EXPECT_EVENTS("pthread_join running=0", "daemon_indicator_stop", RESTART_LINES, "log [BBE] RESTART_FAILED: 2");
}
static void t_rus_no_join_when_monitor_already_cleared(void)
{
    begin();
    STEPS(STOP);
    run_monitor();
    g_nev = 0;
    g_stop_requested = 1;
    g_daemon_indicator_running = 1;
    guarded_call(rus1);
    EXPECT_EVENTS("daemon_log_stop_sender", "daemon_indicator_stop");
}
static void t_rus_restart_uses_init_path(void)
{
    begin();
    strcpy(g_init_path, "/x/y");
    g_restart_requested = 1;
    guarded_call(rus0);
    EXPECT_EVENTS("daemon_indicator_stop", "log [BBE] RESTARTING: startup path again (new SIM, new carrier list or settings app)",
                  "execv /x/y/ims_manager [/x/y/ims_manager][-a][enable][-r]", "log [BBE] RESTART_FAILED: 2");
}
static void t_restart_from_monitor_through_run_until_stopped(void)
{
    begin();
    w.settings_restart = 1;
    g_daemon_indicator_running = 1;
    run_monitor();
    g_nev = 0;
    guarded_call(rus1);
    EXPECT_EVENTS("pthread_join running=0", "daemon_indicator_stop", RESTART_LINES, "log [BBE] RESTART_FAILED: 2");
}

static void wifi_lost(void) { w.state.wifi_ok = 0; }
static void t_wifi_pps_loss_on_3g(void)
{
    begin();
    g_wifi_calling = 1;
    w.state = (st3){0, 1, 1, 1};
    STEPS({.ret = 1, .rev = {0, 0, 0, 0, POLLIN}, .apply = wifi_lost}, STOP);
    run_monitor();
    EXPECT_EVENTS(OPENS, "open /pps/services/networking/status_public", PASS(1),
                  "poll timeout=5000 fds=10,11,12,13,14", "read 14",
                  "radio_state_log_transition 011 -> 011", "ims_stats_on_drop",
                  PASS(0), "poll timeout=5000 fds=10,11,12,13,14",
                  EXIT4, "close 14");
    CHECK_INT("wifi state updated", g_radio_state.wifi_ok, 0);
}

int main(void)
{
    RUN(t_wifi_pps_loss_on_3g);
    RUN(t_open_fails_radio_then_reopens);
    RUN(t_open_fails_uicc_then_reopens);
    RUN(t_open_fails_data_stays_closed);
    RUN(t_open_fails_phone_then_reopens);
    RUN(t_phone_closed_events_not_read);
    RUN(t_start_again_after_the_flag_was_cleared);
    RUN(t_start_is_noop_while_flag_set);
    RUN(t_flag_set_after_a_dead_thread_blocks_restart);
    RUN(t_initial_state_and_force_flag);
    RUN(t_force_flag_cleared_when_file_missing);
    RUN(t_initial_was_ready);
    RUN(t_initial_not_connected_times_recovery);
    RUN(t_initial_state_not_ready);
    RUN(t_pass_order);
    RUN(t_stats_reset_arrives_while_polling);
    RUN(t_stop_flag_does_not_end_the_loop);
    RUN(t_poll_timeout_goes_straight_to_next_pass);
    for (g_case = 0; g_case < 7; g_case++)
        RUN(t_poll_timeout_choice);
    RUN(t_idle_after_a_quiet_minute);
    RUN(t_idle_ends_when_registration_changes);
    RUN(t_idle_while_ims_stays_refused);
    for (g_case = 0; g_case < 4; g_case++)
        RUN(t_never_idle);
    RUN(t_never_idle_with_wifi_calling);
    RUN(t_poll_timeout_follows_health_check);
    RUN(t_poll_timeout_back_to_1000_when_health_clears);
    RUN(t_events_read_and_phone_notified);
    RUN(t_hangup_with_data_read_then_closed);
    RUN(t_poll_eintr_continues);
    RUN(t_poll_error_keeps_running);
    RUN(t_exit_closes_open_descriptors_only);
    for (g_case = 0; g_case < 6; g_case++)
        RUN(t_ready_to_lost);
    RUN(t_lost_while_not_was_ready_counts_nothing);
    RUN(t_event_without_change_does_nothing);
    RUN(t_restored_reconnect_succeeds);
    RUN(t_restored_reconnect_fails);
    RUN(t_restored_rrm_running_no_reconnect);
    RUN(t_restored_voice_off_no_reconnect);
    RUN(t_not_ready_stays_not_ready);
    RUN(t_drop_then_restore_full_cycle);
    RUN(t_other_carrier_sim_restarts);
    RUN(t_other_carrier_sim_wins_over_state_change);
    RUN(t_other_carrier_ignored_when_sim_lost);
    RUN(t_restart_in_settings_poll_ends_before_other_checks);
    RUN(t_restart_requested_before_start_ends_after_settings_poll);
    RUN(t_stats_reset_before_restart_check);
    RUN(t_db_retry_timeline);
    RUN(t_db_retry_negative_result_is_not_a_download);
    RUN(t_db_retry_download_on_first_try);
    RUN(t_db_not_retried_when_present);
    RUN(t_db_not_retried_when_data_off);
    RUN(t_db_retried_over_wifi_with_data_off);
    RUN(t_db_not_retried_when_state_not_ready);
    RUN(t_request_daemon_restart);
    RUN(t_exit_if_stopped_not_stopped);
    RUN(t_exit_if_stopped_stopped);
    RUN(t_exit_if_stopped_joins_running_monitor);
    RUN(t_exit_if_stopped_without_monitor);
    RUN(t_exit_if_stopped_restart_alone_does_not_exit);
    RUN(t_rus1_berry_not_running_returns_at_once);
    RUN(t_rus1_ends_when_berry_stops);
    RUN(t_rus0_ignores_berry);
    RUN(t_rus0_berry_stopping_does_not_end_it);
    RUN(t_rus1_stop_ends_and_logs_sender);
    RUN(t_rus1_restart_execs_and_logs_failure);
    RUN(t_rus1_restart_execv_replaces_process);
    RUN(t_rus_stop_wins_over_restart);
    RUN(t_rus0_stop_wins_over_restart);
    RUN(t_rus_joins_monitor_before_stopping_berry);
    RUN(t_rus_no_join_when_monitor_already_cleared);
    RUN(t_rus_restart_uses_init_path);
    RUN(t_restart_from_monitor_through_run_until_stopped);

    printf("%d of %d scenarios failed\n", g_failed, g_run);
    return g_failed ? 1 : 0;
}
