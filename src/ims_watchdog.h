#ifndef IMS_WATCHDOG_H
#define IMS_WATCHDOG_H

/* Kills ims_rrm when its main thread is stuck joining a thread (hung call teardown). */
void ims_watchdog_check(void);

/* Kills ims_rrm when a text sent over IMS gets no answer, so that the next ones can be sent. Call every few seconds. */
void ims_watchdog_check_sms(void);

/* 1 while a text is being sent, as of the last check. */
int ims_watchdog_sms_pending(void);

#endif /* IMS_WATCHDOG_H */
