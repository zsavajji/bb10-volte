/* Host test for ims_snapshot.c: when a log snapshot is taken around ePDG tunnel changes and failed calls. */
#include <assert.h>
#include <sys/stat.h>
#include <unistd.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static time_t g_now = 1000;
#define PLATFORM_CLOCK_H
#define PLATFORM_LOG_H
#define PLATFORM_PPS_H
int pps_attr_contains(const char *pps_path, const char *attr_name, const char *expected_val);
static time_t monotonic_sec(void) { return g_now; }
static void log_msg(const char *fmt, ...) { (void)fmt; }

#include "../src/ims_snapshot.c"

char g_data_path[512] = "/data dir";
int g_wifi_calling = 1;
volatile int g_lte_monitor_running = 1;
static int g_up, g_registered, g_lte = 1;
static char g_taken[256]; /* the reasons, in order */

int ims_routes_tunnel_up(void) { return g_up; }
int pps_attr_contains(const char *pps_path, const char *attr_name, const char *expected_val)
{
    assert(strcmp(pps_path, PPS_RADIO_PATH) == 0 && strcmp(attr_name, "network_technology") == 0 && strcmp(expected_val, "lte") == 0);
    return g_lte;
}
int ims_status_registered(void) { return g_registered; }
int run_cmd_spawn(char *const argv[], const char *log_path)
{
    char want[600];
    snprintf(want, sizeof(want), "cat \"%s/volte-debug.sh\" | sh -s snap ", g_data_path);
    const char *reason = strstr(argv[2], want);
    assert(reason && !log_path && !argv[3]);
    strcat(g_taken, strrchr(argv[2], ' ') + 1);
    strcat(g_taken, ";");
    return 0;
}

/* One poll per second for secs, then the reasons since the last call. */
static void after(int secs, const char *want)
{
    g_taken[0] = '\0';
    for (int i = 0; i < secs; i++, g_now++)
        ims_snapshot_poll();
    if (strcmp(g_taken, want) != 0)
    {
        printf("got [%s], want [%s]\n", g_taken, want);
        assert(0);
    }
}

/* Registered for up seconds, then not: is the drop kept? */
static void dropped_after(int up, const char *want)
{
    g_taken[0] = '\0';
    ims_snapshot_registered(1);
    g_now += up;
    ims_snapshot_registered(0);
    assert(strcmp(g_taken, want) == 0);
    g_now += 2;
}

static void check_drops(void)
{
    ims_snapshot_registered(0); /* daemon start, not registered yet */
    assert(g_taken[0] == '\0');
    dropped_after(2990, "ims-dropped;"); /* Koodo's refused renewal */
    dropped_after(599, "");
    ims_snapshot_registered(0); /* still down: the old registration does not count */
    assert(g_taken[0] == '\0');
    g_lte = 0;
    dropped_after(2990, ""); /* LTE went away: the reason is known */
    g_lte = 1;
    dropped_after(600, "ims-dropped;");
    g_taken[0] = '\0';
}

/* One call, ringing for secs; the states can come in one read or in several. */
static void call(int secs, int split, const char *want)
{
    if (split)
    {
        ims_snapshot_phone("@status\nphone_active:b:true\nphone_state::incoming\n");
        g_now += secs;
        ims_snapshot_phone("@status\nphone_state::idle\n");
    }
    else
        ims_snapshot_phone("@status\nphone_state::incoming\n@status\nphone_active:b:false\nphone_state::idle\n");
    after(3, "");
    after(1, want);
}

static void check_calls(void)
{
    ims_snapshot_phone("@status\nphone_active:b:false\nphone_state::idle\n"); /* the first read: the whole object */
    after(10, "");
    call(0, 0, "short-call;");
    call(0, 1, ""); /* at most one per 2 minutes */
    g_now += 120;
    call(2, 1, "short-call;");
    g_now += 120;
    call(3, 1, ""); /* somebody hung up, or nobody answered */
    ims_snapshot_phone("");
    ims_snapshot_phone("@status\nphone_active:b:true\nphone_state::");
    ims_snapshot_phone("@status\nphone_state::active\n"); /* the time counts from the first state */
    g_now += 60;
    ims_snapshot_phone("@status\nphone_state::held\n");
    ims_snapshot_phone("@status\nphone_state::idle\n");
    after(10, "");
}

int main(void)
{
    check_drops();
    check_calls();
    after(300, ""); /* no tunnel yet: nothing, registered or not */

    /* The Spark case: the first tunnel dies in a second, the second stays up and never registers. */
    g_up = 1;
    after(1, "");
    g_up = 0;
    after(4, "");
    g_up = 1;
    after(21, "tunnel-up;");
    after(25, "stalled-on-tunnel;");
    after(600, "");

    /* Back to LTE, registered after 30 s: no stall. */
    g_up = 0;
    after(21, "tunnel-down;");
    after(9, "");
    g_registered = 1;
    after(300, "");

    /* Comes and goes every minute: one snapshot per 2 minutes, and the stalls. */
    g_up = 1;
    after(60, "tunnel-up;");
    g_up = 0;
    after(60, "");
    g_up = 1;
    after(60, "tunnel-up;");
    g_registered = 0;
    g_up = 0;
    after(60, "stalled-after-tunnel;");

    /* Before a stop: with a tunnel always, without one only when the monitor sees IMS unregistered. */
    struct { int up, wifi, monitor, reg, want; } t[] = {
        {1, 0, 0, 1, 1}, {1, 1, 1, 0, 1}, {0, 1, 1, 0, 1}, {0, 1, 1, 1, 0}, {0, 1, 0, 0, 0}, {0, 0, 1, 0, 0},
    };
    for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); i++)
    {
        g_up = t[i].up, g_wifi_calling = t[i].wifi, g_lte_monitor_running = t[i].monitor, g_registered = t[i].reg;
        g_taken[0] = '\0';
        ims_snapshot_before_stop();
        assert(strcmp(g_taken, t[i].want ? "before-ims-stop;" : "") == 0);
    }

    /* The -slim package's data/low-log: nothing is taken, and again once it is gone. */
    g_up = 1;
    snprintf(g_data_path, sizeof(g_data_path), "build/low-log-test");
    mkdir(g_data_path, 0755);
    FILE *f = fopen("build/low-log-test/low-log", "w");
    assert(f && fclose(f) == 0);
    g_taken[0] = '\0';
    ims_snapshot_before_stop();
    assert(g_taken[0] == '\0');
    unlink("build/low-log-test/low-log");
    ims_snapshot_before_stop();
    assert(strcmp(g_taken, "before-ims-stop;") == 0);
    rmdir(g_data_path);
    printf("test_ims_snapshot: OK\n");
    return 0;
}
