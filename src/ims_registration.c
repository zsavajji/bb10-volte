#include "ims_registration.h"
#include "radio_power.h"
#include "platform_clock.h"
#include "wifi_alias.h"
#include "ims_status.h"
#include "carrier_publish.h"
#include "daemon_stats.h"
#include "ims_service.h"
#include "wifi_calling.h"
#include "ims_routes.h"
#include "data_reattach.h"
#include "data_dns.h"
#include "platform_lifecycle.h"
#include "radio_state.h"
#include "platform_pps.h"
#include "dial_state.h"
#include "platform_log.h"
#include "platform_proc.h"

#include <stdio.h>
#include <time.h>
#include <unistd.h>

#define INITIAL_BACKOFF_SEC 2
#define MAX_BACKOFF_SEC 64
#define MAX_RETRY_ATTEMPTS 6

#define IMS_CHECK_INTERVAL_SEC 10
#define IMS_DOWN_GRACE_SEC 60     /* Tolerated re-registration time before restarting IMS */
#define IMS_RETRY_INTERVAL_SEC 300 /* Wait after a reconnect sequence gives up */
#define REGISTER_WAIT_SEC 60
#define RADIO_RESET_MIN_INTERVAL_SEC 1800
#define ALIAS_CHECK_INTERVAL_SEC 60

static int g_radio_reset_spent = 0;

static void (*g_idle_hook)(void);

void ims_registration_set_idle_hook(void (*hook)(void))
{
    g_idle_hook = hook;
}

static void idle(void)
{
    if (g_idle_hook)
        g_idle_hook();
}

int ims_registration_wait(void)
{
    for (int i = 0; i < REGISTER_WAIT_SEC / 2; i++)
    {
        ims_routes_add_missing();
        /* The monitor thread sits in this wait while IMS retries, which is exactly when mobile
           data has been detached and these two need to run. */
        data_dns_check();
        data_reattach_check();
        if (ims_status_registered())
            return 1;
        if (g_stop_requested)
            return 0;
        idle();
        /* The app asked for a restart, or VoLTE off: this wait is moot. */
        if (dial_state_voice_off() || g_restart_requested)
            return 0;
        if (i % 5 == 0)
        {
            log_msg("[BBE] WAITING:%d", i * 2);
        }
        sleep(2);
    }
    return 0;
}

/* --- Reconnection Logic with Exponential Backoff --- */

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
        pps_attr_contains(PPS_RADIO_PATH, "power_status", "OFF") ||
        !pps_attr_contains(PPS_RADIO_PATH, "network_technology", "lte") ||
        !pps_attr_contains(PPS_IMS, "status", "idle") ||
        !pps_attr_contains("/pps/services/phone/public/status", "phone_state", "idle") ||
        (last_reset != 0 && now - last_reset < RADIO_RESET_MIN_INTERVAL_SEC))
    {
        return;
    }

    last_reset = now;
    g_radio_reset_spent = 1;
    log_msg("[BBE] RADIO_RESET: IMS connection stalled");
    radio_power_set("OFF");
    /* An ON sent during shutdown is lost, which leaves the phone with no mobile network.
       Shutdown has taken over 6 s. */
    for (int i = 0; i < 30 && !pps_attr_contains(PPS_RADIO_PATH, "power_status", "OFF"); i++)
        sleep(1);
    radio_power_set("ON");

    /* ims_rrm registers by itself once the radio is back. network_technology can't show
       that: it may still read "lte" from before the reset. */
    for (int i = 0; i < 30 && g_lte_monitor_running && !ims_status_registered(); i++)
        sleep(2);
}

void ims_registration_reset_radio_budget(void)
{
    g_radio_reset_spent = 0;
}

int ims_registration_reconnect(void)
{
    int attempt = 1;
    int backoff = INITIAL_BACKOFF_SEC;

    /* VoLTE is off on this network: IMS stays stopped so calls use 3G or 2G. */
    if (dial_state_voice_off())
    {
        LOG_VERBOSE("IMS reconnect skipped: VoLTE is off");
        return 0;
    }

    while (g_lte_monitor_running && attempt <= MAX_RETRY_ATTEMPTS)
    {
        /* The settings app can turn VoLTE off or restart the daemon while this runs
           (app_requests_poll_busy). */
        if (dial_state_voice_off() || g_restart_requested || g_stop_requested)
            return 0;

        radio_state_t check_st = radio_state_read();
        if (!radio_state_ready(&check_st))
        {
            LOG_VERBOSE("Aborting IMS reconnect sequence: system state lost during retry");
            return 0;
        }

        /* A radio reset or ims_rrm itself may have registered since the last attempt. */
        if (attempt > 1 && find_pid_by_name("ims_rrm", 0) > 0 && ims_status_registered())
        {
            log_msg("[BBE] CONNECTED");
            return 1;
        }

        LOG_VERBOSE("Attempting IMS reconnect (Attempt %d/%d)...", attempt, MAX_RETRY_ATTEMPTS);
        log_msg("[BBE] RECONNECT_ATTEMPT:%d", attempt);

        ims_service_stop();
        /* A stop that arrived while ims_rrm was stopping (start.sh during an update, a shutdown)
           must not start an ims_rrm that the next daemon then has to kill. */
        if (g_stop_requested)
            return 0;
        ims_service_allow_provisioning();
        ims_routes_delete_stale();
        ims_service_start();

        if (ims_registration_wait())
        {
            log_msg("[BBE] CONNECTED");
            LOG_VERBOSE("IMS successfully connected on attempt %d", attempt);
            return 1;
        }

        /* ims_registration_wait() ended early for one of these, which says nothing about a stalled
           connection, so the radio must not be power-cycled (a daemon killed between radio OFF
           and ON would leave the phone with no network). */
        if (g_stop_requested || g_restart_requested || dial_state_voice_off())
            return 0;

        reset_radio_if_stalled();

        log_msg("[BBE] RECONNECT_FAILED_WAITING:%ds", backoff);
        LOG_VERBOSE("Reconnect attempt %d failed. Retrying in %d seconds...", attempt, backoff);

        for (int elapsed = 0; elapsed < backoff && g_lte_monitor_running && !g_restart_requested; elapsed++)
        {
            idle();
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
    return find_pid_by_name("ims_rrm", 0) > 0 && ims_status_registered();
}

/* LTE, SIM and data can all stay up while IMS dies or loses registration. */
void ims_registration_check_health(int *was_ready)
{
    static time_t last_check = 0;
    static time_t down_since = 0;
    static int retry_wait = IMS_DOWN_GRACE_SEC;
    static time_t last_alias_check = 0;

    ims_routes_log_pdn_prefixes();

    /* IMS is left stopped on purpose, so there is no failure to count or retry. */
    if (dial_state_voice_off())
        return;

    if (!radio_state_ready(&g_radio_state))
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
            if (wifi_alias_repair() > 0)
            {
                log_msg("[BBE] WIFI_CALLING_RESTART: interworking alias repaired");
                ims_service_stop();
                ims_service_start();
                sleep(3);
                carrier_publish_reload();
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

        if (ims_registration_reconnect())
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
