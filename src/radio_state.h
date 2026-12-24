#ifndef RADIO_STATE_H
#define RADIO_STATE_H

#include <stddef.h>


#define PPS_RADIO_PATH "/pps/services/cellular/radioctrl/status_public"
#define PPS_DATA_PATH "/pps/services/cds/cnice/status_persistent"
#define NET_STATUS_PATH "/pps/services/networking/status_public"
#define PPS_CARRIER_MGR_PATH "/pps/services/carriermanager/status_private"

/* network_service bits, as tested by ims_rrm. */
#define NET_SERVICE_EMERGENCY 0x1UL
#define NET_SERVICE_LTE 0x400UL /* on every phone registered over LTE; TBayTel has it without DATA_LTE */
#define NET_SERVICE_DATA_LTE 0x200000UL
#define NET_SERVICE_IMS_VOICE 0x2000000UL

typedef struct
{
    int lte_ok;
    int sim_ok;
    int data_ok; /* Mobile Data on, or the ims-without-data knob on */
    int wifi_ok;
} radio_state_t;

extern radio_state_t g_radio_state;

radio_state_t radio_state_read(void);
int radio_state_wifi_default(void);
unsigned long radio_state_network_service(void); /* 0 when absent */
/* Camped on a network that offers only emergency calls, such as another carrier's when ours has no coverage. The
   phone still reads "lte" then. */
int radio_state_emergency_only(void);
int radio_state_ready(const radio_state_t *st);
void radio_state_log_transition(radio_state_t old_st, radio_state_t new_st);

#endif /* RADIO_STATE_H */
