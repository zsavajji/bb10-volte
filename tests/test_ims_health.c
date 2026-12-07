/* Characterization test for src/ims_registration.c: wait_connected(), reconnect_ims_with_backoff(),
 * check_ims_health(), run_berry_check(), set_radio_power() and check_ims_rrm_stuck().
 * (The radio reset itself is pinned by test_radio_reset.c; here only its place in the reconnect
 * sequence.)
 *
 * It pins today's behaviour so the file can be restructured without changing it. The daemon's libc
 * calls (sleep, clock_gettime, kill, printf) and neighbour modules are replaced by fakes that record
 * one event line each; a scenario's event list is compared whole. Only EFFECTS are recorded: commands
 * to other modules, sleeps, signals, stdout, appended bytes and log lines. Queries (ims_connected_pps,
 * find_pid_by_name, PPS reads, voice_off, ...) are not recorded: their answers are scripted by state or
 * by the fake clock. Each scenario runs in a forked child, since ims_registration.c keeps state in statics
 * the test never touches.
 *
 * check_ims_rrm_stuck() needs main_thread_joining(), which is QNX-only. By default the test fakes the
 * QNX headers (tests/qnx/devctl.h, sys/procfs.h, sys/neutrino.h) and defines __QNXNTO__ for the file
 * under test, so that the real devctl branch runs against a scripted devctl(). Compile with
 * -DFAKE_QNX=0 to get the host build, where main_thread_joining() is a stub returning 0.
 *
 * Build and run (from the repo root):
 *   cc -std=gnu99 -Wall -Wno-unused-function -Isrc -Itests/qnx tests/test_ims_health.c -o build/test_ims_health && ./build/test_ims_health
 *   cc -std=gnu99 -Wall -Wno-unused-function -Isrc -Itests/qnx -DFAKE_QNX=0 tests/test_ims_health.c -o build/test_ims_health_host && ./build/test_ims_health_host
 */
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef FAKE_QNX
#define FAKE_QNX 1
#endif

/* The real header needs QNX's slog2. */
#define PLATFORM_LOG_H
void log_msg(const char *fmt, ...);
static void ev_verbose(const char *fmt, ...);
#define LOG_VERBOSE(...) ev_verbose(__VA_ARGS__)

/* ---- Event log: every effect on the outside world, in order ---- */
#define MAX_EV 5000
static char g_ev[MAX_EV][256];
static int g_nev;

static void ev(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    if (g_nev < MAX_EV)
        vsnprintf(g_ev[g_nev++], sizeof(g_ev[0]), fmt, ap);
    va_end(ap);
}

static void ev_verbose(const char *fmt, ...)
{
    char text[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    ev("verbose %s", text);
}

void log_msg(const char *fmt, ...)
{
    char text[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    ev("log %s", text);
}

static void dump_events(const char *title, const char *const *list, int n)
{
    fprintf(stderr, "  %s:\n", title);
    for (int i = 0; i < n; i++)
        fprintf(stderr, "    %3d: [%s]\n", i, list[i]);
}

static void expect_events_at(const char *file, int line, const char *const *want)
{
    int n = 0;
    while (want[n])
        n++;
    int bad = n != g_nev;
    for (int i = 0; !bad && i < n; i++)
        bad = strcmp(g_ev[i], want[i]) != 0;
    if (!bad)
    {
        g_nev = 0; /* a scenario may check several stages */
        return;
    }
    fprintf(stderr, "FAIL %s:%d: events differ\n", file, line);
    const char *got[MAX_EV];
    for (int i = 0; i < g_nev; i++)
        got[i] = g_ev[i];
    dump_events("expected", want, n);
    dump_events("got", got, g_nev);
    _exit(1);
}
#define EXPECT_EVENTS(...) \
    do { const char *const want_[] = {__VA_ARGS__, NULL}; expect_events_at(__FILE__, __LINE__, want_); } while (0)
/* No event at all. */
#define EXPECT_NONE() \
    do { const char *const want_[] = {NULL}; expect_events_at(__FILE__, __LINE__, want_); } while (0)

static void check_int_at(const char *file, int line, const char *what, long got, long want)
{
    if (got == want)
        return;
    fprintf(stderr, "FAIL %s:%d: %s: expected %ld, got %ld\n", file, line, what, want, got);
    _exit(1);
}
#define CHECK_INT(what, got, want) check_int_at(__FILE__, __LINE__, what, (long)(got), (long)(want))

/* ---- Fake libc: a clock the test controls, sleep that advances it ---- */
static time_t g_now;
static int fake_clock(struct timespec *ts)
{
    ts->tv_sec = g_now;
    ts->tv_nsec = 0;
    return 0;
}

static unsigned int fake_sleep(unsigned int seconds)
{
    ev("sleep %u", seconds);
    g_now += seconds;
    return 0;
}

static int fake_kill(pid_t pid, int sig)
{
    ev("kill %d %d", (int)pid, sig);
    return 0;
}

static int fake_printf(const char *fmt, ...)
{
    char text[200];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    ev("stdout %s", text);
    return n;
}

#if FAKE_QNX
#include <setjmp.h>
static int g_open_fails;       /* /proc/<pid>/as can't be opened */
static int g_devctl_fails;     /* devctl() answers an error */
static int g_thread_tid = 1;   /* what DCMD_PROC_TIDSTATUS reports */
static int g_thread_state;
static int g_rrm_pid;

static int fake_open(const char *path, int flags)
{
    char want[40];
    snprintf(want, sizeof(want), "/proc/%d/as", g_rrm_pid);
    if (strcmp(path, want) != 0 || flags != O_RDONLY)
    {
        fprintf(stderr, "FAIL: open(%s, %d)\n", path, flags);
        _exit(1);
    }
    return g_open_fails ? -1 : 77;
}
static int fake_close(int fd)
{
    (void)fd;
    return 0;
}
#define open(path, flags) fake_open(path, flags)
#define close(fd) fake_close(fd)
#define __QNXNTO__ 1
#endif

#define clock_gettime(id, ts) fake_clock(ts)
#define sleep(seconds) fake_sleep(seconds)
#define kill(pid, sig) fake_kill(pid, sig)
#define printf fake_printf

#include "../src/ims_registration.c"

#undef printf
#undef kill
#undef sleep
#undef clock_gettime
#if FAKE_QNX
#undef __QNXNTO__
#undef open
#undef close
#endif

#if FAKE_QNX
int devctl(int fd, int dcmd, void *data, size_t nbytes, int *info)
{
    (void)info;
    procfs_status *st = data;
    if (fd != 77 || dcmd != DCMD_PROC_TIDSTATUS || nbytes != sizeof(procfs_status) || st->tid != 1)
    {
        fprintf(stderr, "FAIL: devctl(%d, %#x, %zu, tid %d)\n", fd, dcmd, nbytes, st->tid);
        _exit(1);
    }
    if (g_devctl_fails)
        return 5;
    st->tid = g_thread_tid;
    st->state = g_thread_state;
    return EOK;
}
#else
static int g_rrm_pid;
#endif

/* ---- Fake neighbours ---- */
volatile int g_lte_monitor_running;
volatile sig_atomic_t g_stop_requested;
volatile sig_atomic_t g_restart_requested;
system_state_t g_current_state;
int g_drop_pending;
int g_wifi_calling;

/* Scenario knobs. */
static int g_connected;          /* PPS says IMS is registered */
static time_t g_connect_at;      /* ... from this time on (0: never) */
static int g_connect_on_start;   /* start_ims() makes IMS register */
static time_t g_state_lost_at;   /* get_current_system_state() says data is off from this time on */
static int g_voice_off;
static int g_polls;              /* volte_settings_poll_busy() calls so far, and what the Nth one does */
static int g_stop_at_poll, g_off_at_poll, g_restart_at_poll, g_lte_off_at_poll;
static int g_stop_in_stop_ims;
static int g_pps_lte, g_pps_ims_idle, g_pps_phone_idle, g_radio_off;
static int g_alias_result;
static const char *g_icon_text;  /* content of the navigator icon object, NULL: unreadable */

/* Queries. */
int ims_connected_pps(void) { return g_connected || (g_connect_at && g_now >= g_connect_at); }
int icon_state(char *buf) { return atoi(buf); }
int find_pid_by_name(const char *name, int strict)
{
    if (strcmp(name, "ims_rrm") != 0 || strict != 0)
    {
        fprintf(stderr, "FAIL: find_pid_by_name(%s, %d)\n", name, strict);
        _exit(1);
    }
    return g_rrm_pid;
}
int volte_settings_voice_off(void) { return g_voice_off; }

system_state_t get_current_system_state(void)
{
    system_state_t s = {1, 1, 1};
    if (g_state_lost_at && g_now >= g_state_lost_at)
        s.data_ok = 0;
    return s;
}
int is_state_ready(const system_state_t *st) { return st->lte_ok && st->sim_ok && st->data_ok; }

int pps_check_attribute_contains(const char *pps_path, const char *attr_name, const char *expected_val)
{
    if (strcmp(attr_name, "power_status") == 0 && strcmp(expected_val, "OFF") == 0)
        return g_radio_off;
    if (strcmp(attr_name, "network_technology") == 0 && strcmp(expected_val, "lte") == 0)
        return g_pps_lte;
    if (strcmp(attr_name, "status") == 0 && strcmp(expected_val, "idle") == 0 && strcmp(pps_path, PPS_IMS) == 0)
        return g_pps_ims_idle;
    if (strcmp(attr_name, "phone_state") == 0 && strcmp(expected_val, "idle") == 0)
        return g_pps_phone_idle;
    fprintf(stderr, "FAIL: unexpected PPS query %s %s %s\n", pps_path, attr_name, expected_val);
    _exit(1);
}

int read_file(const char *path, char *buf, size_t max_len)
{
    if (strcmp(path, PPS_ICON) != 0 || !g_icon_text)
        return -1;
    snprintf(buf, max_len, "%s", g_icon_text);
    return (int)strlen(buf);
}

/* Effects. */
int append_file(const char *path, const char *content)
{
    ev("append %s %s", path, content);
    g_radio_off = strstr(content, "OFF") != NULL; /* the radio follows what it is told */
    return 0;
}

void volte_settings_poll_busy(void)
{
    ev("volte_settings_poll_busy");
    g_polls++;
    if (g_polls == g_stop_at_poll)
        g_stop_requested = 1;
    if (g_polls == g_off_at_poll)
        g_voice_off = 1;
    if (g_polls == g_restart_at_poll)
        g_restart_requested = 1;
    if (g_polls == g_lte_off_at_poll)
        g_lte_monitor_running = 0;
}

void stop_ims(void)
{
    ev("stop_ims");
    if (g_stop_in_stop_ims)
        g_stop_requested = 1;
}
void start_ims(void)
{
    ev("start_ims");
    if (g_connect_on_start)
        g_connected = 1;
}
void apply_volte_provisioning(void) { ev("apply_volte_provisioning"); }
void delete_stale_ims_routes(void) { ev("delete_stale_ims_routes"); }
void add_missing_ims_routes(void) { ev("add_missing_ims_routes"); }
void log_pdn_prefixes(void) { ev("log_pdn_prefixes"); }
void mobile_dns_check(void) { ev("mobile_dns_check"); }
void data_reattach_check(void) { ev("data_reattach_check"); }
void stats_on_drop(void) { ev("stats_on_drop"); }
void stats_on_success(void) { ev("stats_on_success"); }
void stats_on_failure(void) { ev("stats_on_failure"); }
int alias_repair(void)
{
    ev("alias_repair");
    return g_alias_result;
}
int reload_carrier_xml(void)
{
    ev("reload_carrier_xml");
    return 1;
}

/* ====================================================================================== */
/* Goldens. Written out here, not built with the daemon's format strings.                  */
/* ====================================================================================== */
/* One wait_connected() pass up to the connected check. */
#define RT "add_missing_ims_routes", "mobile_dns_check", "data_reattach_check"
#define PASS_N RT, "volte_settings_poll_busy", "sleep 2"
#define PASS_L(n) RT, "volte_settings_poll_busy", "log [BBE] WAITING:" #n, "sleep 2"
#define PASS5(n) PASS_L(n), PASS_N, PASS_N, PASS_N, PASS_N
/* 30 passes, WAITING at passes 0, 5, ..., 25. */
#define WAIT_FAIL PASS5(0), PASS5(10), PASS5(20), PASS5(30), PASS5(40), PASS5(50)

#define ATT(n)                                                                                                      \
    "verbose Attempting IMS reconnect (Attempt " #n "/6)...", "log [BBE] RECONNECT_ATTEMPT:" #n, "stop_ims",       \
        "apply_volte_provisioning", "delete_stale_ims_routes", "start_ims"
#define FAILW(n, b)                                                                                                 \
    "log [BBE] RECONNECT_FAILED_WAITING:" #b "s", "verbose Reconnect attempt " #n " failed. Retrying in " #b " seconds..."
#define S1 "volte_settings_poll_busy", "sleep 1"
#define B2 S1, S1
#define B4 B2, B2
#define B8 B4, B4
#define B16 B8, B8
#define B32 B16, B16
#define B64 B32, B32
#define TRY(n, b, bk) ATT(n), WAIT_FAIL, FAILW(n, b), bk
#define GAVE_UP                                                                                                     \
    "log [BBE] RECONNECT_GAVE_UP", "verbose Exceeded maximum reconnect attempts. Retrying in 300 seconds."
#define CONNECTED_1 "log [BBE] CONNECTED", "verbose IMS successfully connected on attempt 1"

#define RADIO_CTL "/pps/services/cellular/radioctrl/control"
#define PWR(s) "append " RADIO_CTL " msg::power\nid::1\ndat:json:{\"state\":\"" s "\"}\n"

#define T0 1000

/* ====================================================================================== */
/* 1. wait_connected()                                                                     */
/* ====================================================================================== */
static void t_wait_connected_at_once(void)
{
    g_connected = 1;
    CHECK_INT("ret", wait_connected(), 1);
    EXPECT_EVENTS(RT);
}

static void t_wait_connected_later(void)
{
    /* The pass at t+12 is the 7th (i = 6); WAITING is logged on passes 0 and 5 only. */
    g_connect_at = T0 + 12;
    CHECK_INT("ret", wait_connected(), 1);
    EXPECT_EVENTS(PASS_L(0), PASS_N, PASS_N, PASS_N, PASS_N, PASS_L(10), RT);
}

static void t_wait_timeout(void)
{
    CHECK_INT("ret", wait_connected(), 0);
    EXPECT_EVENTS(WAIT_FAIL);
    CHECK_INT("clock", g_now, T0 + 60);
}

static void t_wait_connected_beats_stop(void)
{
    g_connected = 1;
    g_stop_requested = 1;
    g_restart_requested = 1;
    g_voice_off = 1;
    CHECK_INT("ret", wait_connected(), 1);
    EXPECT_EVENTS(RT);
}

static void t_wait_stop_pending(void)
{
    g_stop_requested = 1;
    CHECK_INT("ret", wait_connected(), 0);
    EXPECT_EVENTS(RT); /* no poll_busy, no sleep */
}

static void t_wait_stop_during_poll(void)
{
    /* The poll that sets it does not end the pass: WAITING and the sleep still happen. */
    g_stop_at_poll = 1;
    CHECK_INT("ret", wait_connected(), 0);
    EXPECT_EVENTS(PASS_L(0), RT);
}

static void t_wait_voice_off_pending(void)
{
    g_voice_off = 1;
    CHECK_INT("ret", wait_connected(), 0);
    EXPECT_EVENTS(RT, "volte_settings_poll_busy"); /* no WAITING:0, no sleep */
}

static void t_wait_voice_off_during_poll(void)
{
    g_off_at_poll = 2;
    CHECK_INT("ret", wait_connected(), 0);
    EXPECT_EVENTS(PASS_L(0), RT, "volte_settings_poll_busy");
}

static void t_wait_restart_pending(void)
{
    g_restart_requested = 1;
    CHECK_INT("ret", wait_connected(), 0);
    EXPECT_EVENTS(RT, "volte_settings_poll_busy");
}

static void t_wait_restart_during_poll(void)
{
    g_restart_at_poll = 3;
    CHECK_INT("ret", wait_connected(), 0);
    EXPECT_EVENTS(PASS_L(0), PASS_N, RT, "volte_settings_poll_busy");
}

/* ====================================================================================== */
/* 2. reconnect_ims_with_backoff()                                                         */
/* ====================================================================================== */
static void t_rec_voice_off(void)
{
    g_voice_off = 1;
    CHECK_INT("ret", reconnect_ims_with_backoff(), 0);
    EXPECT_EVENTS("verbose IMS reconnect skipped: VoLTE is off");
}

static void t_rec_state_not_ready(void)
{
    g_state_lost_at = 1;
    CHECK_INT("ret", reconnect_ims_with_backoff(), 0);
    EXPECT_EVENTS("verbose Aborting IMS reconnect sequence: system state lost during retry");
}

static void t_rec_stop_pending(void)
{
    g_stop_requested = 1;
    CHECK_INT("ret", reconnect_ims_with_backoff(), 0);
    EXPECT_NONE();
}

static void t_rec_restart_pending(void)
{
    g_restart_requested = 1;
    CHECK_INT("ret", reconnect_ims_with_backoff(), 0);
    EXPECT_NONE();
}

static void t_rec_monitor_not_running(void)
{
    g_lte_monitor_running = 0;
    CHECK_INT("ret", reconnect_ims_with_backoff(), 0);
    EXPECT_EVENTS(GAVE_UP);
}

static void t_rec_first_attempt_ok(void)
{
    g_connected = 1;
    CHECK_INT("ret", reconnect_ims_with_backoff(), 1);
    EXPECT_EVENTS(ATT(1), RT, CONNECTED_1);
}

static void t_rec_stop_in_stop_ims(void)
{
    g_stop_in_stop_ims = 1;
    g_pps_ims_idle = 1;
    CHECK_INT("ret", reconnect_ims_with_backoff(), 0);
    EXPECT_EVENTS("verbose Attempting IMS reconnect (Attempt 1/6)...", "log [BBE] RECONNECT_ATTEMPT:1", "stop_ims");
}

static void t_rec_second_attempt_already_connected(void)
{
    /* IMS registers after the first wait ended (t+60) and before the second attempt (t+62). */
    g_connect_at = T0 + 61;
    CHECK_INT("ret", reconnect_ims_with_backoff(), 1);
    EXPECT_EVENTS(ATT(1), WAIT_FAIL, FAILW(1, 2), B2, "log [BBE] CONNECTED");
}

static void t_rec_second_attempt_connected_rrm_gone(void)
{
    /* PPS says connected but ims_rrm is not running: the attempt goes ahead. */
    g_rrm_pid = 0;
    g_connect_at = T0 + 61;
    CHECK_INT("ret", reconnect_ims_with_backoff(), 1);
    EXPECT_EVENTS(ATT(1), WAIT_FAIL, FAILW(1, 2), B2, ATT(2), RT, "log [BBE] CONNECTED",
                  "verbose IMS successfully connected on attempt 2");
}

static void t_rec_state_lost_on_second_attempt(void)
{
    /* The state check comes before the "already connected" shortcut. */
    g_state_lost_at = T0 + 61;
    g_connect_at = T0 + 61;
    CHECK_INT("ret", reconnect_ims_with_backoff(), 0);
    EXPECT_EVENTS(ATT(1), WAIT_FAIL, FAILW(1, 2), B2,
                  "verbose Aborting IMS reconnect sequence: system state lost during retry");
}

static void t_rec_six_attempts(void)
{
    CHECK_INT("ret", reconnect_ims_with_backoff(), 0);
    EXPECT_EVENTS(TRY(1, 2, B2), TRY(2, 4, B4), TRY(3, 8, B8), TRY(4, 16, B16), TRY(5, 32, B32),
                  TRY(6, 64, B64), GAVE_UP);
    CHECK_INT("clock", g_now, T0 + 6 * 60 + 2 + 4 + 8 + 16 + 32 + 64);
}

static void t_rec_restart_cuts_backoff(void)
{
    /* Polls: 30 + 2 (attempt 1), 30 + 4 (attempt 2), 30 (attempt 3's wait), then the 3rd one of its
       8 s backoff sets it. The loop ends after that second, and the next attempt returns. */
    g_restart_at_poll = 30 + 2 + 30 + 4 + 30 + 3;
    CHECK_INT("ret", reconnect_ims_with_backoff(), 0);
    EXPECT_EVENTS(TRY(1, 2, B2), TRY(2, 4, B4), ATT(3), WAIT_FAIL, FAILW(3, 8), S1, S1, S1);
}

static void t_rec_stop_does_not_cut_backoff(void)
{
    /* The backoff loop only looks at the restart flag and the monitor flag. */
    g_stop_at_poll = 31;
    CHECK_INT("ret", reconnect_ims_with_backoff(), 0);
    EXPECT_EVENTS(ATT(1), WAIT_FAIL, FAILW(1, 2), B2);
}

static void t_rec_voice_off_does_not_cut_backoff(void)
{
    g_off_at_poll = 31;
    CHECK_INT("ret", reconnect_ims_with_backoff(), 0);
    EXPECT_EVENTS(ATT(1), WAIT_FAIL, FAILW(1, 2), B2);
}

static void t_rec_monitor_stops_in_backoff(void)
{
    g_lte_off_at_poll = 31;
    CHECK_INT("ret", reconnect_ims_with_backoff(), 0);
    EXPECT_EVENTS(ATT(1), WAIT_FAIL, FAILW(1, 2), S1, GAVE_UP);
}

/* A stalled IMS (LTE up, ims idle, no call): a radio reset would be due after a failed wait. The
   returns below must happen before it. */
static void stalled_ims(void)
{
    g_pps_ims_idle = 1;
}

static void t_rec_stop_in_wait_no_reset(void)
{
    stalled_ims();
    g_stop_at_poll = 3;
    CHECK_INT("ret", reconnect_ims_with_backoff(), 0);
    EXPECT_EVENTS(ATT(1), PASS_L(0), PASS_N, PASS_N, RT);
}

static void t_rec_restart_in_wait_no_reset(void)
{
    stalled_ims();
    g_restart_at_poll = 3;
    CHECK_INT("ret", reconnect_ims_with_backoff(), 0);
    EXPECT_EVENTS(ATT(1), PASS_L(0), PASS_N, RT, "volte_settings_poll_busy");
}

static void t_rec_voice_off_in_wait_no_reset(void)
{
    stalled_ims();
    g_off_at_poll = 3;
    CHECK_INT("ret", reconnect_ims_with_backoff(), 0);
    EXPECT_EVENTS(ATT(1), PASS_L(0), PASS_N, RT, "volte_settings_poll_busy");
}

static void t_rec_stop_on_last_poll_no_reset(void)
{
    /* The wait runs to its end, so reconnect_ims_with_backoff() itself must notice. */
    stalled_ims();
    g_stop_at_poll = 30;
    CHECK_INT("ret", reconnect_ims_with_backoff(), 0);
    EXPECT_EVENTS(ATT(1), WAIT_FAIL);
}

static void t_rec_restart_on_last_poll_no_reset(void)
{
    stalled_ims();
    g_restart_at_poll = 30;
    CHECK_INT("ret", reconnect_ims_with_backoff(), 0);
    EXPECT_EVENTS(ATT(1), PASS5(0), PASS5(10), PASS5(20), PASS5(30), PASS5(40), PASS_L(50), PASS_N, PASS_N,
                  PASS_N, RT, "volte_settings_poll_busy");
}

static void t_rec_radio_reset_between_wait_and_backoff(void)
{
    /* The reset's own rules are in test_radio_reset.c. Here: where it sits in the sequence. IMS
       registers 6 s into the reset's wait, and the next attempt finds it connected. */
    stalled_ims();
    g_connect_at = T0 + 66;
    CHECK_INT("ret", reconnect_ims_with_backoff(), 1);
    EXPECT_EVENTS(ATT(1), WAIT_FAIL, "log [BBE] RADIO_RESET: IMS connection stalled", PWR("OFF"), PWR("ON"),
                  "sleep 2", "sleep 2", "sleep 2", FAILW(1, 2), B2, "log [BBE] CONNECTED");
}

/* ====================================================================================== */
/* 3. check_ims_health()                                                                   */
/* ====================================================================================== */
#define PDN "log_pdn_prefixes"

static void t_health_voice_off(void)
{
    int was_ready = 0;
    g_current_state = (system_state_t){0, 0, 0};
    g_voice_off = 1;
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN);
    CHECK_INT("was_ready", was_ready, 0);
    was_ready = 1;
    g_current_state = (system_state_t){1, 1, 1};
    g_now += 100;
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN);
    CHECK_INT("was_ready", was_ready, 1);
}

static void t_health_not_ready_resets_timers(void)
{
    int was_ready = 1;
    g_current_state = (system_state_t){1, 1, 1};
    check_ims_health(&was_ready); /* unhealthy: the 60 s start */
    EXPECT_EVENTS(PDN);

    g_now = T0 + 50;
    g_current_state = (system_state_t){1, 1, 0};
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN);
    CHECK_INT("was_ready", was_ready, 1);

    /* The 60 s count starts again here, so nothing at 61 s from the first sighting. */
    g_now = T0 + 61;
    g_current_state = (system_state_t){1, 1, 1};
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_now = T0 + 111; /* 50 s */
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN);

    g_lte_monitor_running = 0;
    g_now = T0 + 121; /* 60 s: drop, reconnect fails at once */
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN, "log [BBE] DROPPED: IMS_LOST", "stats_on_drop", GAVE_UP, "stats_on_failure");
    CHECK_INT("was_ready", was_ready, 0);

    /* After that failure the wait is 300 s, but losing the state restores 60 s. */
    g_now = T0 + 122;
    g_current_state = (system_state_t){0, 1, 1};
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_now = T0 + 123;
    g_current_state = (system_state_t){1, 1, 1};
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_now = T0 + 183;
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN, GAVE_UP, "stats_on_failure"); /* was_ready was 0: no DROPPED line */
}

static void t_health_interval_and_retry_waits(void)
{
    int was_ready = 1;
    g_current_state = (system_state_t){1, 1, 1};

    g_connected = 1;
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN);
    CHECK_INT("was_ready", was_ready, 1);

    /* While ready the check runs every 10 s: this unhealthy sighting at +5 is skipped... */
    g_connected = 0;
    g_now = T0 + 5;
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN);
    /* ...so the 60 s count starts at +15, and +65 (50 s) is still inside it. */
    g_now = T0 + 15;
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_now = T0 + 65;
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN);

    g_lte_monitor_running = 0;
    g_now = T0 + 75;
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN, "log [BBE] DROPPED: IMS_LOST", "stats_on_drop", GAVE_UP, "stats_on_failure");
    CHECK_INT("was_ready", was_ready, 0);

    /* Recovering: every pass checks, and the wait is 300 s from the end of the failed reconnect. */
    g_now = T0 + 76;
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_now = T0 + 374;
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_now = T0 + 375;
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN, GAVE_UP, "stats_on_failure");
    CHECK_INT("was_ready", was_ready, 0);

    /* Next try 300 s later succeeds: stats_on_success, was_ready set, and the wait is 60 s again. */
    g_lte_monitor_running = 1;
    g_connect_on_start = 1;
    g_now = T0 + 674;
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_now = T0 + 675;
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN, ATT(1), RT, CONNECTED_1, "stats_on_success");
    CHECK_INT("was_ready", was_ready, 1);

    g_connected = 0;
    g_connect_on_start = 0;
    g_lte_monitor_running = 0;
    g_now = T0 + 690;
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_now = T0 + 740;
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_now = T0 + 750;
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN, "log [BBE] DROPPED: IMS_LOST", "stats_on_drop", GAVE_UP, "stats_on_failure");
    CHECK_INT("was_ready", was_ready, 0);
}

static void t_health_healthy(void)
{
    int was_ready = 0;
    g_current_state = (system_state_t){1, 1, 1};
    g_connected = 1;

    /* Back after a drop: CONNECTED and a success. */
    g_drop_pending = 1;
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN, "log [BBE] CONNECTED", "stats_on_success");
    CHECK_INT("was_ready", was_ready, 1);

    /* Already ready: nothing, even with a drop pending. */
    g_now += 10;
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN);

    /* Not ready and no drop pending (the drop was never counted): ready again, silently. */
    was_ready = 0;
    g_drop_pending = 0;
    g_now += 1;
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN);
    CHECK_INT("was_ready", was_ready, 1);
}

static void t_health_rrm_crashed(void)
{
    /* The PPS still says connected, but ims_rrm is gone: unhealthy. */
    int was_ready = 1;
    g_current_state = (system_state_t){1, 1, 1};
    g_connected = 1;
    g_rrm_pid = 0;
    g_lte_monitor_running = 0;
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_now = T0 + 50;
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_now = T0 + 60;
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN, "log [BBE] DROPPED: IMS_LOST", "stats_on_drop", GAVE_UP, "stats_on_failure");
    CHECK_INT("was_ready", was_ready, 0);
}

static void t_health_reconnect_success(void)
{
    int was_ready = 1;
    g_current_state = (system_state_t){1, 1, 1};
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_connect_on_start = 1;
    g_now = T0 + 60;
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN, "log [BBE] DROPPED: IMS_LOST", "stats_on_drop", ATT(1), RT, CONNECTED_1, "stats_on_success");
    CHECK_INT("was_ready", was_ready, 1);

    /* The timers restarted: the next outage again needs 60 s. */
    g_connected = 0;
    g_connect_on_start = 0;
    g_lte_monitor_running = 0;
    g_now = T0 + 70;
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_now = T0 + 120;
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_now = T0 + 130;
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN, "log [BBE] DROPPED: IMS_LOST", "stats_on_drop", GAVE_UP, "stats_on_failure");
}

/* ---- Wi-Fi calling ---- */
#define WIFI_RESTART                                                                                                \
    "log [BBE] WIFI_CALLING_RESTART: interworking alias repaired", "stop_ims", "start_ims", "sleep 3",             \
        "reload_carrier_xml"

static void t_health_wifi_alias(void)
{
    int was_ready = 0;
    g_current_state = (system_state_t){1, 1, 1};
    g_wifi_calling = 1;

    /* First pass: the alias is checked at once, then at most once per 60 s. Result 0: nothing else. */
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN, "alias_repair");
    g_now = T0 + 59;
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_now = T0 + 60;
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN, "alias_repair");

    /* Negative: nothing else either (only > 0 counts). */
    g_alias_result = -1;
    g_now = T0 + 120;
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN, "alias_repair");

    /* Repaired: the daemon redoes the startup order. */
    g_alias_result = 2;
    g_now = T0 + 180;
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN, "alias_repair", WIFI_RESTART);
    CHECK_INT("clock", g_now, T0 + 183);
    CHECK_INT("was_ready", was_ready, 0);

    /* The 60 s is counted from the check, not from the end of the restart. */
    g_now = T0 + 239;
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_now = T0 + 240;
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN, "alias_repair", WIFI_RESTART);

    /* Never a reconnect, however long it lasts. */
    g_alias_result = 0;
    for (int i = 0; i < 20; i++)
    {
        g_now += 30;
        check_ims_health(&was_ready);
    }
    CHECK_INT("was_ready", was_ready, 0);
    int reconnects = 0, stops = 0;
    for (int i = 0; i < g_nev; i++)
    {
        reconnects += strstr(g_ev[i], "RECONNECT") != NULL || strstr(g_ev[i], "DROPPED") != NULL;
        stops += strcmp(g_ev[i], "stop_ims") == 0;
    }
    CHECK_INT("reconnect lines", reconnects, 0);
    CHECK_INT("stop_ims", stops, 0);
}

static void t_health_wifi_healthy_skips_alias(void)
{
    int was_ready = 0;
    g_current_state = (system_state_t){1, 1, 1};
    g_wifi_calling = 1;
    g_connected = 1;
    g_alias_result = 5;
    g_drop_pending = 1;
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN, "log [BBE] CONNECTED", "stats_on_success");
    CHECK_INT("was_ready", was_ready, 1);
}

static void t_health_wifi_rrm_not_running(void)
{
    /* No ims_rrm: the normal path, no alias check, and it reconnects after 60 s. */
    int was_ready = 0;
    g_current_state = (system_state_t){1, 1, 1};
    g_wifi_calling = 1;
    g_rrm_pid = 0;
    g_lte_monitor_running = 0;
    g_alias_result = 5;
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_now = T0 + 60;
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN, GAVE_UP, "stats_on_failure");
}

static void t_health_wifi_clears_down_timer(void)
{
    int was_ready = 0;
    g_current_state = (system_state_t){1, 1, 1};
    g_lte_monitor_running = 0;
    check_ims_health(&was_ready); /* without Wi-Fi: the 60 s count starts at T0 */
    EXPECT_EVENTS(PDN);

    g_wifi_calling = 1;
    g_now = T0 + 20;
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN, "alias_repair");

    /* Wi-Fi off again after 70 s: the count starts over instead of firing. */
    g_wifi_calling = 0;
    g_now = T0 + 70;
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_now = T0 + 129;
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_now = T0 + 130;
    check_ims_health(&was_ready);
    EXPECT_EVENTS(PDN, GAVE_UP, "stats_on_failure");
}

/* ====================================================================================== */
/* 4. run_berry_check(), set_radio_power()                                                 */
/* ====================================================================================== */
static void berry(int desired, const char *icon, int want_ret, const char *want_line)
{
    g_connected = desired;
    g_icon_text = icon;
    g_nev = 0;
    int r = run_berry_check();
    check_int_at(__FILE__, __LINE__, "ret", r, want_ret);
    const char *const want[] = {want_line, NULL};
    expect_events_at(__FILE__, __LINE__, want);
}

static void t_berry(void)
{
    berry(1, "1", 0, "stdout [BBE] VoLTE_connected=1 berry_state=1\n");
    berry(0, "0", 0, "stdout [BBE] VoLTE_connected=0 berry_state=0\n");
    berry(1, "0", 1, "stdout [BBE] VoLTE_connected=1 berry_state=0\n");
    berry(0, "1", 1, "stdout [BBE] VoLTE_connected=0 berry_state=1\n");
    berry(1, "2", 1, "stdout [BBE] VoLTE_connected=1 berry_state=2\n");
    /* No icon object, or one read as empty: berry_state -1, which never matches. */
    berry(0, NULL, 1, "stdout [BBE] VoLTE_connected=0 berry_state=-1\n");
    berry(1, NULL, 1, "stdout [BBE] VoLTE_connected=1 berry_state=-1\n");
    berry(1, "", 1, "stdout [BBE] VoLTE_connected=1 berry_state=-1\n");
}

static void t_radio_power(void)
{
    set_radio_power("OFF");
    EXPECT_EVENTS(PWR("OFF"));
    set_radio_power("ON");
    EXPECT_EVENTS(PWR("ON"));
}

/* ====================================================================================== */
/* 5. check_ims_rrm_stuck()                                                                */
/* ====================================================================================== */
#define STUCK_LOG(s, pid) "log [BBE] IMS_RRM_STUCK: main thread joining for " #s "s, killing pid " #pid
#define KILL(pid) "kill " #pid " 9"

#if FAKE_QNX
static void joining(int yes)
{
    g_thread_tid = 1;
    g_thread_state = yes ? STATE_JOIN : STATE_RUNNING;
}

static void t_stuck_kills_after_5s(void)
{
    g_rrm_pid = 4242;
    joining(1);
    check_ims_rrm_stuck(); /* first sighting: remembered */
    EXPECT_NONE();
    g_now = T0 + 4;
    check_ims_rrm_stuck();
    EXPECT_NONE();
    g_now = T0 + 5;
    check_ims_rrm_stuck();
    EXPECT_EVENTS(STUCK_LOG(5, 4242), KILL(4242));

    /* Forgotten after the kill: the same pid is seen as new again, and killed 5 s later. */
    g_now = T0 + 6;
    check_ims_rrm_stuck();
    EXPECT_NONE();
    g_now = T0 + 10;
    check_ims_rrm_stuck();
    EXPECT_NONE();
    g_now = T0 + 11;
    check_ims_rrm_stuck();
    EXPECT_EVENTS(STUCK_LOG(5, 4242), KILL(4242));
}

static void t_stuck_reports_real_duration(void)
{
    g_rrm_pid = 4242;
    joining(1);
    check_ims_rrm_stuck();
    g_now = T0 + 20;
    check_ims_rrm_stuck();
    EXPECT_EVENTS(STUCK_LOG(20, 4242), KILL(4242));
}

static void t_stuck_resets_when_not_joining(void)
{
    g_rrm_pid = 4242;
    joining(1);
    check_ims_rrm_stuck();
    g_now = T0 + 3;
    joining(0);
    check_ims_rrm_stuck();
    g_now = T0 + 4;
    joining(1);
    check_ims_rrm_stuck(); /* the count starts here */
    g_now = T0 + 8;
    check_ims_rrm_stuck();
    EXPECT_NONE();
    g_now = T0 + 9;
    check_ims_rrm_stuck();
    EXPECT_EVENTS(STUCK_LOG(5, 4242), KILL(4242));
}

static void t_stuck_resets_when_not_running(void)
{
    g_rrm_pid = 4242;
    joining(1);
    check_ims_rrm_stuck();
    g_now = T0 + 3;
    g_rrm_pid = 0;
    check_ims_rrm_stuck();
    g_now = T0 + 4;
    g_rrm_pid = 4242;
    check_ims_rrm_stuck();
    g_now = T0 + 8;
    check_ims_rrm_stuck();
    EXPECT_NONE();
    g_now = T0 + 9;
    check_ims_rrm_stuck();
    EXPECT_EVENTS(STUCK_LOG(5, 4242), KILL(4242));
}

static void t_stuck_new_pid_restarts_count(void)
{
    g_rrm_pid = 4242;
    joining(1);
    check_ims_rrm_stuck();
    g_now = T0 + 4;
    g_rrm_pid = 5151;
    check_ims_rrm_stuck();
    g_now = T0 + 8;
    check_ims_rrm_stuck();
    EXPECT_NONE();
    g_now = T0 + 9;
    check_ims_rrm_stuck();
    EXPECT_EVENTS(STUCK_LOG(5, 5151), KILL(5151));
}

static void t_stuck_not_joining_cases(void)
{
    g_rrm_pid = 4242;
    for (int mode = 0; mode < 4; mode++)
    {
        g_open_fails = mode == 0;   /* /proc entry gone */
        g_devctl_fails = mode == 1; /* devctl refused */
        joining(1);
        if (mode == 2)
            g_thread_tid = 2;       /* tid 1 is gone: the answer is the next thread */
        if (mode == 3)
            joining(0);             /* thread 1 running */
        check_ims_rrm_stuck();
        g_now += 20;
        check_ims_rrm_stuck();
        g_now += 20;
        check_ims_rrm_stuck();
        EXPECT_NONE();
    }
}
#else
static void t_stuck_host(void)
{
    /* Host build: main_thread_joining() returns 0, so nothing is ever killed. */
    g_rrm_pid = 4242;
    for (int i = 0; i < 10; i++)
    {
        check_ims_rrm_stuck();
        g_now += 20;
    }
    g_rrm_pid = 0;
    check_ims_rrm_stuck();
    EXPECT_NONE();
}
#endif

/* ====================================================================================== */
/* Harness: each scenario in a forked child, so the statics of ims_registration.c start fresh. */
/* ====================================================================================== */
static int g_failed;

static void run(const char *name, void (*fn)(void))
{
    fflush(NULL);
    pid_t pid = fork();
    if (pid < 0)
    {
        perror("fork");
        exit(2);
    }
    if (pid == 0)
    {
        alarm(20); /* a loop that no longer ends fails the scenario */
        g_now = T0;
        g_nev = 0;
        g_lte_monitor_running = 1;
        g_rrm_pid = 100;
        g_current_state = (system_state_t){1, 1, 1};
        g_pps_lte = 1;
        g_pps_phone_idle = 1;
        g_pps_ims_idle = 0; /* registering: no radio reset unless a scenario asks for it */
        fn();
        _exit(0);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
    {
        fprintf(stderr, "FAILED: %s\n", name);
        g_failed++;
    }
}
#define RUN(fn) run(#fn, fn)

int main(void)
{
    RUN(t_wait_connected_at_once);
    RUN(t_wait_connected_later);
    RUN(t_wait_timeout);
    RUN(t_wait_connected_beats_stop);
    RUN(t_wait_stop_pending);
    RUN(t_wait_stop_during_poll);
    RUN(t_wait_voice_off_pending);
    RUN(t_wait_voice_off_during_poll);
    RUN(t_wait_restart_pending);
    RUN(t_wait_restart_during_poll);

    RUN(t_rec_voice_off);
    RUN(t_rec_state_not_ready);
    RUN(t_rec_stop_pending);
    RUN(t_rec_restart_pending);
    RUN(t_rec_monitor_not_running);
    RUN(t_rec_first_attempt_ok);
    RUN(t_rec_stop_in_stop_ims);
    RUN(t_rec_second_attempt_already_connected);
    RUN(t_rec_second_attempt_connected_rrm_gone);
    RUN(t_rec_state_lost_on_second_attempt);
    RUN(t_rec_six_attempts);
    RUN(t_rec_restart_cuts_backoff);
    RUN(t_rec_stop_does_not_cut_backoff);
    RUN(t_rec_voice_off_does_not_cut_backoff);
    RUN(t_rec_monitor_stops_in_backoff);
    RUN(t_rec_stop_in_wait_no_reset);
    RUN(t_rec_restart_in_wait_no_reset);
    RUN(t_rec_voice_off_in_wait_no_reset);
    RUN(t_rec_stop_on_last_poll_no_reset);
    RUN(t_rec_restart_on_last_poll_no_reset);
    RUN(t_rec_radio_reset_between_wait_and_backoff);

    RUN(t_health_voice_off);
    RUN(t_health_not_ready_resets_timers);
    RUN(t_health_interval_and_retry_waits);
    RUN(t_health_healthy);
    RUN(t_health_rrm_crashed);
    RUN(t_health_reconnect_success);
    RUN(t_health_wifi_alias);
    RUN(t_health_wifi_healthy_skips_alias);
    RUN(t_health_wifi_rrm_not_running);
    RUN(t_health_wifi_clears_down_timer);

    RUN(t_berry);
    RUN(t_radio_power);

#if FAKE_QNX
    RUN(t_stuck_kills_after_5s);
    RUN(t_stuck_reports_real_duration);
    RUN(t_stuck_resets_when_not_joining);
    RUN(t_stuck_resets_when_not_running);
    RUN(t_stuck_new_pid_restarts_count);
    RUN(t_stuck_not_joining_cases);
#else
    RUN(t_stuck_host);
#endif

    if (g_failed)
    {
        fprintf(stderr, "test_ims_health: %d scenario(s) failed\n", g_failed);
        return 1;
    }
    puts("test_ims_health: OK");
    return 0;
}
