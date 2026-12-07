#ifndef IMS_REGISTRATION_H
#define IMS_REGISTRATION_H

int wait_connected(void);
int run_berry_check(void);
int reconnect_ims_with_backoff(void);

/* A user-requested restart (the settings app's Apply) may use the radio-cycle recovery
   even if an earlier failure this run already spent it. */
void ims_reconnect_reset_radio_budget(void);
void check_ims_health(int *was_ready);
/* Kills ims_rrm when its main thread is stuck joining a thread (hung call teardown). */
void check_ims_rrm_stuck(void);
/* state "OFF" or "ON": msg::power to the radio control object. Wait for power_status OFF before
   sending ON, or the ON is lost. */
void set_radio_power(const char *state);

#endif /* IMS_REGISTRATION_H */
