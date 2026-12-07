#ifndef IMS_REGISTRATION_H
#define IMS_REGISTRATION_H

int ims_registration_wait(void);
int ims_registration_reconnect(void);

/* A user-requested restart (the settings app's Apply) may use the radio-cycle recovery
   even if an earlier failure this run already spent it. */
void ims_registration_reset_radio_budget(void);
void ims_registration_check_health(int *was_ready);

/* Called on every pass of a registration wait, which can last minutes, so the caller can keep
   answering the settings app. */
void ims_registration_set_idle_hook(void (*hook)(void));

#endif /* IMS_REGISTRATION_H */
