#include "radio_state.h"
#include "platform_pps.h"
#include "platform_file.h"
#include "sim_identity.h"
#include "switches.h"
#include "platform_log.h"
#include "wifi_calling.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/pps.h>

radio_state_t g_radio_state = {0};

int radio_state_wifi_default(void)
{
    return pps_attr_contains(NET_STATUS_PATH, "default_interface", "bcm");
}

radio_state_t radio_state_read(void)
{
    radio_state_t state;
    state.lte_ok = pps_attr_contains(PPS_RADIO_PATH, "network_technology", "lte");
    state.sim_ok = pps_attr_contains(PPS_UICC_PATH, "uicc_state", UICC_READY);
    /* With ims-without-data on, IMS ignores the Mobile Data switch. */
    state.data_ok = switch_on(SWITCH_IMS_WITHOUT_DATA, 0) || pps_attr_contains(PPS_DATA_PATH, "data_service_mode", "ON");
    state.wifi_ok = g_wifi_calling && radio_state_wifi_default();
    return state;
}

unsigned long radio_state_network_service(void)
{
    const char *key = "network_service:n:";
    char buf[2048];
    if (read_file(PPS_RADIO_PATH, buf, sizeof(buf)) < 0)
        return 0;
    const char *pos = strstr(buf, key);
    return pos ? strtoul(pos + strlen(key), NULL, 10) : 0;
}

int radio_state_emergency_only(void)
{
    unsigned long service = radio_state_network_service();
    return (service & NET_SERVICE_EMERGENCY) && !(service & (NET_SERVICE_LTE | NET_SERVICE_DATA_LTE));
}

int radio_state_ready(const radio_state_t *st)
{
    return (st->lte_ok || st->wifi_ok) && st->sim_ok && st->data_ok;
}

void radio_state_log_transition(radio_state_t old_st, radio_state_t new_st)
{
    int old_ready = radio_state_ready(&old_st);
    int new_ready = radio_state_ready(&new_st);

    if (new_ready && !new_st.lte_ok && (!old_ready || old_st.lte_ok))
        log_msg("[BBE] READY_ON_WIFI");

    if (old_ready && !new_ready)
    {
        if (!new_st.lte_ok && !new_st.wifi_ok)
        {
            if (old_st.wifi_ok)
            {
                log_msg("[BBE] DROPPED: WIFI_LOST");
                LOG_VERBOSE("Connection dropped: Wi-Fi network lost");
            }
            else
            {
                log_msg("[BBE] DROPPED: LTE_LOST");
                LOG_VERBOSE("Connection dropped: LTE network lost");
            }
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
        LOG_VERBOSE("All conditions satisfied (%s, SIM, Data). Restoring IMS...", new_st.lte_ok ? "LTE" : "Wi-Fi");
    }
}
