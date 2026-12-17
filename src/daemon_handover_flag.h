#ifndef DAEMON_HANDOVER_FLAG_H
#define DAEMON_HANDOVER_FLAG_H

/* Monitor loop: clears the modem's "ims request is a handover" flag once the Wi-Fi calling tunnel has been gone
   long enough, and once after the start. Runs the clear in a child process (--handover-flag-clear). */
void daemon_handover_flag_check(void);

/* The child's work: sends the flag for this APN to the modem. 0 when the modem took it. */
int daemon_handover_flag_send(const char *apn, int flag);

#endif /* DAEMON_HANDOVER_FLAG_H */
