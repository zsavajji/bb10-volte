/* Event log, checks and the fork-per-scenario runner shared by test_daemon_startup.c and
   test_daemon_monitor.c. Every effect on the outside world is recorded as one event line. */
#ifndef DAEMON_FAKE_H
#define DAEMON_FAKE_H

#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <poll.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* The real header needs QNX's slog2. */
#define PLATFORM_LOG_H
#define LOG_VERBOSE(...) ((void)0)
void log_msg(const char *fmt, ...);
void bbe_exit_fail(const char *err_msg, int code);
void init_slog2_logging(const char *app_name);
extern int g_verbose;

#define MAX_EV 400
static char g_ev[MAX_EV][512];
static int g_nev;

static void ev(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    if (g_nev < MAX_EV)
        vsnprintf(g_ev[g_nev++], sizeof(g_ev[0]), fmt, ap);
    va_end(ap);
}

/* Event text with each newline shown as \n. */
static const char *esc(const char *s)
{
    static char b[4][512];
    static int k;
    char *o = b[k++ & 3];
    size_t n = 0;
    for (; *s && n < 500; s++)
    {
        if (*s == '\n')
            o[n++] = '\\', o[n++] = 'n';
        else
            o[n++] = *s;
    }
    o[n] = '\0';
    return o;
}

static void dump_events(const char *title, const char *const *list, int n)
{
    fprintf(stderr, "  %s:\n", title);
    for (int i = 0; i < n; i++)
        fprintf(stderr, "    %2d: [%s]\n", i, list[i]);
}

static void expect_events_at(const char *file, int line, const char *const *want)
{
    int n = 0;
    while (want[n])
        n++;
    int bad = n != g_nev;
    for (int i = 0; !bad && i < n; i++)
        bad = strcmp(g_ev[i], want[i]) != 0;
    if (!bad)
        return;
    fprintf(stderr, "FAIL %s:%d: events differ\n", file, line);
    const char *got[MAX_EV];
    for (int i = 0; i < g_nev; i++)
        got[i] = g_ev[i];
    dump_events("expected", want, n);
    dump_events("got", got, g_nev);
    _exit(1);
}
#define EXPECT_EVENTS(...) \
    do { const char *const want_[] = {__VA_ARGS__, NULL}; expect_events_at(__FILE__, __LINE__, want_); } while (0)

#define EXPECT_NONE() \
    do { const char *const none_[] = {NULL}; expect_events_at(__FILE__, __LINE__, none_); } while (0)

static void check_int_at(const char *file, int line, const char *what, long got, long want)
{
    if (got == want)
        return;
    fprintf(stderr, "FAIL %s:%d: %s: expected %ld, got %ld\n", file, line, what, want, got);
    _exit(1);
}
#define CHECK_INT(what, got, want) check_int_at(__FILE__, __LINE__, what, (long)(got), (long)(want))

static void check_str_at(const char *file, int line, const char *what, const char *got, const char *want)
{
    if (got == want || (got && want && strcmp(got, want) == 0))
        return;
    fprintf(stderr, "FAIL %s:%d: %s\n  expected: [%s]\n  got:      [%s]\n", file, line, what,
            want ? want : "(absent)", got ? got : "(absent)");
    _exit(1);
}
#define CHECK_STR(what, got, want) check_str_at(__FILE__, __LINE__, what, got, want)

void log_msg(const char *fmt, ...)
{
    char text[500];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    ev("log %s", text);
}

/* exit(), _exit() and bbe_exit_fail() never return in the daemon: the fakes jump back here. */
static jmp_buf g_exit_jmp;

void bbe_exit_fail(const char *err_msg, int code)
{
    ev("exit_fail %s %d", err_msg, code);
    longjmp(g_exit_jmp, 1);
}

/* Every scenario runs in its own process: statics of the file under test, getopt's state and
   signal handlers start fresh each time. */
static int g_failed, g_run;
static void run(const char *name, void (*fn)(void))
{
    fflush(stdout);
    fflush(stderr);
    pid_t p = fork();
    if (p == 0)
    {
        fn();
        _exit(0);
    }
    int st = 0;
    waitpid(p, &st, 0);
    g_run++;
    if (st != 0)
    {
        printf("FAIL %s\n", name);
        g_failed++;
    }
}
#define RUN(fn) run(#fn, fn)

#endif /* DAEMON_FAKE_H */
