/* Run with `make test`. Builds radio_gps.c against a fake phone and clock. */
#include <assert.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* The real header needs QNX's slog2. */
#define PLATFORM_LOG_H
void log_msg(const char *fmt, ...);

#define RESET_FD 6
#define CONTROL_FD 7

static time_t g_now = 100000;
static int g_switch = 1, g_no_object = 1, g_control_fails, g_in_call;
static int g_unread;  /* publishes of the reset object not read yet */
static int g_running; /* the session qct_rrm replayed */
static int g_requests, g_control_open;
static char g_log[4096];

static int fake_clock(struct timespec *ts)
{
    ts->tv_sec = g_now;
    ts->tv_nsec = 0;
    return 0;
}
static int fake_open(const char *path, int flags)
{
    if (strcmp(path, "/pps/services/radioctrl/modem0/ssr/ssr_status?delta") == 0)
    {
        assert((flags & O_ACCMODE) == O_RDONLY && (flags & O_NONBLOCK));
        g_unread = 1; /* a new reader gets what the object holds */
        return g_no_object ? -1 : RESET_FD;
    }
    assert(strcmp(path, "/pps/services/geolocation/control") == 0 && (flags & O_ACCMODE) == O_RDWR);
    if (g_control_fails)
        return -1;
    g_control_open++;
    return CONTROL_FD;
}
static ssize_t fake_read(int fd, void *buf, size_t n)
{
    static const char text[] = "@ssr_status\nEVENT::4\nSSR_ID::259\n";
    assert(fd == RESET_FD && n >= sizeof(text));
    if (!g_unread)
        return -1;
    g_unread--;
    memcpy(buf, text, sizeof(text) - 1);
    return sizeof(text) - 1;
}
static int fake_close(int fd)
{
    assert(fd == CONTROL_FD);
    g_control_open--;
    return 0;
}
#define clock_gettime(id, ts) fake_clock(ts)
#define sleep(seconds) ((void)(g_now += (seconds)))
#define open(path, flags) fake_open(path, flags)
#define read(fd, buf, n) fake_read(fd, buf, n)
#define close(fd) fake_close(fd)
#include "../src/radio_gps.c"
#undef clock_gettime
#undef sleep
#undef open
#undef read
#undef close

bool switch_on(switch_id_t id, int carrier_id)
{
    (void)carrier_id;
    assert(id == SWITCH_GPS_RELEASE);
    return g_switch;
}

int pps_attr_contains(const char *path, const char *attr, const char *expected)
{
    (void)path;
    assert(strcmp(attr, "phone_state") == 0 && strcmp(expected, "idle") == 0);
    return !g_in_call;
}

int write_all(int fd, const void *buf, size_t len)
{
    assert(fd == CONTROL_FD && len == strlen(buf));
    if (strncmp(buf, "msg::location\n", 14) == 0)
        g_requests++;
    else
    {
        assert(strncmp(buf, "msg::cancel\n", 12) == 0);
        g_running = 0;
    }
    return 0;
}

void log_msg(const char *fmt, ...)
{
    va_list ap;
    size_t n = strlen(g_log);
    va_start(ap, fmt);
    vsnprintf(g_log + n, sizeof(g_log) - n, fmt, ap);
    va_end(ap);
}

/* The monitor's passes, every 5 s; returns how many requests they sent. */
static int run(int seconds)
{
    int before = g_requests;
    for (time_t end = g_now + seconds; g_now < end; g_now += 5)
        radio_gps_check();
    assert(g_control_open == 0);
    return g_requests - before;
}

static void modem_reset(void)
{
    g_unread += 4; /* shutdown, down, starting, up */
    g_running = 1;
}

int main(void)
{
    /* The object is missing, then appears; what it holds at first is not a reset. */
    assert(run(300) == 0);
    g_no_object = 0;
    assert(run(1000) == 0 && g_log[0] == '\0');

    /* A reset: one request, a minute later. */
    modem_reset();
    assert(run(55) == 0);
    assert(run(1000) == 1 && !g_running);
    assert(strstr(g_log, "GPS_RELEASE: modem reset"));

    /* A second reset within the minute starts the wait again. */
    modem_reset();
    assert(run(30) == 0);
    modem_reset();
    assert(run(55) == 0);
    assert(run(1000) == 1 && !g_running);

    /* During a call it waits for the end of the call. */
    modem_reset();
    g_in_call = 1;
    assert(run(1000) == 0 && g_running);
    g_in_call = 0;
    assert(run(10) == 1 && !g_running);

    /* Switched off: nothing. */
    g_switch = 0;
    modem_reset();
    assert(run(1000) == 0);
    g_switch = 1;
    assert(run(1000) == 1);

    /* No location_manager: logged, not repeated. */
    g_control_fails = 1;
    modem_reset();
    assert(run(1000) == 0 && strstr(g_log, "GPS_RELEASE_FAILED"));
    g_control_fails = 0;
    assert(run(1000) == 0);

    puts("radio_gps: ok");
    return 0;
}
