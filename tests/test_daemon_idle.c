/* Run with `make test`. The long wait: only with the screen off, and a stop must end it at once (start.sh kills the
 * daemon 20 s after asking it to stop). */
#include <assert.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static const char *g_screen; /* what each object holds, NULL when it does not exist */
static const char *g_ims;
static int g_opened, g_closed;

/* A pipe stands in for the object: empty, it is not readable, as a drained ?delta object. */
static int fake_open(const char *path, int flags, ...)
{
    const char *text = strstr(path, "/backlight/display0/state?delta") ? g_screen
                       : strcmp(path, "/pps/services/ims/status_public?delta") == 0 ? g_ims : NULL;
    int p[2];
    assert(flags & O_NONBLOCK);
    if (!text)
        return -1;
    assert(pipe(p) == 0);
    fcntl(p[0], F_SETFL, O_NONBLOCK);
    assert(write(p[1], text, strlen(text)) == (ssize_t)strlen(text));
    g_opened++;
    return p[0]; /* the write end stays open: no hang-up */
}
static int fake_close(int fd)
{
    g_closed++;
    return close(fd);
}
#define open(p, ...) fake_open(p, __VA_ARGS__)
#define close(fd) fake_close(fd)
#include "../src/daemon_idle.c"
#undef open
#undef close
#include "../src/platform_lifecycle.c"

#define OFF "[n]@state\nCurrentBrightness:n:0.000\nIndividualMode:n:0\n"
#define ON "[n]@state\nCurrentBrightness:n:8.703\nIndividualMode:n:0\n"

static void expect(const char *screen, const char *ims, int want)
{
    struct pollfd fds[DAEMON_IDLE_FDS];
    g_screen = screen;
    g_ims = ims;
    g_opened = g_closed = 0;
    int n = daemon_idle_open(fds);
    assert(n == want);
    if (n)
        assert(poll(fds, n, 0) == 0); /* drained: nothing to report yet */
    daemon_idle_close(fds, n);
    assert(g_opened == g_closed);
}

static volatile int g_waiting;
static void *sleeper(void *arg)
{
    struct pollfd fds[DAEMON_IDLE_FDS];
    (void)arg;
    int n = daemon_idle_open(fds);
    assert(n == DAEMON_IDLE_FDS);
    g_waiting = 1;
    assert(poll(fds, n, DAEMON_IDLE_MS) == 1 && fds[2].revents);
    daemon_idle_close(fds, n);
    return NULL;
}

int main(void)
{
    static char big[9000]; /* longer than one read */
    pthread_t a, b;

    memset(big, 'x', sizeof(big) - 1);
    expect(OFF, "@status_public\n", 0); /* no wake pipe yet: keep the short timeout */

    g_screen = OFF;
    g_ims = "@status_public\n";
    lifecycle_wake_workers(); /* nothing to wake: no crash */
    assert(pipe(g_wake_pipe) == 0);
    expect(OFF, "@status_public\n", DAEMON_IDLE_FDS);
    expect(OFF, big, DAEMON_IDLE_FDS);
    expect(ON, "@status_public\n", 0);
    expect("[n]@state\nCurrentBrightness:n:0.004\n", "@status_public\n", 0);
    expect("@state\n", "@status_public\n", 0); /* no brightness: unknown */
    expect(NULL, "@status_public\n", 0);
    expect(OFF, NULL, 0);

    close(g_wake_pipe[0]);
    close(g_wake_pipe[1]);
    g_wake_pipe[0] = g_wake_pipe[1] = -1;
    g_screen = OFF;
    g_ims = "@status_public\n";
    assert(lifecycle_start_worker(&a, sleeper) == 0);
    assert(fcntl(lifecycle_wake_fd(), F_GETFD) & FD_CLOEXEC);
    while (!g_waiting)
        usleep(1000);
    time_t start = time(NULL);
    lifecycle_wake_workers();
    pthread_join(a, NULL);
    assert(lifecycle_start_worker(&b, sleeper) == 0); /* one that looks later is woken too */
    pthread_join(b, NULL);
    assert(time(NULL) - start <= 2);

    printf("test_daemon_idle: ok\n");
    return 0;
}
