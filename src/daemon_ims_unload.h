#ifndef DAEMON_IMS_UNLOAD_H
#define DAEMON_IMS_UNLOAD_H

/* Monitor loop: while the SIM is out, with Wi-Fi calling on, asks the data service to unload "ims" again, so a SIM
   swap does not leave it stuck (no IMS and no mobile data until a reboot). */
void daemon_ims_unload_check(void);

#endif /* DAEMON_IMS_UNLOAD_H */
