#ifndef IMS_REGISTRATION_H
#define IMS_REGISTRATION_H

int ims_registration_wait(void);
int ims_registration_reconnect(void);

/* After every ims_rrm start that no carrier reload follows: gives the new ims_rrm the ePDG. Nothing with Wi-Fi calling off. */
void ims_registration_configure_epdg(void);

/* Lets a user-requested restart use the radio-cycle recovery even if an earlier failure already spent it. */
void ims_registration_reset_radio_budget(void);
void ims_registration_check_health(int *was_ready);

/* Called on every pass of a registration wait, which can last minutes, so the caller can keep answering the app. */
void ims_registration_set_idle_hook(void (*hook)(void));

#endif /* IMS_REGISTRATION_H */
