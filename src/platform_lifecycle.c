#include "platform_lifecycle.h"

#include <fcntl.h>
#include <signal.h>
#include <unistd.h>
#include <pthread.h>
#include <stddef.h>

/* Set by signal handlers, acted on by the main and monitor threads. */
volatile sig_atomic_t g_stop_requested = 0;
volatile sig_atomic_t g_restart_requested = 0;
volatile sig_atomic_t g_reset_stats_requested = 0;

volatile int g_lte_monitor_running = 0;

/* Restarts the startup path in this process, so the carrier XML is rebuilt and reloaded
   after a SIM or carrier list change. */
void lifecycle_request_restart(void)
{
    g_restart_requested = 1;
    kill(getpid(), SIGHUP); /* wakes the main thread's sleep() */
}

static int g_wake_pipe[2] = {-1, -1};

int lifecycle_wake_fd(void)
{
    return g_wake_pipe[0];
}

/* The byte is never read, so every worker sees it, whenever it looks. */
void lifecycle_wake_workers(void)
{
    if (g_wake_pipe[1] >= 0 && write(g_wake_pipe[1], "", 1) < 0)
        return; /* the workers then end at their timeout */
}

/* Workers block SIGTERM, SIGINT and SIGHUP, so a stop or restart signal always reaches
 * the main thread and interrupts its sleep at once. */
int lifecycle_start_worker(pthread_t *thread, void *(*fn)(void *))
{
    if (g_wake_pipe[0] < 0 && pipe(g_wake_pipe) == 0)
    {
        fcntl(g_wake_pipe[0], F_SETFD, FD_CLOEXEC);
        fcntl(g_wake_pipe[1], F_SETFD, FD_CLOEXEC);
    }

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
