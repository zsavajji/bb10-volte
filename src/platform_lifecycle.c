#include "platform_lifecycle.h"

#include <signal.h>
#include <unistd.h>
#include <pthread.h>
#include <stddef.h>

/* Set by signal handlers, acted on by the main and monitor threads. */
volatile sig_atomic_t g_stop_requested = 0;
volatile sig_atomic_t g_restart_requested = 0;
volatile sig_atomic_t g_reset_stats_requested = 0;

volatile int g_lte_monitor_running = 0;

/* Starts the whole startup path again in the same process: the new SIM, or a carrier list that
   was just downloaded, need their XML built and reloaded. */
void lifecycle_request_restart(void)
{
    g_restart_requested = 1;
    kill(getpid(), SIGHUP); /* wakes the main thread's sleep() */
}

/* Workers block SIGTERM, SIGINT and SIGHUP, so a stop or restart signal always reaches
 * the main thread and interrupts its sleep at once. */
int lifecycle_start_worker(pthread_t *thread, void *(*fn)(void *))
{
    sigset_t stop, old;
    sigemptyset(&stop);
    sigaddset(&stop, SIGTERM);
    sigaddset(&stop, SIGINT);
    sigaddset(&stop, SIGHUP);

    pthread_sigmask(SIG_BLOCK, &stop, &old);
    int rc = pthread_create(thread, NULL, fn, NULL);
    pthread_sigmask(SIG_SETMASK, &old, NULL);
    return rc;
}
