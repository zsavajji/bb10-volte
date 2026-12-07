/* Shared scaffolding of test_patched_binaries.c, test_ims_status.c, test_daemon_stats.c and
   test_carrier_list_refresh.c: an event log (every effect on the outside world is one line, a
   scenario's list is compared whole), value checks, a stdout capture, and one forked child per
   scenario so the statics of the file under test start fresh and are never touched by the test. */
#ifndef CHECK_FAKE_H
#define CHECK_FAKE_H

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

/* The real header needs QNX's slog2. */
#define PLATFORM_LOG_H
void log_msg(const char *fmt, ...);
static void ev_verbose(const char *fmt, ...);
#define LOG_VERBOSE(...) ev_verbose(__VA_ARGS__)

#define MAX_EV 200
static char g_ev[MAX_EV][700];
static int g_nev;

static void ev(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    if (g_nev < MAX_EV)
        vsnprintf(g_ev[g_nev++], sizeof(g_ev[0]), fmt, ap);
    va_end(ap);
}

void log_msg(const char *fmt, ...)
{
    char text[600];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    ev("log %s", text);
}

static void ev_verbose(const char *fmt, ...)
{
    char text[600];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    ev("verbose %s", text);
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
    {
        g_nev = 0; /* a scenario can check several stretches */
        return;
    }
    fprintf(stderr, "FAIL %s:%d: events differ\n", file, line);
    const char *got[MAX_EV];
    for (int i = 0; i < g_nev; i++)
        got[i] = g_ev[i];
    dump_events("expected", want, n);
    dump_events("got", got, g_nev);
    _exit(1);
}
#define EXPECT_EVENTS(...)                                                                                          \
    do                                                                                                              \
    {                                                                                                               \
        const char *const want_[] = {__VA_ARGS__, NULL};                                                            \
        expect_events_at(__FILE__, __LINE__, want_);                                                                \
    } while (0)
#define EXPECT_NO_EVENTS()                                                                                          \
    do                                                                                                              \
    {                                                                                                               \
        const char *const want_[] = {NULL};                                                                         \
        expect_events_at(__FILE__, __LINE__, want_);                                                                \
    } while (0)

static void check_str_at(const char *file, int line, const char *what, const char *got, const char *want)
{
    if (got == want || (got && want && strcmp(got, want) == 0))
        return;
    fprintf(stderr, "FAIL %s:%d: %s\n  expected: [%s]\n  got:      [%s]\n", file, line, what,
            want ? want : "(absent)", got ? got : "(absent)");
    _exit(1);
}
#define CHECK_STR(what, got, want) check_str_at(__FILE__, __LINE__, what, got, want)

static void check_int_at(const char *file, int line, const char *what, long got, long want)
{
    if (got == want)
        return;
    fprintf(stderr, "FAIL %s:%d: %s: expected %ld, got %ld\n", file, line, what, want, got);
    _exit(1);
}
#define CHECK_INT(what, got, want) check_int_at(__FILE__, __LINE__, what, (long)(got), (long)(want))

/* stdout of the code under test, as text. */
static char g_cap[8192];
static int g_cap_saved = -1;
static FILE *g_cap_file;

static void cap_begin(void)
{
    fflush(stdout);
    g_cap_file = tmpfile();
    g_cap_saved = dup(1);
    dup2(fileno(g_cap_file), 1);
}

static const char *cap_end(void)
{
    fflush(stdout);
    dup2(g_cap_saved, 1);
    close(g_cap_saved);
    rewind(g_cap_file);
    size_t n = fread(g_cap, 1, sizeof(g_cap) - 1, g_cap_file);
    g_cap[n] = '\0';
    fclose(g_cap_file);
    return g_cap;
}

/* Every scenario runs in its own process. */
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

#endif /* CHECK_FAKE_H */
