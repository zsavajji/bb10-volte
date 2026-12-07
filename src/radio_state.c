#include "radio_state.h"
#include "platform_pps.h"
#include "sim_identity.h"
#include "platform_paths.h"
#include "daemon_indicator.h"
#include "carrier_publish.h"
#include "ims_service.h"
#include "daemon_monitor.h"
#include "app_requests.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/pps.h>

system_state_t g_current_state = {0};

/* --- PPS checks and parsing --- */

/* The ims-without-data knob, a flag file shipped on: IMS then ignores the Mobile Data switch,
   and the profile lets the ims APN connect with it off (carrier_profile.c). */
int ims_without_data(void)
{
    char path[600];
    snprintf(path, sizeof(path), "%s/ims-without-data", g_data_path);
    return access(path, F_OK) == 0;
}

system_state_t get_current_system_state(void)
{
    system_state_t state;
    state.lte_ok = pps_check_attribute_contains(PPS_RADIO_PATH, "network_technology", "lte");
    state.sim_ok = pps_check_attribute_contains(PPS_UICC_PATH, "uicc_state", "READY");
    state.data_ok = ims_without_data() || pps_check_attribute_contains(PPS_DATA_PATH, "data_service_mode", "ON");
    return state;
}

int is_state_ready(const system_state_t *st)
{
    return (st->lte_ok && st->sim_ok && st->data_ok);
}

void log_state_transition(system_state_t old_st, system_state_t new_st)
{
    int old_ready = is_state_ready(&old_st);
    int new_ready = is_state_ready(&new_st);

    if (old_ready && !new_ready)
    {
        if (!new_st.lte_ok)
        {
            log_msg("[BBE] DROPPED: LTE_LOST");
            LOG_VERBOSE("Connection dropped: LTE network lost");
        }
        if (!new_st.sim_ok)
        {
            log_msg("[BBE] DROPPED: SIM_NOT_READY");
            LOG_VERBOSE("Connection dropped: SIM status changed from READY");
        }
        if (!new_st.data_ok)
        {
            log_msg("[BBE] DROPPED: DATA_OFF");
            LOG_VERBOSE("Connection dropped: Cellular data disabled");
        }
    }
    else if (!old_ready && new_ready)
    {
        log_msg("[BBE] RESTORED: ALL_SERVICES_OK");
        LOG_VERBOSE("All conditions satisfied (LTE, SIM, Data). Restoring IMS...");
    }
}

int incoming_ready_pps(void)
{
    if (!pps_check_attribute_contains(PPS_IMS, "allowVoLteProvisioning", "1"))
        return 0;

    char buf2[256];
    return (read_file(IR92_PATH, buf2, sizeof(buf2)) >= 0 && strstr(buf2, "UsePreconditions:b:true") != NULL);
}

static void wait_for_lte(void)
{
    int printed_log = 0;
    while (!pps_check_attribute_contains(PPS_RADIO_PATH, "network_technology", "lte"))
    {
        if (!printed_log)
        {
            LOG_VERBOSE("LTE network not available. Waiting for LTE connection...");
            log_msg("[BBE] WAITING_FOR_LTE");
            printed_log = 1;
        }
        exit_if_stopped();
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
    if (!pps_check_attribute_contains("/pps/services/phone/public/status", "phone_state", "idle"))
        return "CALL_ACTIVE";

    if (!pps_check_attribute_contains(PPS_UICC_PATH, "uicc_state", "READY"))
        return "SIM_NOT_READY";

    if (!detect_sim_carrier())
        return "SIM_UNSUPPORTED";

    if (!get_current_system_state().data_ok)
        return "DATA_OFF";

    return NULL;
}

void ready_check(void)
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
    exit_if_stopped();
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
        exit_if_stopped();
        sleep(3);
        waited += 3;
    }
    if (waited)
        log_msg("[BBE] CARRIER_MGR_DONE: waited %ds", waited);
}

/* Started at boot with nobody to retry: the SIM or data may just not be up yet. */
void wait_until_ready(void)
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
           settings app can be answered (main() runs volte_settings_init() again later). */
        if (strcmp(failure, "DATA_OFF") == 0)
        {
            static int settings_ready = 0;
            if (!settings_ready)
            {
                volte_settings_init();
                settings_ready = 1;
            }
            volte_settings_poll_busy();
        }
        exit_if_stopped();
        sleep(3);
    }

    wait_carrier_mgr_idle();
    fix_published_carrier_xml();
    wait_for_lte();
}
