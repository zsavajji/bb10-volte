#ifndef RADIO_POWER_H
#define RADIO_POWER_H

#define PPS_RADIO_CONTROL_PATH "/pps/services/cellular/radioctrl/control"

/* state "OFF" or "ON": msg::power to the radio control object. Wait for power_status OFF before
   sending ON, or the ON is lost. */
void radio_power_set(const char *state);

#endif /* RADIO_POWER_H */
