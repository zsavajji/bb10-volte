#include "daemon_ready.h"
#include "radio_state.h"
#include "platform_pps.h"
#include "sim_identity.h"
#include "carrier_publish.h"
#include "daemon_monitor.h"
#include "app_requests.h"
#include "platform_log.h"
#include "platform_proc.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

static void wait_for_lte(void)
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
        daemon_monitor_exit_if_stopped();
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

    if (!pps_attr_contains(PPS_UICC_PATH, "uicc_state", "READY"))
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

    wait_for_lte();
}

#define CARRIER_MGR_SETTLE_SEC 5
#define CARRIER_MGR_BUSY_MAX_SEC 180 /* its rebrand took 55 to 104 s in a tester's bundles */

/*
 * When the SIM turns READY, carrier_mgr rebrands for it: it uninstalls the DCA and modem config,
 * then installs the carrier's bars. In a tester's bundle IMS registered at 14:30:45 and lost it at 14:31:41
 * when that uninstall ran, and the two calls in between fell to 3G. The newer of its two slog
 * markers says whether a rebrand is running.
 * ponytail: overlapping rebrands can end on a "Finished" while another still runs; a missing
 * marker is bounded by the cap. Swap in PPS config_status if it ever proves a better signal.
 */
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

/* Started at boot with nobody to retry: the SIM or data may just not be up yet. */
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
        /* Mobile data can stay off for hours. The SIM and carrier are known by now, so the
           settings app can be answered (main() runs app_requests_init() again later). */
        if (strcmp(failure, "DATA_OFF") == 0)
        {
            static int settings_ready = 0;
            if (!settings_ready)
            {
                app_requests_init();
                settings_ready = 1;
            }
            app_requests_poll_busy();
        }
        daemon_monitor_exit_if_stopped();
        sleep(3);
    }

    wait_carrier_mgr_idle();
    carrier_publish_fix_before_lte();
    wait_for_lte();
}
