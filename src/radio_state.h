#ifndef RADIO_STATE_H
#define RADIO_STATE_H

#include <stddef.h>

#include "sim_identity.h"

#define PPS_RADIO_PATH "/pps/services/cellular/radioctrl/status_public"
#define PPS_DATA_PATH "/pps/services/cds/cnice/status_persistent"
#define PPS_CARRIER_MGR_PATH "/pps/services/carriermanager/status_private"
#define PPS_RADIO_CONTROL_PATH "/pps/services/cellular/radioctrl/control"

typedef struct
{
    int lte_ok;
    int sim_ok;
    int data_ok; /* Mobile Data on, or the ims-without-data knob on */
} system_state_t;

extern system_state_t g_current_state;

system_state_t get_current_system_state(void);
int is_state_ready(const system_state_t *st);
int ims_without_data(void);
void log_state_transition(system_state_t old_st, system_state_t new_st);
int incoming_ready_pps(void);
void ready_check(void);
void wait_until_ready(void);

#endif /* RADIO_STATE_H */
