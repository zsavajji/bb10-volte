#ifndef IMS_WATCHDOG_H
#define IMS_WATCHDOG_H

/* Kills ims_rrm when its main thread is stuck joining a thread (hung call teardown). */
void check_ims_rrm_stuck(void);

#endif /* IMS_WATCHDOG_H */
