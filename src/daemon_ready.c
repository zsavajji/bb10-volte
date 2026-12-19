#include "daemon_ready.h"
#include "radio_state.h"
#include "platform_pps.h"
#include "sim_identity.h"
#include "carrier_publish.h"
#include "wifi_calling.h"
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

/* for_app: a resident daemon also answers the settings app. A setting such as the IMS signalling flag can be what
   keeps LTE away, and then the app must still be able to turn it off. */
static void wait_for_lte(int for_app)
{
    int printed_log = 0;
    while (!pps_attr_contains(PPS_RADIO_PATH, "network_technology", "lte"))
    {
        if (!printed_log)
        {
            LOG_VERBOSE("LTE network not available. Waiting for LTE connection...");
            log_msg("[BBE] WAITING_FOR_LTE");
            printed_log = 1;
        }
        if (for_app)
            answer_app();
        /* Another carrier's SIM keeps the old carrier's profile loaded, and with it LTE may never come. */
        if (for_app && sim_identity_changed())
            g_restart_requested = 1;
        daemon_monitor_exit_if_stopped();
        if (for_app && g_restart_requested)
        {
            daemon_monitor_run_until_stopped(1); /* starts the daemon over; returns only when that fails */
            g_restart_requested = 0;
        }
        sleep(3);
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

    wait_for_lte(0);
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
void daemon_ready_wait(void)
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
            answer_app();
        daemon_monitor_exit_if_stopped();
        sleep(3);
    }

    wait_carrier_mgr_idle();
    wifi_calling_decide(false);
    carrier_publish_fix_before_lte();
    wait_for_lte(1);
}
