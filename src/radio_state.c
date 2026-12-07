#include "radio_state.h"
#include "platform_pps.h"
#include "sim_identity.h"
#include "switches.h"
#include "platform_paths.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/pps.h>

radio_state_t g_radio_state = {0};

/* --- PPS checks and parsing --- */

radio_state_t radio_state_read(void)
{
    radio_state_t state;
    state.lte_ok = pps_attr_contains(PPS_RADIO_PATH, "network_technology", "lte");
    state.sim_ok = pps_attr_contains(PPS_UICC_PATH, "uicc_state", "READY");
    /* ims-without-data on: IMS ignores the Mobile Data switch (carrier_profile.c) */
    state.data_ok = switch_on(SWITCH_IMS_WITHOUT_DATA, 0) || pps_attr_contains(PPS_DATA_PATH, "data_service_mode", "ON");
    return state;
}

int radio_state_ready(const radio_state_t *st)
{
    return (st->lte_ok && st->sim_ok && st->data_ok);
}

void radio_state_log_transition(radio_state_t old_st, radio_state_t new_st)
{
    int old_ready = radio_state_ready(&old_st);
    int new_ready = radio_state_ready(&new_st);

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
