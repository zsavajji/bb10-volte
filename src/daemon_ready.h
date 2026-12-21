#ifndef DAEMON_READY_H
#define DAEMON_READY_H

void daemon_ready_check(void);
/* Returns 1 if it already refreshed the ePDG gateways over Wi-Fi. */
int daemon_ready_wait(void);

#endif /* DAEMON_READY_H */
