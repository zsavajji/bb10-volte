#include "daemon_ready.h"
#include "radio_state.h"
#include "platform_pps.h"
#include "sim_identity.h"
#include "carrier_publish.h"
#include "ims_service.h"
#include "ims_status.h"
#include "wifi_calling.h"
#include "switches.h"
#include "daemon_monitor.h"
#include "app_requests.h"
#include "platform_log.h"
#include "platform_proc.h"
#include "platform_lifecycle.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* main() runs app_requests_init() again once everything is ready. */
static void answer_app(void)
{
    static int settings_ready = 0;

    if (!settings_ready)
    {
        app_requests_init();
        settings_ready = 1;
    }
    app_requests_poll_busy();
}

/* A setting, a new SIM or SIGHUP asked for the startup path from the top. */
static void restart_if_requested(void)
{
    if (!g_restart_requested)
        return;
    daemon_monitor_run_until_stopped(1); /* starts the daemon over; returns only when that fails */
    g_restart_requested = 0;
}

/* for_app: a resident daemon also answers the settings app. A setting such as the IMS signalling flag can be what
   keeps LTE away, and then the app must still be able to turn it off. */
#define ACCESS_POLL_SEC 3
#define WIFI_GATEWAY_RETRY_SEC 60

static int wifi_start_ready(int *lookup_delay)
{
    if (!radio_state_wifi_default())
    {
        *lookup_delay = 0;
        return 0;
    }

    /* A fresh installation can reach DNS over Wi-Fi before it has a gateway cached. */
    if (!g_wifi_calling && *lookup_delay == 0 && switch_on(SWITCH_WIFI_CALLING, 0) && !wifi_calling_paused())
    {
        *lookup_delay = WIFI_GATEWAY_RETRY_SEC;
        wifi_calling_decide(true);
    }
    return g_wifi_calling;
}

static void wait_for_access(int for_app, int *lookup_delay)
{
    int printed_log = 0;
    while (!pps_attr_contains(PPS_RADIO_PATH, "network_technology", "lte"))
    {
        if (for_app && wifi_start_ready(lookup_delay))
        {
            log_msg("[BBE] READY_ON_WIFI");
            return;
        }
        if (!printed_log)
        {
            if (for_app && switch_on(SWITCH_WIFI_CALLING, 0) && !wifi_calling_paused())
            {
                LOG_VERBOSE("Waiting for LTE or a Wi-Fi connection with an ePDG gateway...");
                log_msg("[BBE] WAITING_FOR_ACCESS");
            }
            else
            {
                LOG_VERBOSE("LTE network not available. Waiting for LTE connection...");
                log_msg("[BBE] WAITING_FOR_LTE");
            }
            printed_log = 1;
        }
        if (for_app)
            answer_app();
        /* Another carrier's SIM keeps the old carrier's profile loaded, and with it LTE may never come. */
        if (for_app && sim_identity_changed())
            g_restart_requested = 1;
        daemon_monitor_exit_if_stopped();
        if (for_app)
            restart_if_requested();
        sleep(ACCESS_POLL_SEC);
        if (for_app && *lookup_delay > 0)
            *lookup_delay -= ACCESS_POLL_SEC;
    }

    if (printed_log)
    {
        LOG_VERBOSE("LTE network detected. Proceeding...");
        log_msg("[BBE] LTE_CONNECTED");
    }
}

/* Returns the first unmet precondition other than LTE, or NULL. */
static const char *ready_failure(void)
{
    if (!pps_attr_contains("/pps/services/phone/public/status", "phone_state", "idle"))
        return "CALL_ACTIVE";

    if (!pps_attr_contains(PPS_UICC_PATH, "uicc_state", UICC_READY))
        return "SIM_NOT_READY";

    if (!sim_identity_detect())
        return "SIM_UNSUPPORTED";

    if (!radio_state_read().data_ok)
        return "DATA_OFF";

    return NULL;
}

void daemon_ready_check(void)
{
    const char *failure = ready_failure();
    if (failure)
        bbe_exit_fail(failure, 1);

    wait_for_access(0, NULL);
}

#define CARRIER_MGR_SETTLE_SEC 5
#define CARRIER_MGR_BUSY_MAX_SEC 180 /* Rebrands have taken 55 to 104 s. */

/*
 * When the SIM turns READY, carrier_mgr rebrands: it uninstalls the DCA and modem config, then installs
 * the carrier's bars, and IMS registration is lost when that uninstall runs. The newer of its two slog
 * markers says whether a rebrand is running.
 */
/* ponytail: overlapping rebrands can end on "Finished" while another still runs; a missing marker is bounded by the cap. Use PPS config_status if it proves a better signal. */
static int carrier_mgr_busy(void)
{
    char last[512];
    const char *cmd =
        "PATH=/bin:/usr/bin:/sbin:/usr/sbin:$PATH; slog2info -b carrier_mgr 2>/dev/null | "
        "grep -E 'Start checking if we need to uninstall/preseed bars|"
        "Finished uninstall/preseed bars function' | tail -n 1";

    return run_cmd_capture(cmd, last, sizeof(last)) > 0 && strstr(last, "Start checking") != NULL;
}

static void wait_carrier_mgr_idle(void)
{
    int waited = 0;

    /* It starts about 1.5 s after the SIM turns READY, and this gets here about then. */
    daemon_monitor_exit_if_stopped();
    sleep(CARRIER_MGR_SETTLE_SEC);

    while (carrier_mgr_busy())
    {
        if (waited == 0)
            log_msg("[BBE] WAITING_FOR_CARRIER_MGR");
        if (waited >= CARRIER_MGR_BUSY_MAX_SEC)
        {
            log_msg("[BBE] CARRIER_MGR_WAIT_TIMEOUT");
            return;
        }
        daemon_monitor_exit_if_stopped();
        sleep(3);
        waited += 3;
    }
    if (waited)
        log_msg("[BBE] CARRIER_MGR_DONE: waited %ds", waited);
}

/* Started at boot with nobody to retry: the SIM or data may not be up yet. */
int daemon_ready_wait(void)
{
    const char *failure;
    const char *logged = NULL;

    while ((failure = ready_failure()) != NULL)
    {
        if (failure != logged)
        {
            log_msg("[BBE] NOT_READY: %s", failure);
            logged = failure;
        }
        /* Mobile data can stay off for hours. The SIM and carrier are known, so the
           settings app can be answered. */
        if (strcmp(failure, "DATA_OFF") == 0)
        {
            /* An ims_rrm from before this start would keep taking the calls with no monitor to look after it
               (Vietnamobile: every call failed for a day). The monitor stops it too when data goes off. */
            if (ims_status_registered() && find_pid_by_name("ims_rrm", 0) > 0)
            {
                log_msg("[BBE] DATA_OFF: stopping IMS, calls use 3G or 2G");
                ims_service_stop();
            }
            answer_app();
        }
        daemon_monitor_exit_if_stopped();
        restart_if_requested();
        sleep(3);
    }

    wait_carrier_mgr_idle();
    wifi_calling_decide(false);
    int lookup_delay = 0;
    /* If Wi-Fi can start IMS, publish the profile after the rove manager attaches. */
    if (pps_attr_contains(PPS_RADIO_PATH, "network_technology", "lte") || !wifi_start_ready(&lookup_delay))
        carrier_publish_fix_before_lte();
    wait_for_access(1, &lookup_delay);
    return lookup_delay > 0 && g_wifi_calling;
}
