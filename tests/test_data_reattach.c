/* Run with `make test`. Builds data_reattach.c against a fake phone and clock. */
#include <assert.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* The real header needs QNX's slog2. */
#define PLATFORM_LOG_H
#define LOG_VERBOSE(...) ((void)0)
void log_msg(const char *fmt, ...);

static time_t g_now = 100000;
static int fake_clock(struct timespec *ts)
{
    ts->tv_sec = g_now;
    ts->tv_nsec = 0;
    return 0;
}
static volatile int g_knob = 1;
static int fake_access(const char *path)
{
    return g_knob && strcmp(path, "/data/data-reattach") == 0 ? 0 : -1;
}
#define clock_gettime(id, ts) fake_clock(ts)
#define sleep(seconds) ((void)(g_now += (seconds)))
#define access(path, mode) fake_access(path)

#include "../src/data_reattach.c"
#include "../src/switches.c"
#include "../src/radio_power.c"

/* switch_set() and the radio-off marker write files; neither matters here. */
int write_file(const char *path, const char *content, mode_t mode)
{
    (void)path;
    (void)content;
    (void)mode;
    return -1;
}

#undef clock_gettime
#undef sleep
#undef access

volatile int g_lte_monitor_running = 1;
volatile sig_atomic_t g_stop_requested = 0;
volatile sig_atomic_t g_restart_requested = 0;
char g_data_path[512] = "/data";

/* The Classic during the 2026-11-28 outage, but with msm0 up: everything else read normal. */
static volatile int g_up = 1, g_radio = 1, g_lte = 1, g_data = 1, g_idle = 1, g_active = 0, g_wifi = 0;
static unsigned long g_service = 0x0020040aUL;
static int g_off_delay;   /* seconds the radio takes to report OFF */
static time_t g_off_at;
static int g_reads;
static char g_writes[64]; /* radio power states written during one check */
static char g_log[8192];

int pps_attr_contains(const char *pps_path, const char *attr_name, const char *expected_val)
{
    g_reads++;
    if (strcmp(attr_name, "power_status") == 0)
        return strcmp(expected_val, "OFF") == 0 ? !g_radio && g_now >= g_off_at : g_radio;
    if (strcmp(attr_name, "network_technology") == 0)
        return g_lte;
    if (strcmp(attr_name, "data_service_mode") == 0)
        return g_data;
    if (strcmp(attr_name, "phone_state") == 0)
        return g_idle;
    if (strcmp(attr_name, "phone_active") == 0)
        return g_active;
    if (strcmp(attr_name, "default_interface") == 0)
        return g_wifi;
    assert(!"unexpected attribute");
    return 0;
}

/* The internet APN on msm1, as on the Classic with ims on msm0. */
int data_inet_iface(char *name, size_t name_n, char *text, size_t text_n)
{
    g_reads++;
    snprintf(name, name_n, "msm1");
    snprintf(text, text_n, "@msm1\nconnected:b:true\nip_ok::%s\ntype::cellular\n", g_up ? "yes" : "no");
    return 1;
}

int read_file(const char *path, char *buf, size_t max_len)
{
    g_reads++;
    assert(strcmp(path, PPS_RADIO_PATH) == 0);
    return snprintf(buf, max_len, "@status_public\n[n]network_service:n:%lu\npower_status::%s\n",
                    g_service, g_radio ? "ON" : "OFF");
}

/* Only radio_power_set() appends, to the radio control object. */
int append_file(const char *path, const char *content)
{
    const char *state = strstr(content, "\"OFF\"") ? "OFF" : "ON";
    assert(strcmp(path, PPS_RADIO_CONTROL_PATH) == 0);
    strcat(g_writes, state);
    strcat(g_writes, " ");
    g_radio = strcmp(state, "ON") == 0;
    g_off_at = g_now + g_off_delay;
    return 0;
}

void log_msg(const char *fmt, ...)
{
    size_t n = strlen(g_log);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_log + n, sizeof(g_log) - n, fmt, ap);
    va_end(ap);
    strncat(g_log, "\n", sizeof(g_log) - strlen(g_log) - 1);
}

static time_t g_mark;

/* Runs the monitor loop's check every 5 s for up to max seconds, until it cycles the radio, and
   checks the cycle wrote OFF then ON, once each. Returns the seconds from g_mark to the cycle,
   or -1; g_mark then moves to the end of the cycle. */
static long next_cycle(int max)
{
    for (time_t end = g_now + max; g_now < end; g_now += 5)
    {
        time_t start = g_now;
        g_writes[0] = '\0';
        data_reattach_check();
        if (g_writes[0])
        {
            assert(strcmp(g_writes, "OFF ON ") == 0);
            long gap = (long)(start - g_mark);
            g_mark = g_now;
            g_now += 5;
            return gap;
        }
    }
    return -1;
}

/* msm0 back for a minute, which starts the back-off over, then down again from g_mark. */
static void recover(void)
{
    g_up = 1;
    assert(next_cycle(65) == -1);
    g_up = 0;
    g_mark = g_now;
}

int main(void)
{
    g_mark = g_now;

    /* All well: one PPS read per check. */
    g_reads = 0;
    assert(next_cycle(60) == -1);
    assert(g_reads == 12);
    assert(strstr(g_log, "DATA_REATTACH: internet up"));

    /* The outage 60 s after the daemon started: the hold is over at 90 s, but the first cycle
       waits for the 5 minute boot grace. */
    g_up = 0;
    assert(next_cycle(600) == 300);
    assert(strstr(g_log, "boot grace"));
    assert(strstr(g_log, "cycling the radio, attempt 1 (network_service 0x0020040a)"));

    /* Still down: logged after a minute, then cycles 2 min, 5 min and 5 min after each cycle
       ends. */
    g_log[0] = '\0';
    assert(next_cycle(600) == 120);
    assert(strstr(g_log, "still down 60s after the cycle"));
    assert(next_cycle(600) == 300);
    assert(next_cycle(600) == 300);
    assert(next_cycle(600) == 300);

    /* Back for under a minute is not enough to start the back-off over. */
    g_log[0] = '\0';
    g_up = 1;
    assert(next_cycle(55) == -1);
    assert(strstr(g_log, "recovered after 5s"));
    g_up = 0;
    assert(next_cycle(600) == 300);

    /* Back for a minute: the next outage gets its first cycle right after the 30 s hold. */
    g_log[0] = '\0';
    recover();
    assert(strstr(g_log, "back-off reset"));
    assert(next_cycle(600) == 30);

    /* Each gate held for 10 minutes: no cycle. Failing once 20 s into the hold: the cycle comes
       30 s after it, not 10. g_up is msm0 coming back for one check. */
    struct
    {
        volatile int *flag;
        int bad;
    } gates[] = {
        {&g_knob, 0},     /* knob off */
        {&g_radio, 0},    /* radio off, airplane mode */
        {&g_lte, 0},      /* no LTE */
        {&g_data, 0},     /* mobile data switched off */
        {&g_active, 1},   /* call active */
        {&g_idle, 0},     /* ringing */
        {&g_up, 1},       /* msm0 back */
        {&g_stop_requested, 1},
        {&g_restart_requested, 1},
        {&g_lte_monitor_running, 0},
    };
    for (size_t i = 0; i < sizeof(gates) / sizeof(gates[0]); i++)
    {
        int good = *gates[i].flag;
        recover();
        *gates[i].flag = gates[i].bad;
        assert(next_cycle(600) == -1);
        *gates[i].flag = good;
        g_mark = g_now;
        assert(next_cycle(20) == -1);
        *gates[i].flag = gates[i].bad;
        assert(next_cycle(5) == -1);
        *gates[i].flag = good;
        g_mark = g_now;
        assert(next_cycle(600) == 30);
    }

    /* Limited service, no DATA_LTE (0x1000401, seen on TBayTel): no coverage, so no cycle. */
    recover();
    g_service = 0x01000401UL;
    assert(next_cycle(600) == -1);
    g_service = 0x0020040aUL;
    g_mark = g_now;
    assert(next_cycle(600) == 30);

    /* The IMS voice bit (0x2000000) says nothing about data: set, msm0 down still cycles. */
    recover();
    g_service = 0x0220040aUL;
    assert(next_cycle(600) == 30);
    g_service = 0x0020040aUL;

    /* Wi-Fi as the default doesn't stop it: the cellular side is still broken. Only logged. */
    recover();
    g_wifi = 1;
    g_log[0] = '\0';
    assert(next_cycle(600) == 30);
    assert(strstr(g_log, "attempt 1 (network_service 0x0020040a, Wi-Fi is the default)"));
    g_wifi = 0;

    /* A radio that takes 10 s to report OFF: ON waits for it, and the back-off counts from the
       end of the cycle. */
    recover();
    time_t outage = g_mark;
    g_off_delay = 10;
    assert(next_cycle(600) == 30);
    assert(g_mark == outage + 41); /* 10 s to OFF, 1 s for ON to show */
    assert(next_cycle(600) == 120);

    /* One that never reports OFF: ON still goes out, after 30 s. */
    recover();
    outage = g_mark;
    g_off_delay = 1000;
    assert(next_cycle(600) == 30);
    assert(g_mark == outage + 61);
    g_off_delay = 0;

    /* msm0 never up since the daemon started (no data plan, wrong APN): never a cycle. */
    reattach_in_t down = {.knob = 1, .radio_on = 1, .lte = 1, .service = 0x0020040aUL,
                          .data_on = 1, .phone_idle = 1};
    reattach_state_t fresh;
    memset(&fresh, 0, sizeof(fresh));
    for (time_t t = 1000; t < 3000; t += 5)
        assert(data_reattach_decide(&down, &fresh, t) == REATTACH_NONE);

    /* The same on its own after msm0 was up: the knob off stops it, on it cycles. */
    reattach_in_t up = {.knob = 1, .inet_up = 1};
    assert(data_reattach_decide(&up, &fresh, 3000) == REATTACH_NONE);
    down.knob = 0;
    for (time_t t = 3005; t < 4000; t += 5)
        assert(data_reattach_decide(&down, &fresh, t) == REATTACH_NONE);
    down.knob = 1;
    assert(data_reattach_decide(&down, &fresh, 4000) == REATTACH_NONE);
    assert(data_reattach_decide(&down, &fresh, 4030) == REATTACH_CYCLE_RADIO);

    puts("data reattach tests passed");
    return 0;
}
