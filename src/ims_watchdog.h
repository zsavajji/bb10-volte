#ifndef IMS_WATCHDOG_H
#define IMS_WATCHDOG_H

/* Kills ims_rrm when its main thread is stuck joining a thread (hung call teardown). */
void ims_watchdog_check(void);

#endif /* IMS_WATCHDOG_H */
