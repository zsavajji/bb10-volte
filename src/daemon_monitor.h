#ifndef DAEMON_MONITOR_H
#define DAEMON_MONITOR_H

#include <signal.h>

void start_lte_monitor(void);
void exit_if_stopped(void);
int run_until_stopped(int with_berry);

/* Defined in daemon_main.c, next to the signal handler. */
void log_stop_sender(void);

#endif /* DAEMON_MONITOR_H */
