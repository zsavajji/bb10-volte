/* Characterization test for src/ims_stats.c: the counters, the average recovery time, the exact
 * text of the stats file and of --stats on the command line.
 *
 * It pins today's behaviour so the file can be restructured without changing it. The clock
 * (clock_gettime, time), localtime (UTC here, so the text does not depend on the host's time zone),
 * slog2f and fopen of the stats file are replaced by fakes; each effect is one event line.
 * Each scenario runs in a forked child.
 *
 * Build and run (from the repo root):
 *   cc -std=gnu99 -Wall -Wno-unused-function -Isrc -Itests/qnx/status -Itests/qnx tests/test_daemon_stats.c -o build/test_daemon_stats && ./build/test_daemon_stats
 */
#include "check_fake.h"

#include <time.h>
#include <sys/slog2.h>

/* ---- The clock ---- */
static struct timespec g_mono;
static time_t g_now;
static int g_localtime_null;
static char g_statfile[300];  /* where /var/run/bb10_volte_stats.txt really is */
static int g_open_write_fails;

static int fake_clock_gettime(clockid_t id, struct timespec *ts)
{
    if (id != CLOCK_MONOTONIC)
        return -1;
    *ts = g_mono;
    return 0;
}

static time_t fake_time(time_t *t)
{
    if (t)
        *t = g_now;
    return g_now;
}

static struct tm *fake_localtime(const time_t *t)
{
    return g_localtime_null ? NULL : gmtime(t);
}

static FILE *fake_fopen(const char *path, const char *mode)
{
    if (strcmp(path, "/var/run/bb10_volte_stats.txt") != 0)
        return NULL;
    if (strcmp(mode, "w") == 0 && g_open_write_fails)
        return NULL;
    if (strcmp(mode, "w") != 0 && strcmp(mode, "r") != 0)
        return NULL;
    return fopen(g_statfile, mode);
}

int slog2f(slog2_buffer_t buffer, uint16_t code, uint8_t severity, const char *fmt, ...)
{
    char text[600];
    va_list ap;
    (void)buffer;
    (void)code;
    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    ev("slog2 %s %s", severity == SLOG2_INFO ? "INFO" : severity == SLOG2_WARNING ? "WARNING" : "?", text);
    return 0;
}

#define clock_gettime fake_clock_gettime
#define time fake_time
#define localtime fake_localtime
#define fopen fake_fopen
#include "../src/ims_stats.c"
#undef clock_gettime
#undef time
#undef localtime
#undef fopen

/* The stats file as the code wrote it, NULL when absent. */
static const char *stats_file(void)
{
    static char buf[2048];
    FILE *f = fopen(g_statfile, "r");
    size_t n;
    if (!f)
        return NULL;
    n = fread(buf, 1, sizeof(buf) - 1, f);
    buf[n] = '\0';
    fclose(f);
    return buf;
}

static void put_stats_file(const char *text)
{
    FILE *f = fopen(g_statfile, "w");
    fputs(text, f);
    fclose(f);
}

#define TITLE "=== BB10 VoLTE Connection Statistics ===\n"
#define RULE "========================================\n"
#define STATS_TEXT(reset, drops, ok, failed, avg)                                                                   \
    TITLE "Last Reset           : " reset "\nTotal Connection Drops: " drops "\nSuccessful Reconnects : " ok       \
          "\nFailed Reconnects     : " failed "\nAvg Recovery Time     : " avg " sec\n" RULE

static void at(long sec, long nsec)
{
    g_mono.tv_sec = sec;
    g_mono.tv_nsec = nsec;
}

/* ====================================================================================== */
static void t_reset(void)
{
    g_stats.total_drops = 5;
    g_stats.successful_reconnects = 4;
    g_stats.failed_reconnects = 3;
    g_stats.total_recovery_time_sec = 12.5;
    g_stats.drop_time.tv_sec = 9;
    g_stats.drop_time.tv_nsec = 9;
    g_drop_pending = 1;
    g_now = 86400 + 3661; /* 1970-01-02 01:01:01 UTC */
    ims_stats_reset();
    EXPECT_EVENTS("slog2 INFO [STATS] Connection statistics counters reset.", "log [BBE] STATS_RESET");
    CHECK_INT("drops", g_stats.total_drops, 0);
    CHECK_INT("ok", g_stats.successful_reconnects, 0);
    CHECK_INT("failed", g_stats.failed_reconnects, 0);
    CHECK_INT("total recovery", (long)g_stats.total_recovery_time_sec, 0);
    CHECK_INT("drop sec", g_stats.drop_time.tv_sec, 0);
    CHECK_INT("drop nsec", g_stats.drop_time.tv_nsec, 0);
    CHECK_INT("reset time", g_stats.last_reset_time, 86400 + 3661);
    CHECK_INT("pending flag is not touched", g_drop_pending, 1);
    CHECK_STR("no file is written", stats_file(), NULL);
}

static void t_initial_state(void)
{
    CHECK_INT("drops", g_stats.total_drops, 0);
    CHECK_INT("pending", g_drop_pending, 0);
    CHECK_INT("reset time", g_stats.last_reset_time, 0);
}

/* ---- ims_stats_export_to_file ---- */
static void t_export_text(void)
{
    g_stats.last_reset_time = 86400 + 3661;
    g_stats.total_drops = 3;
    g_stats.successful_reconnects = 2;
    g_stats.failed_reconnects = 1;
    g_stats.total_recovery_time_sec = 5.0;
    ims_stats_export_to_file();
    CHECK_STR("file", stats_file(), STATS_TEXT("1970-01-02 01:01:01", "3", "2", "1", "2.50"));
    EXPECT_NO_EVENTS();
}

static void t_export_zeros(void)
{
    ims_stats_export_to_file();
    CHECK_STR("file", stats_file(), STATS_TEXT("1970-01-01 00:00:00", "0", "0", "0", "0.00"));
}

static void t_export_no_reconnects_ignores_total(void)
{
    g_stats.total_drops = 4;
    g_stats.total_recovery_time_sec = 99.0;
    ims_stats_export_to_file();
    CHECK_STR("file", stats_file(), STATS_TEXT("1970-01-01 00:00:00", "4", "0", "0", "0.00"));
}

static void t_export_rounding(void)
{
    g_stats.successful_reconnects = 3;
    g_stats.total_recovery_time_sec = 10.0;
    ims_stats_export_to_file();
    CHECK_STR("file", stats_file(), STATS_TEXT("1970-01-01 00:00:00", "0", "3", "0", "3.33"));
}

static void t_export_large_counters(void)
{
    g_stats.total_drops = 4294967295u;
    g_stats.successful_reconnects = 1;
    g_stats.failed_reconnects = 123456;
    g_stats.total_recovery_time_sec = 1234.5;
    g_stats.last_reset_time = 951782399; /* 2000-02-28 23:59:59 UTC */
    ims_stats_export_to_file();
    CHECK_STR("file", stats_file(), STATS_TEXT("2000-02-28 23:59:59", "4294967295", "1", "123456", "1234.50"));
}

static void t_export_no_local_time(void)
{
    g_localtime_null = 1;
    g_stats.total_drops = 1;
    ims_stats_export_to_file();
    CHECK_STR("file", stats_file(), STATS_TEXT("N/A", "1", "0", "0", "0.00"));
}

static void t_export_replaces_old_file(void)
{
    char old[1200];
    memset(old, 'x', sizeof(old) - 1);
    old[sizeof(old) - 1] = '\0';
    put_stats_file(old);
    ims_stats_export_to_file();
    CHECK_STR("file", stats_file(), STATS_TEXT("1970-01-01 00:00:00", "0", "0", "0", "0.00"));
}

static void t_export_cannot_open(void)
{
    g_open_write_fails = 1;
    ims_stats_export_to_file();
    EXPECT_EVENTS("verbose Failed to open stats file for writing: /var/run/bb10_volte_stats.txt");
    CHECK_STR("no file", stats_file(), NULL);
}

/* ---- ims_stats_on_drop ---- */
static void t_drop(void)
{
    at(100, 500000000);
    g_now = 7200;
    ims_stats_reset();
    g_nev = 0;
    ims_stats_on_drop();
    CHECK_INT("pending", g_drop_pending, 1);
    CHECK_INT("drops", g_stats.total_drops, 1);
    CHECK_INT("drop sec", g_stats.drop_time.tv_sec, 100);
    CHECK_INT("drop nsec", g_stats.drop_time.tv_nsec, 500000000);
    CHECK_STR("file", stats_file(), STATS_TEXT("1970-01-01 02:00:00", "1", "0", "0", "0.00"));
    EXPECT_NO_EVENTS();
}

static void t_drop_twice(void)
{
    at(100, 500000000);
    ims_stats_on_drop();
    at(250, 1);
    ims_stats_on_drop();
    CHECK_INT("drops", g_stats.total_drops, 2);
    CHECK_INT("drop sec", g_stats.drop_time.tv_sec, 250);
    CHECK_INT("drop nsec", g_stats.drop_time.tv_nsec, 1);
    CHECK_STR("file", stats_file(), STATS_TEXT("1970-01-01 00:00:00", "2", "0", "0", "0.00"));
}

static void t_drop_unwritable_file(void)
{
    g_open_write_fails = 1;
    at(5, 0);
    ims_stats_on_drop();
    CHECK_INT("pending", g_drop_pending, 1);
    CHECK_INT("drops", g_stats.total_drops, 1);
    EXPECT_EVENTS("verbose Failed to open stats file for writing: /var/run/bb10_volte_stats.txt");
}

/* ---- ims_stats_on_success ---- */
static void t_success(void)
{
    at(100, 500000000);
    ims_stats_on_drop();
    at(103, 250000000);
    ims_stats_on_success();
    EXPECT_EVENTS("slog2 INFO [STATS] IMS Restored in 2.75s | Drops: 1 | Reconnects: 1 | Failed: 0 | Avg Recovery: 2.75s",
                  "log [BBE] STATS_OK: last=2.75s avg=2.75s drops=1");
    CHECK_INT("pending", g_drop_pending, 0);
    CHECK_INT("ok", g_stats.successful_reconnects, 1);
    CHECK_INT("total x100", (long)(g_stats.total_recovery_time_sec * 100 + 0.5), 275);
    CHECK_STR("file", stats_file(), STATS_TEXT("1970-01-01 00:00:00", "1", "1", "0", "2.75"));
}

static void t_success_average(void)
{
    at(100, 500000000);
    ims_stats_on_drop();
    at(103, 250000000);
    ims_stats_on_success();
    EXPECT_EVENTS("slog2 INFO [STATS] IMS Restored in 2.75s | Drops: 1 | Reconnects: 1 | Failed: 0 | Avg Recovery: 2.75s",
                  "log [BBE] STATS_OK: last=2.75s avg=2.75s drops=1");
    at(200, 0);
    ims_stats_on_drop();
    at(201, 250000000);
    ims_stats_on_success();
    EXPECT_EVENTS("slog2 INFO [STATS] IMS Restored in 1.25s | Drops: 2 | Reconnects: 2 | Failed: 0 | Avg Recovery: 2.00s",
                  "log [BBE] STATS_OK: last=1.25s avg=2.00s drops=2");
    CHECK_STR("file", stats_file(), STATS_TEXT("1970-01-01 00:00:00", "2", "2", "0", "2.00"));
}

static void t_success_nanosecond_borrow(void)
{
    at(100, 900000000);
    ims_stats_on_drop();
    at(101, 100000000);
    ims_stats_on_success();
    EXPECT_EVENTS("slog2 INFO [STATS] IMS Restored in 0.20s | Drops: 1 | Reconnects: 1 | Failed: 0 | Avg Recovery: 0.20s",
                  "log [BBE] STATS_OK: last=0.20s avg=0.20s drops=1");
}

static void t_success_after_failure(void)
{
    at(10, 0);
    ims_stats_on_drop();
    ims_stats_on_failure();
    ims_stats_on_failure();
    at(14, 0);
    ims_stats_on_success();
    EXPECT_EVENTS("slog2 WARNING [STATS] IMS Reconnect Failed | Drops: 1 | Reconnects: 0 | Failed: 1",
                  "slog2 WARNING [STATS] IMS Reconnect Failed | Drops: 1 | Reconnects: 0 | Failed: 2",
                  "slog2 INFO [STATS] IMS Restored in 4.00s | Drops: 1 | Reconnects: 1 | Failed: 2 | Avg Recovery: 4.00s",
                  "log [BBE] STATS_OK: last=4.00s avg=4.00s drops=1");
    CHECK_STR("file", stats_file(), STATS_TEXT("1970-01-01 00:00:00", "1", "1", "2", "4.00"));
}

static void t_success_without_drop(void)
{
    /* No drop time (as after a reset): the reconnect counts with no recovery time. */
    at(5000, 0);
    g_drop_pending = 1;
    ims_stats_on_success();
    EXPECT_EVENTS("slog2 INFO [STATS] IMS Restored in 0.00s | Drops: 0 | Reconnects: 1 | Failed: 0 | Avg Recovery: 0.00s",
                  "log [BBE] STATS_OK: last=0.00s avg=0.00s drops=0");
    CHECK_INT("pending", g_drop_pending, 0);
    CHECK_INT("ok", g_stats.successful_reconnects, 1);
    CHECK_INT("no recovery time", g_stats.total_recovery_time_sec == 0, 1);
}

static void t_success_unwritable_file(void)
{
    at(1, 0);
    ims_stats_on_drop();
    g_open_write_fails = 1;
    at(2, 0);
    ims_stats_on_success();
    EXPECT_EVENTS("slog2 INFO [STATS] IMS Restored in 1.00s | Drops: 1 | Reconnects: 1 | Failed: 0 | Avg Recovery: 1.00s",
                  "log [BBE] STATS_OK: last=1.00s avg=1.00s drops=1",
                  "verbose Failed to open stats file for writing: /var/run/bb10_volte_stats.txt");
}

/* ---- ims_stats_on_failure ---- */
static void t_failure(void)
{
    g_drop_pending = 1;
    g_stats.total_drops = 1;
    ims_stats_on_failure();
    EXPECT_EVENTS("slog2 WARNING [STATS] IMS Reconnect Failed | Drops: 1 | Reconnects: 0 | Failed: 1");
    CHECK_INT("failed", g_stats.failed_reconnects, 1);
    CHECK_INT("pending stays", g_drop_pending, 1);
    CHECK_STR("file", stats_file(), STATS_TEXT("1970-01-01 00:00:00", "1", "0", "1", "0.00"));
}

static void t_failure_alone(void)
{
    ims_stats_on_failure();
    ims_stats_on_failure();
    ims_stats_on_failure();
    CHECK_INT("failed", g_stats.failed_reconnects, 3);
    CHECK_INT("drops", g_stats.total_drops, 0);
    CHECK_INT("pending", g_drop_pending, 0);
    CHECK_STR("file", stats_file(), STATS_TEXT("1970-01-01 00:00:00", "0", "0", "3", "0.00"));
}

/* ---- ims_stats_print_cli ---- */
static void t_print_cli_file(void)
{
    g_now = 86400 + 3661;
    ims_stats_reset();
    at(10, 0);
    ims_stats_on_drop();
    at(12, 500000000);
    ims_stats_on_success();
    g_nev = 0;
    cap_begin();
    ims_stats_print_cli();
    CHECK_STR("stdout", cap_end(), STATS_TEXT("1970-01-02 01:01:01", "1", "1", "0", "2.50"));
    EXPECT_NO_EVENTS();
}

static void t_print_cli_no_file(void)
{
    cap_begin();
    ims_stats_print_cli();
    CHECK_STR("stdout", cap_end(), "No active statistics file found at /var/run/bb10_volte_stats.txt\n");
}

static void t_print_cli_prints_file_as_is(void)
{
    put_stats_file("anything\nat all\n");
    cap_begin();
    ims_stats_print_cli();
    CHECK_STR("stdout", cap_end(), "anything\nat all\n");
}

static void t_print_cli_empty_file(void)
{
    put_stats_file("");
    cap_begin();
    ims_stats_print_cli();
    CHECK_STR("stdout", cap_end(), "");
}

static void t_print_cli_does_not_write(void)
{
    g_stats.total_drops = 9;
    cap_begin();
    ims_stats_print_cli();
    cap_end();
    CHECK_STR("file stays absent", stats_file(), NULL);
}

/* ---- A whole sequence ---- */
static void t_sequence(void)
{
    g_now = 3600;
    ims_stats_reset();
    at(100, 0);
    ims_stats_on_drop();
    ims_stats_on_failure();
    at(160, 0);
    ims_stats_on_drop();
    at(161, 500000000);
    ims_stats_on_success();
    at(300, 0);
    ims_stats_on_drop();
    at(303, 0);
    ims_stats_on_success();
    CHECK_INT("drops", g_stats.total_drops, 3);
    CHECK_INT("ok", g_stats.successful_reconnects, 2);
    CHECK_INT("failed", g_stats.failed_reconnects, 1);
    CHECK_STR("file", stats_file(), STATS_TEXT("1970-01-01 01:00:00", "3", "2", "1", "2.25"));
}

/* Every scenario starts without a stats file. */
#define RUN_FRESH(fn) (unlink(g_statfile), run(#fn, fn))

int main(void)
{
    char dir[] = "/tmp/daemon-stats-XXXXXX";
    char cmd[400];
    if (!mkdtemp(dir))
        return 2;
    snprintf(g_statfile, sizeof(g_statfile), "%s/stats.txt", dir);

    RUN_FRESH(t_initial_state);
    RUN_FRESH(t_reset);
    RUN_FRESH(t_export_text);
    RUN_FRESH(t_export_zeros);
    RUN_FRESH(t_export_no_reconnects_ignores_total);
    RUN_FRESH(t_export_rounding);
    RUN_FRESH(t_export_large_counters);
    RUN_FRESH(t_export_no_local_time);
    RUN_FRESH(t_export_replaces_old_file);
    RUN_FRESH(t_export_cannot_open);
    RUN_FRESH(t_drop);
    RUN_FRESH(t_drop_twice);
    RUN_FRESH(t_drop_unwritable_file);
    RUN_FRESH(t_success);
    RUN_FRESH(t_success_average);
    RUN_FRESH(t_success_nanosecond_borrow);
    RUN_FRESH(t_success_after_failure);
    RUN_FRESH(t_success_without_drop);
    RUN_FRESH(t_success_unwritable_file);
    RUN_FRESH(t_failure);
    RUN_FRESH(t_failure_alone);
    RUN_FRESH(t_print_cli_file);
    RUN_FRESH(t_print_cli_no_file);
    RUN_FRESH(t_print_cli_prints_file_as_is);
    RUN_FRESH(t_print_cli_empty_file);
    RUN_FRESH(t_print_cli_does_not_write);
    RUN_FRESH(t_sequence);

    snprintf(cmd, sizeof(cmd), "rm -rf %s", dir);
    if (system(cmd) != 0)
        fprintf(stderr, "could not remove %s\n", dir);
    printf("%d of %d scenarios failed\n", g_failed, g_run);
    if (!g_failed)
        printf("daemon_stats: all ok\n");
    return g_failed ? 1 : 0;
}
