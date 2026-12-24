#ifndef PLATFORM_LIFECYCLE_H
#define PLATFORM_LIFECYCLE_H

#include <signal.h>
#include <pthread.h>

extern volatile int g_lte_monitor_running;

/* Set by signal handlers, acted on by the main and monitor threads. */
extern volatile sig_atomic_t g_stop_requested;
extern volatile sig_atomic_t g_restart_requested;
extern volatile sig_atomic_t g_reset_stats_requested;

void lifecycle_request_restart(void);
int lifecycle_start_worker(pthread_t *thread, void *(*fn)(void *));
int lifecycle_wake_fd(void);        /* readable once lifecycle_wake_workers() was called, -1 without a pipe */
void lifecycle_wake_workers(void);  /* for good: only before exit or execv */

#endif /* PLATFORM_LIFECYCLE_H */
