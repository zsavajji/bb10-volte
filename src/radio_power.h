#ifndef RADIO_POWER_H
#define RADIO_POWER_H

#define PPS_RADIO_CONTROL_PATH "/pps/services/cellular/radioctrl/control"

/* state "OFF" or "ON": msg::power to the radio control object, nothing more. */
void radio_power_set(const char *state);

/* Turns the radio off for a moment and waits until it is off. Leaves a marker in the data folder until
   radio_power_on() sees it on again, since the phone keeps "off" across a reboot. */
void radio_power_off(void);

/* Turns the radio on and waits until power_status says so, sending again while cellular-control refuses.
   Returns 0 when it is still off after RADIO_ON_WAIT_SEC (logged, marker kept). */
int radio_power_on(void);

/* At daemon start: turns the radio on if our marker says we left it off. */
void radio_power_restore(void);

#endif /* RADIO_POWER_H */
