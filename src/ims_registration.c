#include "ims_registration.h"
#include "platform_paths.h"
#include "wifi_alias.h"
#include "daemon_indicator.h"
#include "carrier_publish.h"
#include "daemon_stats.h"
#include "ims_service.h"
#include "ims_routes.h"
#include "data_reattach.h"
#include "data_dns.h"
#include "daemon_monitor.h"
#include "radio_state.h"
#include "platform_pps.h"
#include "app_requests.h"

#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#ifdef __QNXNTO__
#include <devctl.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/neutrino.h>
#include <sys/procfs.h>
#endif

#define INITIAL_BACKOFF_SEC 2
#define MAX_BACKOFF_SEC 64
#define MAX_RETRY_ATTEMPTS 6

#define IMS_CHECK_INTERVAL_SEC 10
#define IMS_DOWN_GRACE_SEC 60     /* Tolerated re-registration time before restarting IMS */
#define IMS_RETRY_INTERVAL_SEC 300 /* Wait after a reconnect sequence gives up */
#define REGISTER_WAIT_SEC 60
#define RADIO_RESET_MIN_INTERVAL_SEC 1800
#define IMS_RRM_JOIN_STUCK_SEC 5
#define ALIAS_CHECK_INTERVAL_SEC 60

static int g_radio_reset_spent = 0;

int wait_connected(void)
{
    for (int i = 0; i < REGISTER_WAIT_SEC / 2; i++)
    {
        add_missing_ims_routes();
        /* The monitor thread sits in this wait while IMS retries, which is exactly when mobile
           data has been detached and these two need to run. */
        mobile_dns_check();
        data_reattach_check();
        if (ims_connected_pps())
            return 1;
        if (g_stop_requested)
            return 0;
        volte_settings_poll_busy();
        /* The app asked for a restart, or VoLTE off: this wait is moot. */
        if (volte_settings_voice_off() || g_restart_requested)
            return 0;
        if (i % 5 == 0)
        {
            log_msg("[BBE] WAITING:%d", i * 2);
        }
        sleep(2);
    }
    return 0;
}

int run_berry_check(void)
{
    char icon_buf[4096];
    int desired = ims_connected_pps();
    int actual = (read_file(PPS_ICON, icon_buf, sizeof(icon_buf)) > 0) ? icon_state(icon_buf) : -1;
    printf("[BBE] VoLTE_connected=%d berry_state=%d\n", desired, actual);
    return (desired == actual) ? 0 : 1;
}

/* --- Reconnection Logic with Exponential Backoff --- */

static time_t monotonic_sec(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec;
}

void set_radio_power(const char *state)
{
    char cmd[96];
    snprintf(cmd, sizeof(cmd), "msg::power\nid::1\ndat:json:{\"state\":\"%s\"}\n", state);
    append_file(PPS_RADIO_CONTROL_PATH, cmd);
}

/* A connection rejected on 2G stays stalled after LTE returns, and restarting
 * ims_rrm can't clear it. Cycling the radio does, as airplane mode would.
 * A radio that's already off is left alone: IMS reads idle in airplane mode too,
 * and the cycle would turn the radio back on.
 * One reset per failure: a network refusing the IMS APN also leaves IMS idle, and
 * cycling the radio can't change that, so it would only cut service every 30 minutes.
 * No LTE service is not a stall either: IMS reads idle while the network is gone (a TBayTel
 * phone reset 11 s after carrier_mgr reinstalled the modem config and LTE dropped).
 * ponytail: a second stall before IMS ever connects waits for the next daemon start. */
static void reset_radio_if_stalled(void)
{
    static time_t last_reset = 0;
    time_t now = monotonic_sec();

    if (g_radio_reset_spent ||
        pps_check_attribute_contains(PPS_RADIO_PATH, "power_status", "OFF") ||
        !pps_check_attribute_contains(PPS_RADIO_PATH, "network_technology", "lte") ||
        !pps_check_attribute_contains(PPS_IMS, "status", "idle") ||
        !pps_check_attribute_contains("/pps/services/phone/public/status", "phone_state", "idle") ||
        (last_reset != 0 && now - last_reset < RADIO_RESET_MIN_INTERVAL_SEC))
    {
        return;
    }

    last_reset = now;
    g_radio_reset_spent = 1;
    log_msg("[BBE] RADIO_RESET: IMS connection stalled");
    set_radio_power("OFF");
    /* An ON sent during shutdown is lost, which leaves the phone with no mobile network.
       Shutdown has taken over 6 s. */
    for (int i = 0; i < 30 && !pps_check_attribute_contains(PPS_RADIO_PATH, "power_status", "OFF"); i++)
        sleep(1);
    set_radio_power("ON");

    /* ims_rrm registers by itself once the radio is back. network_technology can't show
       that: it may still read "lte" from before the reset. */
    for (int i = 0; i < 30 && g_lte_monitor_running && !ims_connected_pps(); i++)
        sleep(2);
}

void ims_reconnect_reset_radio_budget(void)
{
    g_radio_reset_spent = 0;
}

int reconnect_ims_with_backoff(void)
{
    int attempt = 1;
    int backoff = INITIAL_BACKOFF_SEC;

    /* VoLTE is off on this network: IMS stays stopped so calls use 3G or 2G. */
    if (volte_settings_voice_off())
    {
        LOG_VERBOSE("IMS reconnect skipped: VoLTE is off");
        return 0;
    }

    while (g_lte_monitor_running && attempt <= MAX_RETRY_ATTEMPTS)
    {
        /* The settings app can turn VoLTE off or restart the daemon while this runs
           (volte_settings_poll_busy). */
        if (volte_settings_voice_off() || g_restart_requested || g_stop_requested)
            return 0;

        system_state_t check_st = get_current_system_state();
        if (!is_state_ready(&check_st))
        {
            LOG_VERBOSE("Aborting IMS reconnect sequence: system state lost during retry");
            return 0;
        }

        /* A radio reset or ims_rrm itself may have registered since the last attempt. */
        if (attempt > 1 && find_pid_by_name("ims_rrm", 0) > 0 && ims_connected_pps())
        {
            log_msg("[BBE] CONNECTED");
            return 1;
        }

        LOG_VERBOSE("Attempting IMS reconnect (Attempt %d/%d)...", attempt, MAX_RETRY_ATTEMPTS);
        log_msg("[BBE] RECONNECT_ATTEMPT:%d", attempt);

        stop_ims();
        /* A stop that arrived while ims_rrm was stopping (start.sh during an update, a shutdown)
           must not start an ims_rrm that the next daemon then has to kill. */
        if (g_stop_requested)
            return 0;
        apply_volte_provisioning();
        delete_stale_ims_routes();
        start_ims();

        if (wait_connected())
        {
            log_msg("[BBE] CONNECTED");
            LOG_VERBOSE("IMS successfully connected on attempt %d", attempt);
            return 1;
        }

        /* wait_connected() ended early for one of these, which says nothing about a stalled
           connection, so the radio must not be power-cycled (a daemon killed between radio OFF
           and ON would leave the phone with no network). */
        if (g_stop_requested || g_restart_requested || volte_settings_voice_off())
            return 0;

        reset_radio_if_stalled();

        log_msg("[BBE] RECONNECT_FAILED_WAITING:%ds", backoff);
        LOG_VERBOSE("Reconnect attempt %d failed. Retrying in %d seconds...", attempt, backoff);

        for (int elapsed = 0; elapsed < backoff && g_lte_monitor_running && !g_restart_requested; elapsed++)
        {
            volte_settings_poll_busy();
            sleep(1);
        }

        backoff *= 2;
        if (backoff > MAX_BACKOFF_SEC)
        {
            backoff = MAX_BACKOFF_SEC;
        }

        attempt++;
    }

    log_msg("[BBE] RECONNECT_GAVE_UP");
    LOG_VERBOSE("Exceeded maximum reconnect attempts. Retrying in %d seconds.", IMS_RETRY_INTERVAL_SEC);
    return 0;
}

/* --- IMS Health Check --- */

/* ims_rrm is checked too: a crashed process leaves its last PPS status behind.
 * Incoming readiness is not: without an imsconfig file it never becomes ready,
 * and restarting IMS would only drop a working registration. */
static int ims_healthy(void)
{
    return find_pid_by_name("ims_rrm", 0) > 0 && ims_connected_pps();
}

/* LTE, SIM and data can all stay up while IMS dies or loses registration. */
void check_ims_health(int *was_ready)
{
    static time_t last_check = 0;
    static time_t down_since = 0;
    static int retry_wait = IMS_DOWN_GRACE_SEC;
    static time_t last_alias_check = 0;

    log_pdn_prefixes();

    /* IMS is left stopped on purpose, so there is no failure to count or retry. */
    if (volte_settings_voice_off())
        return;

    if (!is_state_ready(&g_current_state))
    {
        down_since = 0; /* The state-change path owns IMS while conditions are lost. */
        retry_wait = IMS_DOWN_GRACE_SEC;
        return;
    }

    /* Check every pass while recovering, so STATS_OK times the reconnect accurately. */
    time_t now = monotonic_sec();
    if (*was_ready && last_check != 0 && now - last_check < IMS_CHECK_INTERVAL_SEC)
        return;
    last_check = now;

    if (ims_healthy())
    {
        g_radio_reset_spent = 0;
        if (!*was_ready && g_drop_pending)
        {
            log_msg("[BBE] CONNECTED");
            stats_on_success();
        }
        *was_ready = 1;
        down_since = 0;
        retry_wait = IMS_DOWN_GRACE_SEC;
    }
    else if (g_wifi_calling && find_pid_by_name("ims_rrm", 0) > 0)
    {
        /* ponytail: with Wi-Fi calling on, a running ims_rrm is left alone even unregistered. A
           restart detaches its rove manager, and cellular-control configures the ePDG again only
           after a carrier reload, so restarts would end every Wi-Fi attempt. ims_rrm retries its
           own REGISTER. Count a Wi-Fi registration as connected once one has been seen. */
        down_since = 0;

        /* A tunnel teardown can break the alias while the daemon runs. cellular-control has then
           already failed its bind and does not try again, so redo the startup order (daemon_main.c). */
        if (now - last_alias_check >= ALIAS_CHECK_INTERVAL_SEC)
        {
            last_alias_check = now;
            if (alias_repair() > 0)
            {
                log_msg("[BBE] WIFI_CALLING_RESTART: interworking alias repaired");
                stop_ims();
                start_ims();
                sleep(3);
                reload_carrier_xml();
            }
        }
    }
    else if (down_since == 0)
    {
        down_since = now;
    }
    else if (now - down_since >= retry_wait)
    {
        if (*was_ready)
        {
            log_msg("[BBE] DROPPED: IMS_LOST");
            stats_on_drop();
        }

        if (reconnect_ims_with_backoff())
        {
            stats_on_success();
            *was_ready = 1;
            down_since = 0;
            retry_wait = IMS_DOWN_GRACE_SEC;
        }
        else
        {
            stats_on_failure();
            *was_ready = 0;
            down_since = monotonic_sec();
            retry_wait = IMS_RETRY_INTERVAL_SEC;
        }
    }
}

static int main_thread_joining(pid_t pid)
{
#ifdef __QNXNTO__
    char path[32];
    snprintf(path, sizeof(path), "/proc/%d/as", (int)pid);
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return 0;

    /* DCMD_PROC_TIDSTATUS answers with the next higher thread if tid 1 is gone. */
    procfs_status st;
    memset(&st, 0, sizeof(st));
    st.tid = 1;
    int joining = devctl(fd, DCMD_PROC_TIDSTATUS, &st, sizeof(st), NULL) == EOK &&
                  st.tid == 1 && st.state == STATE_JOIN;
    close(fd);
    return joining;
#else
    (void)pid;
    return 0;
#endif
}

/* ims_rrm hangs up a call by joining its mic thread. io-audio sometimes never answers
 * that thread's read (seen on a Passport), so the main thread waits forever, the phone
 * is never told the call ended and the dialer shows "ending". Killing ims_rrm clears
 * the call, and it is started again (cellular-restarter or check_ims_health). A normal
 * teardown joins in about 20 ms, so 5 s of JOIN is never normal. SIGKILL, because the
 * stuck main thread cannot run a clean shutdown. */
void check_ims_rrm_stuck(void)
{
    static pid_t join_pid = 0;
    static time_t join_since = 0;

    pid_t pid = find_pid_by_name("ims_rrm", 0);
    if (pid <= 0 || !main_thread_joining(pid))
    {
        join_pid = 0;
        join_since = 0;
        return;
    }

    time_t now = monotonic_sec();
    if (pid != join_pid)
    {
        join_pid = pid;
        join_since = now;
        return;
    }

    if (now - join_since >= IMS_RRM_JOIN_STUCK_SEC)
    {
        log_msg("[BBE] IMS_RRM_STUCK: main thread joining for %lds, killing pid %d",
                (long)(now - join_since), (int)pid);
        kill(pid, SIGKILL);
        join_pid = 0;
        join_since = 0;
    }
}
