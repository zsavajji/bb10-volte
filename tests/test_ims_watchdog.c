/* Host test for the stuck-text check in src/ims_watchdog.c: when it kills ims_rrm, and when it must not. */
#include <assert.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>

static int g_kills;
static int fake_kill(pid_t pid, int sig)
{
    assert(pid == 77 && sig == SIGKILL);
    g_kills++;
    return 0;
}
#define kill fake_kill
#define monotonic_sec real_monotonic_sec
#include "platform_clock.h"
#undef monotonic_sec
static time_t g_now = 1000;
static time_t monotonic_sec(void) { return g_now; }
#define PLATFORM_LOG_H
void log_msg(const char *format, ...);
#include "../src/ims_watchdog.c"

static const char *g_object; /* NULL: not published */
static int g_call, g_registered = 1, g_pid = 77;
int read_file(const char *path, char *buf, size_t max_len)
{
    assert(strcmp(path, "/pps/services/cellular/sms/status") == 0);
    if (!g_object)
        return -1;
    snprintf(buf, max_len, "%s", g_object);
    return (int)strlen(buf);
}
int dial_call_active(void) { return g_call; }
int ims_status_registered(void) { return g_registered; }
pid_t find_pid_by_name(const char *name, int full) { (void)name, (void)full; return g_pid; }
void log_msg(const char *format, ...) { (void)format; }

/* One pass every 5 s, as the monitor does, showing this object. Returns the kills. */
static int passes(const char *object, int seconds)
{
    int before = g_kills;
    g_object = object;
    for (int t = 0; t < seconds; t += 5, g_now += 5)
        ims_watchdog_check_sms();
    return g_kills - before;
}

#define IDLE "@status\nmessageId:n:1\nsmsServiceBusy:b:false\nstatsMoMessageSuccessCount:n:0\n"
#define BUSY(id) "@status\nmessageId:n:" #id "\nsmsServiceBusy:b:true\nstatsMoMessageSuccessCount:n:0\n"

int main(void)
{
    assert(passes(NULL, 100) == 0 && !ims_watchdog_sms_pending());
    assert(passes(IDLE, 100) == 0 && !ims_watchdog_sms_pending());

    /* Killed once, 35 to 45 s after the text was sent, and only once while nothing changes. */
    assert(passes(BUSY(2), 35) == 0 && ims_watchdog_sms_pending());
    assert(passes(BUSY(2), 5) == 1);
    assert(passes(BUSY(2), 600) == 0);
    assert(passes(IDLE, 5) == 0 && !ims_watchdog_sms_pending());

    /* A text that is answered in time, and a long run of texts sent one after the other. */
    assert(passes(BUSY(3), 30) == 0 && passes(IDLE, 60) == 0);
    for (int i = 0; i < 20; i++)
        assert(passes(BUSY(4), 10) == 0 && passes(BUSY(5), 10) == 0);
    assert(passes(IDLE, 5) == 0);

    /* The next stuck text counts again. */
    assert(passes(BUSY(6), 40) == 1 && passes(IDLE, 5) == 0);

    /* Not in a call, not while IMS is down or ims_rrm is gone; as soon as that ends. */
    g_call = 1;
    assert(passes(BUSY(7), 100) == 0);
    g_call = 0, g_registered = 0;
    assert(passes(BUSY(7), 100) == 0);
    g_registered = 1, g_pid = 0;
    assert(passes(BUSY(7), 100) == 0);
    g_pid = 77;
    assert(passes(BUSY(7), 5) == 1);

    puts("test_ims_watchdog: OK");
    return 0;
}
