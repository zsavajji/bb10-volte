#ifndef DAEMON_MONITOR_H
#define DAEMON_MONITOR_H

#include <signal.h>

void daemon_monitor_start(void);
void daemon_monitor_exit_if_stopped(void);
int daemon_monitor_run_until_stopped(int with_berry);

/* Defined in daemon_main.c, next to the signal handler. */
void daemon_log_stop_sender(void);

#endif /* DAEMON_MONITOR_H */
