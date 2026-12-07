#ifndef DAEMON_MONITOR_H
#define DAEMON_MONITOR_H

#include <signal.h>

extern volatile int g_lte_monitor_running;

/* Set by signal handlers, acted on by the main and monitor threads. */
extern volatile sig_atomic_t g_stop_requested;
extern volatile sig_atomic_t g_restart_requested;
extern volatile sig_atomic_t g_reset_stats_requested;

void start_lte_monitor(void);
void exit_if_stopped(void);
int run_until_stopped(int with_berry);
void request_daemon_restart(void);

/* Defined in daemon_main.c, next to the signal handler. */
void log_stop_sender(void);

#endif /* DAEMON_MONITOR_H */
