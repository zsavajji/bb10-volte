/* Run with `make test`. Builds ims_registration.c against a fake phone and clock. */
#include <assert.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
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
#define clock_gettime(id, ts) fake_clock(ts)
#define sleep(seconds) 0

#include "../src/ims_registration.c"
#include "../src/radio_power.c"

#undef clock_gettime
#undef sleep

/* Run from ims_registration_wait(); their own tests cover them. */
void data_dns_check(void) {}
void data_reattach_check(void) {}

volatile int g_lte_monitor_running = 1;
volatile sig_atomic_t g_stop_requested = 0;
volatile sig_atomic_t g_restart_requested = 0;
radio_state_t g_radio_state = {1, 1, 1};
int g_drop_pending = 0;
int g_wifi_calling = 0;

static int g_connected;
static int g_radio_off;
static int g_no_lte;
static int g_power_writes;

void log_msg(const char *fmt, ...)
{
    (void)fmt;
}

int pps_attr_contains(const char *pps_path, const char *attr_name, const char *expected_val)
{
    (void)pps_path;
    if (strcmp(attr_name, "power_status") == 0)
        return strcmp(expected_val, "OFF") == 0 ? g_radio_off : !g_radio_off;
    if (strcmp(attr_name, "network_technology") == 0)
        return !g_no_lte;
    return 1; /* IMS and the phone both read idle. */
}

int append_file(const char *path, const char *content)
{
    (void)path;
    g_power_writes++;
    g_radio_off = strstr(content, "OFF") != NULL;
    return 0;
}

char g_data_path[512] = "/nonexistent";
int write_file(const char *path, const char *content, mode_t mode)
{
    (void)path;
    (void)content;
    (void)mode;
    return -1;
}

int read_file(const char *path, char *buf, size_t max_len)
{
    (void)path;
    (void)buf;
    (void)max_len;
    return -1;
}

int ims_status_registered(void) { return g_connected; }
int daemon_indicator_icon_state(char *buf) { (void)buf; return 0; }
int find_pid_by_name(const char *name, int strict) { (void)name; (void)strict; return 1; }
int ims_ipsec_sa_count(void) { return 0; }
int radio_state_ready(const radio_state_t *st) { (void)st; return 1; }
radio_state_t radio_state_read(void) { return g_radio_state; }
int radio_state_emergency_only(void) { return 0; }
/* The app's "VoLTE off" arrives through the busy poll after g_off_after polls (-1: never). */
static int g_voice_off, g_off_after = -1, g_busy_polls, g_starts;
/* "Restart IMS" or a carrier list download from the app, same way (-1: never). */
static int g_restart_after = -1, g_restart_polls;
/* A SIGTERM from start.sh, inside ims_service_stop or after g_stop_after polls (-1: never). */
static int g_stop_in_stop_ims, g_stop_after = -1, g_stop_polls;
/* ims_service_stop() could not stop ims_rrm and asked for the daemon to start over. */
static int g_restart_in_stop_ims;
int dial_state_voice_off(void) { return g_voice_off; }
void app_requests_poll_busy(void)
{
    if (g_off_after >= 0 && ++g_busy_polls > g_off_after)
        g_voice_off = 1;
    if (g_restart_after >= 0 && ++g_restart_polls > g_restart_after)
        g_restart_requested = 1;
    if (g_stop_after >= 0 && ++g_stop_polls > g_stop_after)
        g_stop_requested = 1;
}
static int g_stops;
void ims_service_stop(void)
{
    g_stops++;
    if (g_stop_in_stop_ims)
        g_stop_requested = 1;
    if (g_restart_in_stop_ims)
        g_restart_requested = 1;
}
void ims_service_start(void) { g_starts++; }
void ims_service_allow_provisioning(void) {}
void ims_routes_delete_stale(void) {}
void ims_routes_add_missing(void) {}
void ims_snapshot_poll(void) {}
void ims_routes_log_pdn_prefixes(void) {}
int ims_routes_tunnel_up(void) { return 0; }
int run_cmd_capture(const char *cmd, char *out, size_t max_len) { (void)cmd; (void)out; (void)max_len; return -1; }
void ims_stats_on_drop(void) {}
void ims_stats_on_success(void) {}
void ims_stats_on_failure(void) {}
static int g_alias_result, g_alias_checks, g_reloads;
int wifi_alias_repair(void) { g_alias_checks++; return g_alias_result; }
static int g_alias_raises;
int wifi_alias_raise(void) { g_alias_raises++; return 0; }
int carrier_publish_reload(void) { g_reloads++; return 1; }

/* Moves past the 30 minute spacing, so only the one-per-failure limit can stop a reset. */
static int reset_later(void)
{
    g_now += RADIO_RESET_MIN_INTERVAL_SEC + 1;
    g_power_writes = 0;
    reset_radio_if_stalled();
    return g_power_writes;
}

static void connect_ims(void)
{
    int was_ready = 0;
    g_connected = 1;
    ims_registration_check_health(&was_ready);
    assert(was_ready == 1);
    g_connected = 0;
}

/* Makes a radio reset eligible, so only the loop's own checks can keep it from happening. */
static void arm_reset(void)
{
    connect_ims();
    g_connected = 0;
    g_now += RADIO_RESET_MIN_INTERVAL_SEC + 1;
    g_power_writes = 0;
    g_radio_off = 0;
}

int main(void)
{
    ims_registration_set_idle_hook(app_requests_poll_busy);

    /* A refused IMS bearer: one cycle (off, on), then none however long it fails. */
    assert(reset_later() == 2);
    assert(reset_later() == 0);
    assert(reset_later() == 0);

    /* Connecting makes the next failure eligible again. */
    connect_ims();
    assert(reset_later() == 2);
    assert(reset_later() == 0);

    /* The 30 minute spacing still applies after connecting. */
    connect_ims();
    assert(reset_later() == 2);
    connect_ims();
    g_power_writes = 0;
    reset_radio_if_stalled();
    assert(g_power_writes == 0);

    /* A radio that's already off stays off, and that doesn't use up the reset. */
    g_radio_off = 1;
    assert(reset_later() == 0);
    assert(g_radio_off == 1);
    g_radio_off = 0;
    assert(reset_later() == 2);

    /* No LTE service (TBayTel: carrier_mgr reinstalled the modem config): IMS reads idle, but a
       reset can't bring the network back, and the reset stays available for when it returns. */
    connect_ims();
    g_no_lte = 1;
    assert(reset_later() == 0);
    g_no_lte = 0;
    assert(reset_later() == 2);

    /* VoLTE off from the app while a reconnect is waiting: the loop answers it and stops,
       without starting ims_rrm again (seen on Telekom DE, 2.42: the app could not apply it). */
    arm_reset();
    g_off_after = 3;
    g_starts = 0;
    assert(ims_registration_reconnect() == 0);
    assert(g_voice_off == 1);
    assert(g_starts == 1);
    assert(g_power_writes == 0);
    g_voice_off = 0;
    g_off_after = -1;

    /* A restart request from the app while a reconnect is waiting: both the registration wait
       and the backoff end, and ims_rrm is not started a second time. */
    arm_reset();
    g_restart_after = 3;
    g_starts = 0;
    assert(ims_registration_reconnect() == 0);
    assert(g_restart_requested == 1);
    assert(g_starts == 1);
    assert(g_power_writes == 0);
    g_restart_requested = 0;
    g_restart_after = -1;

    /* A stop signal (start.sh during an update) already pending: nothing starts, and a running
       ims_rrm is left alone for the next daemon. */
    arm_reset();
    g_stop_requested = 1;
    g_starts = 0;
    g_stops = 0;
    assert(ims_registration_reconnect() == 0);
    assert(g_stops == 0);
    assert(g_starts == 0);
    assert(g_power_writes == 0);
    g_stop_requested = 0;

    /* It arrives while ims_rrm is stopping: ims_rrm is not started afterwards. */
    arm_reset();
    g_stop_in_stop_ims = 1;
    g_starts = 0;
    assert(ims_registration_reconnect() == 0);
    assert(g_starts == 0);
    assert(g_power_writes == 0);
    g_stop_in_stop_ims = 0;
    g_stop_requested = 0;

    /* The stop itself failed and asked for a restart: no second ims_rrm next to the one still running. */
    arm_reset();
    g_restart_in_stop_ims = 1;
    g_starts = 0;
    assert(ims_registration_reconnect() == 0);
    assert(g_starts == 0);
    assert(g_power_writes == 0);
    g_restart_in_stop_ims = 0;
    g_restart_requested = 0;

    /* It arrives during the registration wait: no radio reset for a wait that was cut short. */
    arm_reset();
    g_stop_after = 3;
    g_stop_polls = 0;
    g_starts = 0;
    assert(ims_registration_reconnect() == 0);
    assert(g_stop_requested == 1);
    assert(g_starts == 1);
    assert(g_power_writes == 0);
    g_stop_after = -1;
    g_stop_requested = 0;

    /* Wi-Fi calling on: a running but unregistered ims_rrm is not restarted within WIFI_STUCK_SEC, since a
       restart ends the ePDG attempt (Passport, 2.51-7). With it off, the same outage restarts IMS after the grace. */
    int was_ready = 0;
    g_wifi_calling = 1;
    g_connected = 0;
    g_stops = g_starts = 0;
    for (int i = 0; i < WIFI_STUCK_SEC / IMS_DOWN_GRACE_SEC - 1; i++)
    {
        g_now += IMS_DOWN_GRACE_SEC;
        ims_registration_check_health(&was_ready);
    }
    assert(g_stops == 0 && g_starts == 0 && was_ready == 0);
    g_wifi_calling = 0;
    g_now += IMS_DOWN_GRACE_SEC;
    ims_registration_check_health(&was_ready);
    g_now += IMS_DOWN_GRACE_SEC;
    ims_registration_check_health(&was_ready);
    assert(g_starts > 0);

    /* Wi-Fi calling on and unregistered: the alias is checked once a minute, and only a repair
       restarts IMS and reloads the carrier config, since cellular-control won't retry its bind. */
    was_ready = 0;
    g_wifi_calling = 1;
    g_now += ALIAS_CHECK_INTERVAL_SEC;
    g_alias_result = 0;
    g_alias_checks = g_stops = g_starts = g_reloads = 0;
    ims_registration_check_health(&was_ready);
    assert(g_alias_checks == 1 && g_stops == 0 && g_starts == 0 && g_reloads == 0);
    g_now += ALIAS_CHECK_INTERVAL_SEC - 1;
    ims_registration_check_health(&was_ready);
    assert(g_alias_checks == 1);
    g_now += 1;
    g_alias_result = 1;
    ims_registration_check_health(&was_ready);
    /* the restart only raises the aliases after its reload, no second repair */
    assert(g_alias_checks == 2 && g_alias_raises == 1 && g_stops == 1 && g_starts == 1 && g_reloads == 1);
    g_wifi_calling = 0;
    g_alias_result = 0;

    puts("radio reset tests passed");
    return 0;
}
