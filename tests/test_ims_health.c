/* Characterization test for src/ims_registration.c: ims_registration_wait(), ims_registration_reconnect(),
 * ims_registration_check_health(), radio_power_set() and ims_watchdog_check().
 * (The radio reset itself is pinned by test_radio_reset.c; here only its place in the reconnect
 * sequence.)
 *
 * It pins today's behaviour so the file can be restructured without changing it. The daemon's libc
 * calls (sleep, clock_gettime, kill, printf) and neighbour modules are replaced by fakes that record
 * one event line each; a scenario's event list is compared whole. Only EFFECTS are recorded: commands
 * to other modules, sleeps, signals, stdout, appended bytes and log lines. Queries (ims_status_registered,
 * find_pid_by_name, PPS reads, voice_off, ...) are not recorded: their answers are scripted by state or
 * by the fake clock. Each scenario runs in a forked child, since ims_registration.c keeps state in statics
 * the test never touches.
 *
 * ims_watchdog_check() needs main_thread_joining(), which is QNX-only. By default the test fakes the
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
static unsigned long g_thread_object; /* the mutex or thread it waits for */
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

#include "../src/daemon_indicator.h"
#include "../src/ims_registration.c"
#include "../src/radio_power.c"
#include "../src/ims_watchdog.c"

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
    if (g_thread_state == STATE_MUTEX)
        st->blocked.sync.sync = g_thread_object;
    else
        st->blocked.join.tid = (int)g_thread_object;
    return EOK;
}
#else
static int g_rrm_pid;
#endif

/* ---- Fake neighbours ---- */
volatile int g_lte_monitor_running;
volatile sig_atomic_t g_stop_requested;
volatile sig_atomic_t g_restart_requested;
radio_state_t g_radio_state;
int g_drop_pending;
int g_wifi_calling;

/* Scenario knobs. */
static int g_connected;          /* PPS says IMS is registered */
static time_t g_connect_at;      /* ... from this time on (0: never) */
static int g_connect_on_start;   /* ims_service_start() makes IMS register */
static time_t g_state_lost_at;   /* radio_state_read() says data is off from this time on */
static int g_voice_off;
static int g_polls;              /* app_requests_poll_busy() calls so far, and what the Nth one does */
static int g_stop_at_poll, g_off_at_poll, g_restart_at_poll, g_lte_off_at_poll;
static int g_stop_in_stop_ims;
static int g_pps_lte, g_pps_ims_idle, g_pps_phone_idle, g_radio_off;
static int g_refuse_on; /* ON commands cellular-control rejects ("Radio is changing power_state") */
static int g_pps_wifi_off; /* Wi-Fi is not the default interface */
static int g_alias_result;
static const char *g_icon_text;  /* content of the navigator icon object, NULL: unreadable */
static int g_sa_count;           /* transport-mode IPsec SAs in the kernel */

/* Queries. */
int ims_status_registered(void) { return g_connected || (g_connect_at && g_now >= g_connect_at); }
int daemon_indicator_icon_state(char *buf) { return atoi(buf); }
int find_pid_by_name(const char *name, int strict)
{
    if (strcmp(name, "ims_rrm") != 0 || strict != 0)
    {
        fprintf(stderr, "FAIL: find_pid_by_name(%s, %d)\n", name, strict);
        _exit(1);
    }
    return g_rrm_pid;
}
int dial_state_voice_off(void) { return g_voice_off; }
int ims_ipsec_sa_count(void) { return g_sa_count; }

radio_state_t radio_state_read(void)
{
    radio_state_t s = g_radio_state;
    if (g_state_lost_at && g_now >= g_state_lost_at)
        s.data_ok = 0;
    return s;
}
static int g_emergency_only;
int radio_state_emergency_only(void) { return g_emergency_only; }
int radio_state_ready(const radio_state_t *st) { return (st->lte_ok || st->wifi_ok) && st->sim_ok && st->data_ok; }

int pps_attr_contains(const char *pps_path, const char *attr_name, const char *expected_val)
{
    if (strcmp(attr_name, "power_status") == 0)
        return strcmp(expected_val, "OFF") == 0 ? g_radio_off : !g_radio_off;
    if (strcmp(attr_name, "network_technology") == 0 && strcmp(expected_val, "lte") == 0)
        return g_pps_lte;
    if (strcmp(attr_name, "status") == 0 && strcmp(expected_val, "idle") == 0 && strcmp(pps_path, PPS_IMS) == 0)
        return g_pps_ims_idle;
    if (strcmp(attr_name, "phone_state") == 0 && strcmp(expected_val, "idle") == 0)
        return g_pps_phone_idle;
    if (strcmp(attr_name, "default_interface") == 0 && strcmp(expected_val, "bcm") == 0)
        return !g_pps_wifi_off;
    fprintf(stderr, "FAIL: unexpected PPS query %s %s %s\n", pps_path, attr_name, expected_val);
    _exit(1);
}

int dial_call_active(void) { return 0; } /* for ims_watchdog_check_sms(): tests/test_ims_watchdog.c */
int read_file(const char *path, char *buf, size_t max_len)
{
    if (strcmp(path, PPS_ICON) != 0 || !g_icon_text)
        return -1;
    snprintf(buf, max_len, "%s", g_icon_text);
    return (int)strlen(buf);
}

/* The radio-off marker is a real file in a scratch folder (see main). */
char g_data_path[512];
int write_file(const char *path, const char *content, mode_t mode)
{
    (void)mode;
    FILE *f = fopen(path, "w");
    if (!f)
        return -1;
    fputs(content, f);
    return fclose(f);
}
static int marker_exists(void)
{
    char path[600];
    snprintf(path, sizeof(path), "%s/radio-off", g_data_path);
    return access(path, F_OK) == 0;
}

/* Effects. */
int append_file(const char *path, const char *content)
{
    ev("append %s %s", path, content);
    if (strstr(content, "\"ON\"") && g_refuse_on > 0)
        g_refuse_on--;
    else
        g_radio_off = strstr(content, "OFF") != NULL; /* the radio follows what it is told */
    return 0;
}

void app_requests_poll_busy(void)
{
    ev("app_requests_poll_busy");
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

void ims_service_stop(void)
{
    ev("ims_service_stop");
    if (g_stop_in_stop_ims)
        g_stop_requested = 1;
}
void ims_service_start(void)
{
    ev("ims_service_start");
    if (g_connect_on_start)
        g_connected = 1;
}
void ims_service_allow_provisioning(void) { ev("ims_service_allow_provisioning"); }
void ims_routes_delete_stale(void) { ev("ims_routes_delete_stale"); }
void ims_routes_add_missing(void) { ev("ims_routes_add_missing"); }
void ims_snapshot_poll(void) {}
void ims_routes_log_pdn_prefixes(void) { ev("ims_routes_log_pdn_prefixes"); }
static int g_tunnel_up; /* an ipsecN interface is up with an address */
int ims_routes_tunnel_up(void) { return g_tunnel_up; }
static const char *g_sockets = ""; /* netstat lines on SIP ports */
int run_cmd_capture(const char *cmd, char *out, size_t max_len)
{
    (void)cmd;
    snprintf(out, max_len, "%s", g_sockets);
    return (int)strlen(out);
}
void data_dns_check(void) { ev("data_dns_check"); }
void data_reattach_check(void) { ev("data_reattach_check"); }
void ims_stats_on_drop(void) { ev("ims_stats_on_drop"); }
void ims_stats_on_success(void) { ev("ims_stats_on_success"); }
void ims_stats_on_failure(void) { ev("ims_stats_on_failure"); }
int wifi_alias_raise(void)
{
    ev("wifi_alias_raise");
    return 0;
}
int wifi_alias_repair(void)
{
    ev("wifi_alias_repair");
    return g_alias_result;
}
int carrier_publish_reload(void)
{
    ev("carrier_publish_reload");
    return 1;
}

/* ====================================================================================== */
/* Goldens. Written out here, not built with the daemon's format strings.                  */
/* ====================================================================================== */
/* One ims_registration_wait() pass up to the connected check. */
#define RT "ims_routes_add_missing", "data_dns_check", "data_reattach_check"
#define PASS_N RT, "app_requests_poll_busy", "sleep 2"
#define PASS_L(n) RT, "app_requests_poll_busy", "log [BBE] WAITING:" #n, "sleep 2"
#define PASS5(n) PASS_L(n), PASS_N, PASS_N, PASS_N, PASS_N
/* 30 passes, WAITING at passes 0, 5, ..., 25. */
#define WAIT_FAIL PASS5(0), PASS5(10), PASS5(20), PASS5(30), PASS5(40), PASS5(50)

#define ATT(n)                                                                                                      \
    "verbose Attempting IMS reconnect (Attempt " #n "/6)...", "log [BBE] RECONNECT_ATTEMPT:" #n, "ims_service_stop",       \
        "ims_service_allow_provisioning", "ims_service_start"
#define FAILW(n, b)                                                                                                 \
    "log [BBE] RECONNECT_FAILED_WAITING:" #b "s", "verbose Reconnect attempt " #n " failed. Retrying in " #b " seconds..."
#define S1 "app_requests_poll_busy", "sleep 1"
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
#define EPDG_RELOAD "sleep 3", "carrier_publish_reload", "wifi_alias_raise"

#define RADIO_CTL "/pps/services/cellular/radioctrl/control"
#define PWR(s) "append " RADIO_CTL " msg::power\nid::1\ndat:json:{\"state\":\"" s "\"}\n"

#define T0 1000

/* ====================================================================================== */
/* 1. ims_registration_wait()                                                                     */
/* ====================================================================================== */
static void t_wait_connected_at_once(void)
{
    g_connected = 1;
    CHECK_INT("ret", ims_registration_wait(), 1);
    EXPECT_EVENTS(RT);
}

static void t_wait_connected_later(void)
{
    /* The pass at t+12 is the 7th (i = 6); WAITING is logged on passes 0 and 5 only. */
    g_connect_at = T0 + 12;
    CHECK_INT("ret", ims_registration_wait(), 1);
    EXPECT_EVENTS(PASS_L(0), PASS_N, PASS_N, PASS_N, PASS_N, PASS_L(10), RT);
}

static void t_wait_raises_alias_on_tunnel(void)
{
    ims_registration_set_idle_hook(NULL);
    g_tunnel_up = 1;
    g_connect_at = T0 + 2;
    CHECK_INT("ret", ims_registration_wait(), 1);
    EXPECT_EVENTS("ims_routes_add_missing", "wifi_alias_raise", "data_dns_check", "data_reattach_check", "log [BBE] WAITING:0", "sleep 2",
                  "ims_routes_add_missing", "wifi_alias_raise", "data_dns_check", "data_reattach_check");
}

static void t_wait_without_idle_hook(void)
{
    /* Same passes as t_wait_connected_later, with nothing in place of the hook. */
    ims_registration_set_idle_hook(NULL);
    g_connect_at = T0 + 12;
    CHECK_INT("ret", ims_registration_wait(), 1);
    EXPECT_EVENTS(RT, "log [BBE] WAITING:0", "sleep 2", RT, "sleep 2", RT, "sleep 2", RT, "sleep 2", RT, "sleep 2", RT,
                  "log [BBE] WAITING:10", "sleep 2", RT);
    CHECK_INT("polls", g_polls, 0);
}

static void t_wait_timeout(void)
{
    CHECK_INT("ret", ims_registration_wait(), 0);
    EXPECT_EVENTS(WAIT_FAIL);
    CHECK_INT("clock", g_now, T0 + 60);
}

static void t_wait_connected_beats_stop(void)
{
    g_connected = 1;
    g_stop_requested = 1;
    g_restart_requested = 1;
    g_voice_off = 1;
    CHECK_INT("ret", ims_registration_wait(), 1);
    EXPECT_EVENTS(RT);
}

static void t_wait_stop_pending(void)
{
    g_stop_requested = 1;
    CHECK_INT("ret", ims_registration_wait(), 0);
    EXPECT_EVENTS(RT); /* no poll_busy, no sleep */
}

static void t_wait_stop_during_poll(void)
{
    /* Seen right after the poll that sets it: no WAITING, no sleep. */
    g_stop_at_poll = 1;
    CHECK_INT("ret", ims_registration_wait(), 0);
    EXPECT_EVENTS(RT, "app_requests_poll_busy");
}

static void t_wait_voice_off_pending(void)
{
    g_voice_off = 1;
    CHECK_INT("ret", ims_registration_wait(), 0);
    EXPECT_EVENTS(RT, "app_requests_poll_busy"); /* no WAITING:0, no sleep */
}

static void t_wait_voice_off_during_poll(void)
{
    g_off_at_poll = 2;
    CHECK_INT("ret", ims_registration_wait(), 0);
    EXPECT_EVENTS(PASS_L(0), RT, "app_requests_poll_busy");
}

static void t_wait_restart_pending(void)
{
    g_restart_requested = 1;
    CHECK_INT("ret", ims_registration_wait(), 0);
    EXPECT_EVENTS(RT, "app_requests_poll_busy");
}

static void t_wait_restart_during_poll(void)
{
    g_restart_at_poll = 3;
    CHECK_INT("ret", ims_registration_wait(), 0);
    EXPECT_EVENTS(PASS_L(0), PASS_N, RT, "app_requests_poll_busy");
}

/* ====================================================================================== */
/* 2. ims_registration_reconnect()                                                         */
/* ====================================================================================== */
static void t_rec_voice_off(void)
{
    g_voice_off = 1;
    CHECK_INT("ret", ims_registration_reconnect(), 0);
    EXPECT_EVENTS("verbose IMS reconnect skipped: VoLTE is off");
}

static void t_rec_state_not_ready(void)
{
    g_state_lost_at = 1;
    CHECK_INT("ret", ims_registration_reconnect(), 0);
    EXPECT_EVENTS("verbose Aborting IMS reconnect sequence: system state lost during retry");
}

static void t_rec_stop_pending(void)
{
    g_stop_requested = 1;
    CHECK_INT("ret", ims_registration_reconnect(), 0);
    EXPECT_NONE();
}

static void t_rec_restart_pending(void)
{
    g_restart_requested = 1;
    CHECK_INT("ret", ims_registration_reconnect(), 0);
    EXPECT_NONE();
}

static void t_rec_monitor_not_running(void)
{
    g_lte_monitor_running = 0;
    CHECK_INT("ret", ims_registration_reconnect(), 0);
    EXPECT_EVENTS(GAVE_UP);
}

static void t_rec_first_attempt_ok(void)
{
    g_connected = 1;
    CHECK_INT("ret", ims_registration_reconnect(), 1);
    EXPECT_EVENTS(ATT(1), RT, CONNECTED_1);
}

/* With Wi-Fi calling on, a new ims_rrm has no ePDG until the carrier config is reloaded. */
static void t_rec_wifi_calling_reloads(void)
{
    g_wifi_calling = 1;
    g_connected = 1;
    CHECK_INT("ret", ims_registration_reconnect(), 1);
    EXPECT_EVENTS(ATT(1), EPDG_RELOAD, RT, CONNECTED_1);
}

static void t_rec_stop_in_stop_ims(void)
{
    g_stop_in_stop_ims = 1;
    g_pps_ims_idle = 1;
    CHECK_INT("ret", ims_registration_reconnect(), 0);
    EXPECT_EVENTS("verbose Attempting IMS reconnect (Attempt 1/6)...", "log [BBE] RECONNECT_ATTEMPT:1", "ims_service_stop");
}

static void t_rec_second_attempt_already_connected(void)
{
    /* IMS registers after the first wait ended (t+60) and before the second attempt (t+62). */
    g_connect_at = T0 + 61;
    CHECK_INT("ret", ims_registration_reconnect(), 1);
    EXPECT_EVENTS(ATT(1), WAIT_FAIL, FAILW(1, 2), B2, "log [BBE] CONNECTED");
}

static void t_rec_second_attempt_connected_rrm_gone(void)
{
    /* PPS says connected but ims_rrm is not running: the attempt goes ahead. */
    g_rrm_pid = 0;
    g_connect_at = T0 + 61;
    CHECK_INT("ret", ims_registration_reconnect(), 1);
    EXPECT_EVENTS(ATT(1), WAIT_FAIL, FAILW(1, 2), B2, ATT(2), RT, "log [BBE] CONNECTED",
                  "verbose IMS successfully connected on attempt 2");
}

static void t_rec_state_lost_on_second_attempt(void)
{
    /* The state check comes before the "already connected" shortcut. */
    g_state_lost_at = T0 + 61;
    g_connect_at = T0 + 61;
    CHECK_INT("ret", ims_registration_reconnect(), 0);
    EXPECT_EVENTS(ATT(1), WAIT_FAIL, FAILW(1, 2), B2,
                  "verbose Aborting IMS reconnect sequence: system state lost during retry");
}

static void t_rec_six_attempts(void)
{
    CHECK_INT("ret", ims_registration_reconnect(), 0);
    EXPECT_EVENTS(TRY(1, 2, B2), TRY(2, 4, B4), TRY(3, 8, B8), TRY(4, 16, B16), TRY(5, 32, B32),
                  TRY(6, 64, B64), GAVE_UP);
    CHECK_INT("clock", g_now, T0 + 6 * 60 + 2 + 4 + 8 + 16 + 32 + 64);
}

static void t_rec_restart_cuts_backoff(void)
{
    /* Polls: 30 + 2 (attempt 1), 30 + 4 (attempt 2), 30 (attempt 3's wait), then the 3rd one of its
       8 s backoff sets it. The loop ends after that second, and the next attempt returns. */
    g_restart_at_poll = 30 + 2 + 30 + 4 + 30 + 3;
    CHECK_INT("ret", ims_registration_reconnect(), 0);
    EXPECT_EVENTS(TRY(1, 2, B2), TRY(2, 4, B4), ATT(3), WAIT_FAIL, FAILW(3, 8), S1, S1, S1);
}

static void t_rec_stop_cuts_backoff(void)
{
    g_stop_at_poll = 31;
    CHECK_INT("ret", ims_registration_reconnect(), 0);
    EXPECT_EVENTS(ATT(1), WAIT_FAIL, FAILW(1, 2), S1);
}

static void t_rec_voice_off_cuts_backoff(void)
{
    g_off_at_poll = 31;
    CHECK_INT("ret", ims_registration_reconnect(), 0);
    EXPECT_EVENTS(ATT(1), WAIT_FAIL, FAILW(1, 2), S1);
}

static void t_rec_monitor_stops_in_backoff(void)
{
    g_lte_off_at_poll = 31;
    CHECK_INT("ret", ims_registration_reconnect(), 0);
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
    CHECK_INT("ret", ims_registration_reconnect(), 0);
    EXPECT_EVENTS(ATT(1), PASS_L(0), PASS_N, RT, "app_requests_poll_busy");
}

static void t_rec_restart_in_wait_no_reset(void)
{
    stalled_ims();
    g_restart_at_poll = 3;
    CHECK_INT("ret", ims_registration_reconnect(), 0);
    EXPECT_EVENTS(ATT(1), PASS_L(0), PASS_N, RT, "app_requests_poll_busy");
}

static void t_rec_voice_off_in_wait_no_reset(void)
{
    stalled_ims();
    g_off_at_poll = 3;
    CHECK_INT("ret", ims_registration_reconnect(), 0);
    EXPECT_EVENTS(ATT(1), PASS_L(0), PASS_N, RT, "app_requests_poll_busy");
}

static void t_rec_stop_on_last_poll_no_reset(void)
{
    stalled_ims();
    g_stop_at_poll = 30;
    CHECK_INT("ret", ims_registration_reconnect(), 0);
    EXPECT_EVENTS(ATT(1), PASS5(0), PASS5(10), PASS5(20), PASS5(30), PASS5(40), PASS_L(50), PASS_N, PASS_N,
                  PASS_N, RT, "app_requests_poll_busy");
}

static void t_rec_restart_on_last_poll_no_reset(void)
{
    stalled_ims();
    g_restart_at_poll = 30;
    CHECK_INT("ret", ims_registration_reconnect(), 0);
    EXPECT_EVENTS(ATT(1), PASS5(0), PASS5(10), PASS5(20), PASS5(30), PASS5(40), PASS_L(50), PASS_N, PASS_N,
                  PASS_N, RT, "app_requests_poll_busy");
}

static void t_rec_radio_reset_between_wait_and_backoff(void)
{
    /* The reset's own rules are in test_radio_reset.c. Here: where it sits in the sequence. IMS
       registers 6 s into the reset's wait, and the next attempt finds it connected. */
    stalled_ims();
    g_connect_at = T0 + 66;
    CHECK_INT("ret", ims_registration_reconnect(), 1);
    EXPECT_EVENTS(ATT(1), WAIT_FAIL, "log [BBE] RADIO_RESET: IMS connection stalled", PWR("OFF"), PWR("ON"), "sleep 1",
                  "sleep 2", "sleep 2", "sleep 2", FAILW(1, 2), B2, "log [BBE] CONNECTED");
}

/* ====================================================================================== */
/* 3. ims_registration_check_health()                                                                   */
/* ====================================================================================== */
#define PDN "ims_routes_log_pdn_prefixes"

static void t_health_voice_off(void)
{
    int was_ready = 0;
    g_radio_state = (radio_state_t){0, 0, 0};
    g_voice_off = 1;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN);
    CHECK_INT("was_ready", was_ready, 0);
    was_ready = 1;
    g_radio_state = (radio_state_t){1, 1, 1};
    g_now += 100;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN);
    CHECK_INT("was_ready", was_ready, 1);
}

static void t_health_not_ready_resets_timers(void)
{
    int was_ready = 1;
    g_radio_state = (radio_state_t){1, 1, 1};
    ims_registration_check_health(&was_ready); /* unhealthy: the 60 s start */
    EXPECT_EVENTS(PDN);

    g_now = T0 + 50;
    g_radio_state = (radio_state_t){1, 1, 0};
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN);
    CHECK_INT("was_ready", was_ready, 1);

    /* The 60 s count starts again here, so nothing at 61 s from the first sighting. */
    g_now = T0 + 61;
    g_radio_state = (radio_state_t){1, 1, 1};
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_now = T0 + 111; /* 50 s */
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN);

    g_lte_monitor_running = 0;
    g_now = T0 + 121; /* 60 s: drop, reconnect fails at once */
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, "log [BBE] DROPPED: IMS_LOST", "ims_stats_on_drop", GAVE_UP, "ims_stats_on_failure");
    CHECK_INT("was_ready", was_ready, 0);

    /* After that failure the wait is 300 s, but losing the state restores 60 s. */
    g_now = T0 + 122;
    g_radio_state = (radio_state_t){0, 1, 1};
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_now = T0 + 123;
    g_radio_state = (radio_state_t){1, 1, 1};
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_now = T0 + 183;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, GAVE_UP, "ims_stats_on_failure"); /* was_ready was 0: no DROPPED line */
}

static void t_health_interval_and_retry_waits(void)
{
    int was_ready = 1;
    g_radio_state = (radio_state_t){1, 1, 1};

    g_connected = 1;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN);
    CHECK_INT("was_ready", was_ready, 1);

    /* While ready the check runs every 10 s: this unhealthy sighting at +5 is skipped... */
    g_connected = 0;
    g_now = T0 + 5;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN);
    /* ...so the 60 s count starts at +15, and +65 (50 s) is still inside it. */
    g_now = T0 + 15;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_now = T0 + 65;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN);

    g_lte_monitor_running = 0;
    g_now = T0 + 75;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, "log [BBE] DROPPED: IMS_LOST", "ims_stats_on_drop", GAVE_UP, "ims_stats_on_failure");
    CHECK_INT("was_ready", was_ready, 0);

    /* Recovering: every pass checks, and the wait is 300 s from the end of the failed reconnect. */
    g_now = T0 + 76;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_now = T0 + 374;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_now = T0 + 375;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, GAVE_UP, "ims_stats_on_failure");
    CHECK_INT("was_ready", was_ready, 0);

    /* Next try 300 s later succeeds: ims_stats_on_success, was_ready set, and the wait is 60 s again. */
    g_lte_monitor_running = 1;
    g_connect_on_start = 1;
    g_now = T0 + 674;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_now = T0 + 675;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, ATT(1), RT, CONNECTED_1, "ims_stats_on_success");
    CHECK_INT("was_ready", was_ready, 1);

    g_connected = 0;
    g_connect_on_start = 0;
    g_lte_monitor_running = 0;
    g_now = T0 + 690;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_now = T0 + 740;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_now = T0 + 750;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, "log [BBE] DROPPED: IMS_LOST", "ims_stats_on_drop", GAVE_UP, "ims_stats_on_failure");
    CHECK_INT("was_ready", was_ready, 0);
}

static void t_health_healthy(void)
{
    int was_ready = 0;
    g_radio_state = (radio_state_t){1, 1, 1};
    g_connected = 1;

    /* Back after a drop: CONNECTED and a success. */
    g_drop_pending = 1;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, "log [BBE] CONNECTED", "ims_stats_on_success");
    CHECK_INT("was_ready", was_ready, 1);

    /* Already ready: nothing, even with a drop pending. */
    g_now += 10;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN);

    /* Not ready and no drop pending (the drop was never counted): ready again, silently. */
    was_ready = 0;
    g_drop_pending = 0;
    g_now += 1;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN);
    CHECK_INT("was_ready", was_ready, 1);
}

static void t_health_rrm_crashed(void)
{
    /* The PPS still says connected, but ims_rrm is gone: unhealthy, and with no grace, since a crashed
       ims_rrm does not come back by itself. The next check restarts it. */
    int was_ready = 1;
    g_radio_state = (radio_state_t){1, 1, 1};
    g_connected = 1;
    g_rrm_pid = 0;
    g_lte_monitor_running = 0;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_now = T0 + 9;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_now = T0 + 10;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, "log [BBE] DROPPED: IMS_LOST", "ims_stats_on_drop", GAVE_UP, "ims_stats_on_failure");
    CHECK_INT("was_ready", was_ready, 0);
}

static void t_health_reconnect_success(void)
{
    int was_ready = 1;
    g_radio_state = (radio_state_t){1, 1, 1};
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_connect_on_start = 1;
    g_now = T0 + 60;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, "log [BBE] DROPPED: IMS_LOST", "ims_stats_on_drop", ATT(1), RT, CONNECTED_1, "ims_stats_on_success");
    CHECK_INT("was_ready", was_ready, 1);

    /* The timers restarted: the next outage again needs 60 s. */
    g_connected = 0;
    g_connect_on_start = 0;
    g_lte_monitor_running = 0;
    g_now = T0 + 70;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_now = T0 + 120;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_now = T0 + 130;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, "log [BBE] DROPPED: IMS_LOST", "ims_stats_on_drop", GAVE_UP, "ims_stats_on_failure");
}

/* ---- Wi-Fi calling ---- */
#define WIFI_RESTART                                                                                                \
    "log [BBE] WIFI_CALLING_RESTART: interworking alias repaired", "ims_service_stop", "ims_service_start", "sleep 3",             \
        "carrier_publish_reload", "wifi_alias_raise"

static void t_health_wifi_alias(void)
{
    int was_ready = 0;
    g_radio_state = (radio_state_t){1, 1, 1};
    g_wifi_calling = 1;

    /* First pass: the alias is checked at once, then at most once per 60 s. Result 0: nothing else. */
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, "wifi_alias_repair");
    g_now = T0 + 59;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_now = T0 + 60;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, "wifi_alias_repair");

    /* Negative: nothing else either (only > 0 counts). */
    g_alias_result = -1;
    g_now = T0 + 120;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, "wifi_alias_repair");

    /* Repaired: the daemon redoes the startup order. */
    g_alias_result = 2;
    g_now = T0 + 180;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, "wifi_alias_repair", WIFI_RESTART);
    CHECK_INT("clock", g_now, T0 + 183);
    CHECK_INT("was_ready", was_ready, 0);

    /* The 60 s is counted from the check, not from the end of the restart. */
    g_now = T0 + 239;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_now = T0 + 240;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, "wifi_alias_repair", WIFI_RESTART);

    /* Never the reconnect path, however long it lasts (the stuck restart is tested below). */
    g_alias_result = 0;
    g_pps_phone_idle = 1;
    for (int i = 0; i < 20; i++)
    {
        g_now += 30;
        ims_registration_check_health(&was_ready);
    }
    CHECK_INT("was_ready", was_ready, 0);
    int reconnects = 0;
    for (int i = 0; i < g_nev; i++)
        reconnects += strstr(g_ev[i], "RECONNECT") != NULL || strstr(g_ev[i], "DROPPED") != NULL;
    CHECK_INT("reconnect lines", reconnects, 0);
}

#define WIFI_STUCK_RESTART                                                                                         \
    "log [BBE] WIFI_CALLING_RESTART: IMS not registered", "ims_service_stop", "ims_service_start", "sleep 3",             \
        "carrier_publish_reload", "wifi_alias_raise"

static void t_health_wifi_only_reload_is_bounded(void)
{
    int was_ready = 0;
    g_radio_state = (radio_state_t){0, 1, 1, 1};
    g_wifi_calling = 1;
    g_pps_lte = 0;

    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, "wifi_alias_repair");
    g_now = T0 + 180;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, "wifi_alias_repair", "log [BBE] WIFI_ONLY_RECOVERY: one IMS reload while LTE is absent",
                  WIFI_STUCK_RESTART);

    g_now += 1800;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, "wifi_alias_repair");

    g_radio_state.wifi_ok = 0;
    g_pps_wifi_off = 1;
    g_now += 1800;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN);

    g_radio_state.wifi_ok = 1;
    g_pps_wifi_off = 0;
    g_now += 60;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, "wifi_alias_repair");
    g_now += 180;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, "wifi_alias_repair");

    /* A Wi-Fi reconnect does not grant another reload. LTE service renews the budget. */
    g_radio_state.lte_ok = 1;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_radio_state.lte_ok = 0;
    g_now += 360;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, "wifi_alias_repair", "log [BBE] WIFI_ONLY_RECOVERY: one IMS reload while LTE is absent",
                  WIFI_STUCK_RESTART);
}

static void t_health_wifi_stuck(void)
{
    int was_ready = 0;
    g_radio_state = (radio_state_t){1, 1, 1};
    g_wifi_calling = 1;
    g_pps_phone_idle = 1;

    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, "wifi_alias_repair");

    /* 180 s unregistered: the startup order again. */
    g_now = T0 + 179;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, "wifi_alias_repair");
    g_now = T0 + 180;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, WIFI_STUCK_RESTART);

    /* Then twice as long each time, counted from the check. */
    g_now = T0 + 539;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, "wifi_alias_repair");
    g_now = T0 + 540;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, WIFI_STUCK_RESTART);

    /* Not during a call. */
    g_pps_phone_idle = 0;
    g_now = T0 + 1260;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, "wifi_alias_repair");
    g_pps_phone_idle = 1;
    g_now = T0 + 1270;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, WIFI_STUCK_RESTART);

    /* Capped at 30 min. */
    for (int i = 0; i < 4; i++)
    {
        g_now += 1800;
        ims_registration_check_health(&was_ready);
        EXPECT_EVENTS(PDN, "wifi_alias_repair", WIFI_STUCK_RESTART);
    }

    /* A registration puts the wait back to 180 s. */
    g_connected = 1;
    g_now += 10;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_connected = 0;
    g_now += 10;
    time_t lost = g_now;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_now = lost + 170; /* checks every 10 s once was_ready is set */
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, "wifi_alias_repair");
    g_now = lost + 180;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, WIFI_STUCK_RESTART);

    /* LTE lost and back: the count starts over at 180 s. */
    g_now += 100;
    g_radio_state = (radio_state_t){0, 1, 1};
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_radio_state = (radio_state_t){1, 1, 1};
    g_now += 10;
    time_t back = g_now;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, "wifi_alias_repair");
    g_now = back + 170;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, "wifi_alias_repair");
    g_now = back + 180;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, WIFI_STUCK_RESTART);
}

static void t_health_wifi_stuck_without_wifi(void)
{
    /* Wi-Fi went away and ims_rrm sits unregistered on LTE: no ePDG attempt to wait for, so 60 s, then 120 s. */
    int was_ready = 0;
    g_radio_state = (radio_state_t){1, 1, 1};
    g_wifi_calling = 1;
    g_pps_phone_idle = 1;
    g_pps_wifi_off = 1;

    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, "wifi_alias_repair");
    g_now = T0 + 59;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_now = T0 + 60;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, "wifi_alias_repair", WIFI_STUCK_RESTART);
    g_now = T0 + 179;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, "wifi_alias_repair");
    g_now = T0 + 180;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, WIFI_STUCK_RESTART);

    /* Wi-Fi back: the long wait again (now 720 s after two restarts), so an ePDG attempt is left alone. */
    g_pps_wifi_off = 0;
    g_now = T0 + 180 + 719;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, "wifi_alias_repair");
    g_now = T0 + 180 + 720;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, WIFI_STUCK_RESTART);
}

static void t_health_wifi_emergency_only(void)
{
    /* Camped on another carrier for emergency calls: no restart, then a full 60 s once our network is back. */
    int was_ready = 0;
    g_radio_state = (radio_state_t){1, 1, 1};
    g_wifi_calling = 1;
    g_pps_phone_idle = 1;
    g_pps_wifi_off = 1;
    g_emergency_only = 1;

    for (int i = 0; i <= 10; i++)
    {
        g_now = T0 + i * 60;
        ims_registration_check_health(&was_ready);
        EXPECT_EVENTS(PDN, "wifi_alias_repair");
    }
    g_emergency_only = 0;
    g_now = T0 + 659;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_now = T0 + 660;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, "wifi_alias_repair", WIFI_STUCK_RESTART);

    /* With Wi-Fi an ePDG login may be stuck whatever the LTE: still restarted. */
    g_pps_wifi_off = 0;
    g_emergency_only = 1;
    g_now = T0 + 660 + 360;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, "wifi_alias_repair", WIFI_STUCK_RESTART);
}

#define TUNNEL_STALL "log [BBE] WIFI_TUNNEL_UNREGISTERED: tunnel up, IMS not registered"
#define TUNNEL_RESTART                                                                                              \
    "log [BBE] WIFI_CALLING_RESTART: IMS not registered over the tunnel", "ims_service_stop", "ims_service_start",     \
        "sleep 3", "carrier_publish_reload", "wifi_alias_raise"

static void t_health_wifi_stuck_over_tunnel(void)
{
    /* The tunnel is up but ims_rrm does not register over it (seen for 15 min). The stall is logged once per tunnel
       after 45 s, with the SIP sockets, and ims_rrm restarted after 90 s, then twice as long each time:
       ims_service_stop() closes the tunnel first, so the modem's handover flag is no longer left set. */
    int was_ready = 0;
    g_radio_state = (radio_state_t){1, 1, 1};
    g_wifi_calling = 1;
    g_pps_phone_idle = 1;
    g_tunnel_up = 1;

    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, "wifi_alias_repair", "wifi_alias_raise"); /* raised on every pass of the first 45 s */
    g_now = T0 + 44;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, "wifi_alias_raise");
    g_sockets = "tcp6 0 0 2a00:f50:8042:83.50003 *.* LISTEN\nudp6 0 0 2a00:f50:8042:83.50003 *.*\n";
    g_now = T0 + 45;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, "log [BBE] SIP_SOCKET: tcp6 0 0 2a00:f50:8042:83.50003 *.* LISTEN",
                  "log [BBE] SIP_SOCKET: udp6 0 0 2a00:f50:8042:83.50003 *.*", TUNNEL_STALL);
    g_sockets = "";

    /* Logged once; the restart at 90 s. */
    g_now = T0 + 89;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, "wifi_alias_repair");
    g_now = T0 + 90;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, TUNNEL_RESTART);

    /* The next ims_rrm's tunnel gets 180 s, and not during a call. */
    g_now = T0 + 100;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, "wifi_alias_raise");
    g_now = T0 + 279;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, "wifi_alias_repair", "log [BBE] SIP_SOCKET: none", TUNNEL_STALL);
    g_pps_phone_idle = 0;
    g_now = T0 + 280;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_pps_phone_idle = 1;
    g_now = T0 + 290;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, TUNNEL_RESTART);

    /* Registered on LTE, without the tunnel: the wait stays at 360 s, or a network that refuses registration over
       the tunnel would be restarted every few minutes for ever. */
    g_tunnel_up = 0;
    g_connected = 1;
    g_now = T0 + 300;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_connected = 0;
    g_tunnel_up = 1;
    g_now = T0 + 310; /* checks every 10 s once was_ready is set */
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, "wifi_alias_raise");
    g_now = T0 + 660;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, "wifi_alias_repair", "log [BBE] SIP_SOCKET: none", TUNNEL_STALL);
    g_now = T0 + 670;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, TUNNEL_RESTART);

    /* Registered over the tunnel: back to 90 s. */
    g_connected = 1;
    g_now = T0 + 690;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_connected = 0;
    g_now = T0 + 700;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, "wifi_alias_raise");
    g_now = T0 + 780;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, "wifi_alias_repair", "log [BBE] SIP_SOCKET: none", TUNNEL_STALL);
    g_now = T0 + 790;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, TUNNEL_RESTART);

    /* Tunnel gone: the restart without a tunnel counts from the last one, 180 s. */
    g_tunnel_up = 0;
    g_now = T0 + 960;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, "wifi_alias_repair");
    g_now = T0 + 970;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, WIFI_STUCK_RESTART);
}

static void t_health_wifi_tunnel_wait_capped(void)
{
    /* 90 s, then twice as long each time, up to 30 min. */
    const int waits[] = {90, 180, 360, 720, 1440, 1800, 1800};
    int was_ready = 0;
    g_radio_state = (radio_state_t){1, 1, 1};
    g_wifi_calling = 1;
    g_pps_phone_idle = 1;
    g_tunnel_up = 1;
    for (int i = 0; i < (int)(sizeof(waits) / sizeof(waits[0])); i++)
    {
        time_t since = g_now;
        int restarts = 0;
        ims_registration_check_health(&was_ready);
        g_now = since + waits[i] - 1;
        ims_registration_check_health(&was_ready);
        for (int k = 0; k < g_nev; k++)
            restarts += strstr(g_ev[k], "over the tunnel") != NULL;
        CHECK_INT("before the wait", restarts, 0);
        g_now = since + waits[i];
        ims_registration_check_health(&was_ready);
        for (int k = 0; k < g_nev; k++)
            restarts += strstr(g_ev[k], "over the tunnel") != NULL;
        CHECK_INT("at the wait", restarts, 1);
        g_nev = 0;
    }
}

static void t_health_wifi_healthy_skips_alias(void)
{
    int was_ready = 0;
    g_radio_state = (radio_state_t){1, 1, 1};
    g_wifi_calling = 1;
    g_connected = 1;
    g_alias_result = 5;
    g_drop_pending = 1;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, "log [BBE] CONNECTED", "ims_stats_on_success");
    CHECK_INT("was_ready", was_ready, 1);
}

static void t_health_wifi_rrm_not_running(void)
{
    /* No ims_rrm: the normal path, no alias check, and it reconnects after 60 s. */
    int was_ready = 0;
    g_radio_state = (radio_state_t){1, 1, 1};
    g_wifi_calling = 1;
    g_rrm_pid = 0;
    g_lte_monitor_running = 0;
    g_alias_result = 5;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_now = T0 + 60;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, GAVE_UP, "ims_stats_on_failure");
}

static void t_health_wifi_rrm_gone_reconnect_reloads(void)
{
    /* ims_rrm died after a tunnel teardown; the one the reconnect starts registers on LTE and looks healthy,
       so without the reload here nothing would ever give it the ePDG. */
    int was_ready = 0;
    g_radio_state = (radio_state_t){1, 1, 1};
    g_wifi_calling = 1;
    g_rrm_pid = 0;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_connect_on_start = 1;
    g_now = T0 + 60;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, ATT(1), EPDG_RELOAD, RT, CONNECTED_1, "ims_stats_on_success");
    CHECK_INT("was_ready", was_ready, 1);
}

static void t_health_wifi_clears_down_timer(void)
{
    int was_ready = 0;
    g_radio_state = (radio_state_t){1, 1, 1};
    g_lte_monitor_running = 0;
    ims_registration_check_health(&was_ready); /* without Wi-Fi: the 60 s count starts at T0 */
    EXPECT_EVENTS(PDN);

    g_wifi_calling = 1;
    g_now = T0 + 20;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, "wifi_alias_repair");

    /* Wi-Fi off again after 70 s: the count starts over instead of firing. */
    g_wifi_calling = 0;
    g_now = T0 + 70;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_now = T0 + 129;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_now = T0 + 130;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, GAVE_UP, "ims_stats_on_failure");
}

/* ---- Stale IPsec SAs while registered ---- */
#define SA_LOG(n) "log [BBE] IPSEC_SA: " #n " in the kernel, restarting IMS"
#define SA_RESTART(n) SA_LOG(n), "ims_service_stop", "ims_service_start"

static void t_health_ipsec_restart(void)
{
    int was_ready = 1;
    g_connected = 1;
    g_sa_count = 24;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, SA_RESTART(24));
    CHECK_INT("was_ready", was_ready, 1);
}

static void t_health_ipsec_restart_wifi(void)
{
    int was_ready = 1;
    g_wifi_calling = 1;
    g_connected = 1;
    g_sa_count = 24;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, SA_LOG(24), "log [BBE] WIFI_CALLING_RESTART: stale IPsec SAs", "ims_service_stop",
                  "ims_service_start", EPDG_RELOAD);
}

static void t_health_ipsec_below_limit(void)
{
    int was_ready = 1;
    g_connected = 1;
    g_sa_count = 23;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN);
}

/* Not during a call, and the next look is 600 s after the last one. */
static void t_health_ipsec_call_then_interval(void)
{
    int was_ready = 1;
    g_connected = 1;
    g_sa_count = 24;
    g_pps_phone_idle = 0;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_pps_phone_idle = 1;
    g_now = T0 + 590; /* the last health pass before 600 s, which run every 10 s */
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_now = T0 + 600;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, SA_RESTART(24));
}

/* Three restarts in a row at most while the count stays high; a pass with a low count allows three more. */
static void t_health_ipsec_three_restarts(void)
{
    int was_ready = 1;
    g_connected = 1;
    g_sa_count = 30;
    for (int i = 0; i < 3; i++)
    {
        ims_registration_check_health(&was_ready);
        EXPECT_EVENTS(PDN, SA_RESTART(30));
        g_now += 600;
    }
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_sa_count = 8;
    g_now += 600;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN);
    g_sa_count = 24;
    g_now += 600;
    ims_registration_check_health(&was_ready);
    EXPECT_EVENTS(PDN, SA_RESTART(24));
}

/* ====================================================================================== */
/* 4. radio_power_set()                                                                    */
/* ====================================================================================== */
static void t_radio_power(void)
{
    radio_power_set("OFF");
    EXPECT_EVENTS(PWR("OFF"));
    radio_power_set("ON");
    EXPECT_EVENTS(PWR("ON"));
}

/* Off: marker first, then OFF, waiting until it reads OFF. On: confirmed after a second, marker gone. */
static void t_radio_power_off_on(void)
{
    radio_power_off();
    EXPECT_EVENTS(PWR("OFF"));
    CHECK_INT("marker while off", marker_exists(), 1);
    CHECK_INT("on", radio_power_on(), 1);
    EXPECT_EVENTS(PWR("ON"), "sleep 1");
    CHECK_INT("marker gone", marker_exists(), 0);
}

/* cellular-control rejects the first two ONs while its power state changes: sent again every 3 s. */
static void t_radio_power_on_refused(void)
{
    radio_power_off();
    g_nev = 0;
    g_refuse_on = 2;
    CHECK_INT("on", radio_power_on(), 1);
    EXPECT_EVENTS(PWR("ON"), "sleep 1", "sleep 1", "sleep 1", PWR("ON"), "sleep 1", "sleep 1", "sleep 1", PWR("ON"),
                  "sleep 1", "log [BBE] RADIO_ON: after 7 s");
    CHECK_INT("marker gone", marker_exists(), 0);
}

/* Never on: gives up after 30 s, ten tries, and keeps the marker for the next start. */
static void t_radio_power_on_never(void)
{
    radio_power_off();
    g_nev = 0;
    g_refuse_on = 1000;
    CHECK_INT("on", radio_power_on(), 0);
    CHECK_INT("events", g_nev, 30 + 10 + 1);
    CHECK_INT("last", strcmp(g_ev[g_nev - 1], "log [BBE] RADIO_ON_FAILED: still off after 30 s"), 0);
    CHECK_INT("marker kept", marker_exists(), 1);
}

/* Start after such a failure (or a reboot in between): the radio is turned on. */
static void t_radio_power_restore(void)
{
    radio_power_off();
    g_nev = 0;
    radio_power_restore();
    EXPECT_EVENTS("log [BBE] RADIO_ON: left off by an earlier run, turning it on", PWR("ON"), "sleep 1");
    CHECK_INT("marker gone", marker_exists(), 0);
    radio_power_restore();
    EXPECT_NONE(); /* no marker: nothing */
}

/* Marker but the radio is on (the user turned it on): only the marker goes. */
static void t_radio_power_restore_radio_on(void)
{
    radio_power_off();
    g_radio_off = 0;
    g_nev = 0;
    radio_power_restore();
    EXPECT_NONE();
    CHECK_INT("marker gone", marker_exists(), 0);
}

/* ====================================================================================== */
/* 5. ims_watchdog_check()                                                                */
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
    ims_watchdog_check(); /* first sighting: remembered */
    EXPECT_NONE();
    g_now = T0 + 4;
    ims_watchdog_check();
    EXPECT_NONE();
    g_now = T0 + 5;
    ims_watchdog_check();
    EXPECT_EVENTS(STUCK_LOG(5, 4242), KILL(4242));

    /* Forgotten after the kill: the same pid is seen as new again, and killed 5 s later. */
    g_now = T0 + 6;
    ims_watchdog_check();
    EXPECT_NONE();
    g_now = T0 + 10;
    ims_watchdog_check();
    EXPECT_NONE();
    g_now = T0 + 11;
    ims_watchdog_check();
    EXPECT_EVENTS(STUCK_LOG(5, 4242), KILL(4242));
}

/* The audio lock is held by a thread io-audio never answers: the main thread waits for one mutex. */
static void t_stuck_on_a_mutex(void)
{
    g_rrm_pid = 4242;
    g_thread_tid = 1;
    g_thread_state = STATE_MUTEX;
    g_thread_object = 0x10d94fe0;
    ims_watchdog_check();
    g_now = T0 + 4;
    ims_watchdog_check();
    EXPECT_NONE();
    g_now = T0 + 5;
    ims_watchdog_check();
    EXPECT_EVENTS("log [BBE] IMS_RRM_STUCK: main thread locked out for 5s, killing pid 4242", KILL(4242));
}

/* Short waits for different mutexes, each caught by a check, are normal work. */
static void t_stuck_other_mutex_restarts_count(void)
{
    g_rrm_pid = 4242;
    g_thread_tid = 1;
    g_thread_state = STATE_MUTEX;
    for (int i = 0; i < 10; i++)
    {
        g_thread_object = 0x1000 + i;
        ims_watchdog_check();
        g_now += 4;
    }
    joining(1); /* the same number, but another kind of wait */
    g_thread_object = 0x1009;
    ims_watchdog_check();
    EXPECT_NONE();
}

static void t_stuck_reports_real_duration(void)
{
    g_rrm_pid = 4242;
    joining(1);
    ims_watchdog_check();
    g_now = T0 + 20;
    ims_watchdog_check();
    EXPECT_EVENTS(STUCK_LOG(20, 4242), KILL(4242));
}

static void t_stuck_resets_when_not_joining(void)
{
    g_rrm_pid = 4242;
    joining(1);
    ims_watchdog_check();
    g_now = T0 + 3;
    joining(0);
    ims_watchdog_check();
    g_now = T0 + 4;
    joining(1);
    ims_watchdog_check(); /* the count starts here */
    g_now = T0 + 8;
    ims_watchdog_check();
    EXPECT_NONE();
    g_now = T0 + 9;
    ims_watchdog_check();
    EXPECT_EVENTS(STUCK_LOG(5, 4242), KILL(4242));
}

static void t_stuck_resets_when_not_running(void)
{
    g_rrm_pid = 4242;
    joining(1);
    ims_watchdog_check();
    g_now = T0 + 3;
    g_rrm_pid = 0;
    ims_watchdog_check();
    g_now = T0 + 4;
    g_rrm_pid = 4242;
    ims_watchdog_check();
    g_now = T0 + 8;
    ims_watchdog_check();
    EXPECT_NONE();
    g_now = T0 + 9;
    ims_watchdog_check();
    EXPECT_EVENTS(STUCK_LOG(5, 4242), KILL(4242));
}

static void t_stuck_new_pid_restarts_count(void)
{
    g_rrm_pid = 4242;
    joining(1);
    ims_watchdog_check();
    g_now = T0 + 4;
    g_rrm_pid = 5151;
    ims_watchdog_check();
    g_now = T0 + 8;
    ims_watchdog_check();
    EXPECT_NONE();
    g_now = T0 + 9;
    ims_watchdog_check();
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
        ims_watchdog_check();
        g_now += 20;
        ims_watchdog_check();
        g_now += 20;
        ims_watchdog_check();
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
        ims_watchdog_check();
        g_now += 20;
    }
    g_rrm_pid = 0;
    ims_watchdog_check();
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
        g_radio_state = (radio_state_t){1, 1, 1};
        g_pps_lte = 1;
        g_pps_phone_idle = 1;
        g_pps_ims_idle = 0; /* registering: no radio reset unless a scenario asks for it */
        ims_registration_set_idle_hook(app_requests_poll_busy);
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
    char scratch[] = "/tmp/test_ims_health.XXXXXX";
    if (!mkdtemp(scratch))
        return 2;
    snprintf(g_data_path, sizeof(g_data_path), "%s", scratch);
    RUN(t_wait_connected_at_once);
    RUN(t_wait_connected_later);
    RUN(t_wait_raises_alias_on_tunnel);
    RUN(t_wait_timeout);
    RUN(t_wait_without_idle_hook);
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
    RUN(t_rec_wifi_calling_reloads);
    RUN(t_rec_stop_in_stop_ims);
    RUN(t_rec_second_attempt_already_connected);
    RUN(t_rec_second_attempt_connected_rrm_gone);
    RUN(t_rec_state_lost_on_second_attempt);
    RUN(t_rec_six_attempts);
    RUN(t_rec_restart_cuts_backoff);
    RUN(t_rec_stop_cuts_backoff);
    RUN(t_rec_voice_off_cuts_backoff);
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
    RUN(t_health_wifi_only_reload_is_bounded);
    RUN(t_health_wifi_stuck);
    RUN(t_health_wifi_stuck_without_wifi);
    RUN(t_health_wifi_emergency_only);
    RUN(t_health_wifi_stuck_over_tunnel);
    RUN(t_health_wifi_tunnel_wait_capped);
    RUN(t_health_wifi_healthy_skips_alias);
    RUN(t_health_wifi_rrm_not_running);
    RUN(t_health_wifi_rrm_gone_reconnect_reloads);
    RUN(t_health_wifi_clears_down_timer);
    RUN(t_health_ipsec_restart);
    RUN(t_health_ipsec_restart_wifi);
    RUN(t_health_ipsec_below_limit);
    RUN(t_health_ipsec_call_then_interval);
    RUN(t_health_ipsec_three_restarts);

    RUN(t_radio_power);
    RUN(t_radio_power_off_on);
    RUN(t_radio_power_on_refused);
    RUN(t_radio_power_on_never);
    RUN(t_radio_power_restore);
    RUN(t_radio_power_restore_radio_on);

#if FAKE_QNX
    RUN(t_stuck_kills_after_5s);
    RUN(t_stuck_on_a_mutex);
    RUN(t_stuck_other_mutex_restarts_count);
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
