#include "ims_registration.h"
#include "radio_power.h"
#include "platform_clock.h"
#include "wifi_alias.h"
#include "ims_status.h"
#include "carrier_publish.h"
#include "ims_stats.h"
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
        /* The monitor thread sits in this wait while IMS retries, which is when mobile data may be detached. */
        data_dns_check();
        data_reattach_check();
        if (ims_status_registered())
            return 1;
        if (g_stop_requested)
            return 0;
        idle();
        /* The app asked for a restart or VoLTE off, or a stop came in: the wait is moot. */
        if (dial_state_voice_off() || g_restart_requested || g_stop_requested)
            return 0;
        if (i % 5 == 0)
        {
            log_msg("[BBE] WAITING:%d", i * 2);
        }
        sleep(2);
    }
    return 0;
}

/* A connection rejected on 2G stays stalled after LTE returns, and restarting ims_rrm cannot clear it;
   cycling the radio does. Skipped when the radio is already off (IMS reads idle in airplane mode) or
   there is no LTE service. One reset per failure, since a network refusing the IMS APN would otherwise
   lose service every 30 minutes. */
/* ponytail: a second stall before IMS ever connects waits for the next daemon start. */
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
    /* An ON sent during shutdown is lost and leaves the phone with no mobile network. */
    for (int i = 0; i < 30 && !pps_attr_contains(PPS_RADIO_PATH, "power_status", "OFF"); i++)
        sleep(1);
    radio_power_set("ON");

    /* ims_rrm registers by itself once the radio is back. network_technology may still read "lte" from before the reset. */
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
        /* The app can turn VoLTE off or restart the daemon while this runs. */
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
        /* A stop that arrives while ims_rrm is stopping must not start an ims_rrm that the next daemon has to kill. */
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

        /* The wait ended early for one of these, which says nothing about a stalled connection. A power cycle
           here could leave the phone with no network if the daemon were killed between OFF and ON. */
        if (g_stop_requested || g_restart_requested || dial_state_voice_off())
            return 0;

        reset_radio_if_stalled();

        log_msg("[BBE] RECONNECT_FAILED_WAITING:%ds", backoff);
        LOG_VERBOSE("Reconnect attempt %d failed. Retrying in %d seconds...", attempt, backoff);

        for (int elapsed = 0; elapsed < backoff && g_lte_monitor_running && !g_restart_requested &&
                              !g_stop_requested && !dial_state_voice_off();
             elapsed++)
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

/* ims_rrm is checked too: a crashed process leaves its last PPS status behind. Incoming readiness is
   not, since without an imsconfig file it never becomes ready and a restart would drop a working registration. */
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
            ims_stats_on_success();
        }
        *was_ready = 1;
        down_since = 0;
        retry_wait = IMS_DOWN_GRACE_SEC;
    }
    else if (g_wifi_calling && find_pid_by_name("ims_rrm", 0) > 0)
    {
        /* ponytail: with Wi-Fi calling on, a running ims_rrm is left alone even unregistered, since a restart
           detaches its rove manager and ends every Wi-Fi attempt; restart it if a stuck ims_rrm needs it. */
        down_since = 0;

        /* A tunnel teardown can break an alias while the daemon runs, and cellular-control does not retry its
           bind, so the startup order is redone. */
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
            ims_stats_on_drop();
        }

        if (ims_registration_reconnect())
        {
            ims_stats_on_success();
            *was_ready = 1;
            down_since = 0;
            retry_wait = IMS_DOWN_GRACE_SEC;
        }
        else
        {
            ims_stats_on_failure();
            *was_ready = 0;
            down_since = monotonic_sec();
            retry_wait = IMS_RETRY_INTERVAL_SEC;
        }
    }
}
