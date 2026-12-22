/* Host test for src/wifi_epdg_login.c: the parser of iked's slog lines, and the monitor check that logs each failed
 * ePDG login, pauses Wi-Fi calling after a gateway that never answered and cycles the radio after notify 36.
 * The neighbours are fakes; iked's log is a text the scenario appends to, read back through `tail -n 6` like the
 * real command. Effects (logs, pause, radio, restart) are events; each scenario runs in its own process.
 *
 * Build and run (from the repo root):
 *   cc -std=gnu99 -Wall -Wno-unused-function -Isrc -Itests/qnx tests/test_wifi_epdg_login.c -o build/test_wifi_epdg_login && ./build/test_wifi_epdg_login
 */
#include "check_fake.h"

#include <time.h>

#define PLATFORM_CLOCK_H
static time_t g_now = 1000;
static time_t monotonic_sec(void) { return g_now; }

#include "../src/wifi_epdg_login.c"

/* ---- Fake neighbours ---- */
int g_wifi_calling;
static int g_answered;  /* a tunnel came up on this phone before */
static int g_wifi = 1;  /* Wi-Fi is the default interface */
static int g_idle = 1;  /* no call */
static int g_radio_off;
static int g_polls;     /* slog2info runs */
static char g_cmd[512];
static char g_slog[8192];
static int g_stamp;     /* seconds into the hour of the next iked line */

bool wifi_calling_answered(void) { return g_answered; }
void wifi_calling_pause(void) { ev("pause"); }
void wifi_calling_note_answered(void) { ev("note_answered"); }
void radio_power_off(void) { ev("radio off"); }
int radio_power_on(void)
{
    ev("radio on");
    return 1;
}
void lifecycle_request_restart(void) { ev("restart"); }

int pps_attr_contains(const char *path, const char *attr, const char *val)
{
    if (strcmp(path, NET_STATUS_PATH) == 0 && strcmp(attr, "default_interface") == 0 && strcmp(val, "bcm") == 0)
        return g_wifi;
    if (strcmp(path, "/pps/services/phone/public/status") == 0 && strcmp(attr, "phone_state") == 0 &&
        strcmp(val, "idle") == 0)
        return g_idle;
    if (strcmp(path, PPS_RADIO_PATH) == 0 && strcmp(attr, "power_status") == 0 && strcmp(val, "OFF") == 0)
        return g_radio_off;
    fprintf(stderr, "FAIL: unexpected PPS query %s %s %s\n", path, attr, val);
    _exit(1);
}

/* The newest 6 lines of iked's log, as `| tail -n 6` gives them. */
int run_cmd_capture(const char *cmd, char *out, size_t max_len)
{
    g_polls++;
    snprintf(g_cmd, sizeof(g_cmd), "%s", cmd);
    const char *end = g_slog + strlen(g_slog), *p = end;
    for (int lines = 0; p > g_slog; p--)
    {
        if (p != end && p[-1] == '\n' && ++lines == 6)
            break; /* p starts the 6th line from the end */
    }
    snprintf(out, max_len, "%s", p);
    return (int)strlen(out);
}

static void iked(const char *msg)
{
    size_t used = strlen(g_slog);
    snprintf(g_slog + used, sizeof(g_slog) - used,
             "Dec 18 23:%02d:%02d.251                  iked.22007946          iked_logger      0  %s\n", g_stamp / 60,
             g_stamp % 60, msg);
    g_stamp += 30;
}
#define TIMEOUT() iked("Session timeout")
#define REFUSED(n) iked("[Status] Notification=" #n)

static int g_tunnel;
static void tick(int sec)
{
    g_now += sec;
    wifi_epdg_login_check(g_tunnel);
}

#define NO_ANSWER(n) "log [BBE] EPDG_LOGIN: no answer from the gateway (" #n " in a row)"
#define REFUSAL(notify, n) "log [BBE] EPDG_LOGIN: refused, notify " #notify " (" #n " in a row)"
#define PAUSED "pause", "log [BBE] WIFI_CALLING: paused, the gateway did not answer 3 logins; back after a reboot or when the switch is set again", "restart"
#define PAUSED_REFUSED "pause", "log [BBE] WIFI_CALLING: paused, the gateway refused 3 logins; back after a reboot or when the switch is set again", "restart"
#define CYCLE "log [BBE] EPDG_ADDRESS: 2 logins refused with notify 36, radio off and on for a fresh address", "radio off", "radio on"

/* The first poll after the start only marks the newest line. */
static void prime(void)
{
    g_wifi_calling = 1;
    iked("LOGGING IN");
    TIMEOUT();
    TIMEOUT();
    TIMEOUT(); /* from before this start: not counted */
    tick(0);
    CHECK_INT("polls", g_polls, 1);
    EXPECT_NO_EVENTS();
}

/* ====================================================================================== */
/* The parser                                                                             */
/* ====================================================================================== */
#define L1 "Dec 18 23:42:29.251                  iked.22007946          iked_logger      0  LOGGING IN\n"
#define L2 "Dec 18 23:42:59.293                  iked.22007946          iked_logger      0  Session timeout\n"
#define L3 "Dec 18 16:04:42.609                  iked.22007946          iked_logger      0  [Status] Notification=36\n"
#define L4 "Dec 18 20:13:13.076                  iked.22007946          iked_logger      0  [Status] Notification=24\n"

static void t_parse(void)
{
    char seen[EPDG_STAMP_LEN + 1] = "";
    int ev_[8];

    /* No mark yet: every result counts, in log order; the line that is not a result is skipped. */
    CHECK_INT("all", wifi_epdg_login_parse(L1 L2 L3 L4, seen, sizeof(seen), ev_, 8), 3);
    CHECK_INT("timeout", ev_[0], 0);
    CHECK_INT("notify 36", ev_[1], 36);
    CHECK_INT("notify 24", ev_[2], 24);
    CHECK_STR("newest", seen, "Dec 18 20:13:13.076");

    /* The mark found: only what follows it. */
    snprintf(seen, sizeof(seen), "Dec 18 23:42:59.293");
    CHECK_INT("after", wifi_epdg_login_parse(L1 L2 L3 L4, seen, sizeof(seen), ev_, 8), 2);
    CHECK_INT("first after", ev_[0], 36);
    CHECK_INT("second after", ev_[1], 24);
    CHECK_STR("moved", seen, "Dec 18 20:13:13.076");

    /* The mark on the last line: nothing new, and it stays. */
    CHECK_INT("nothing new", wifi_epdg_login_parse(L1 L2 L3 L4, seen, sizeof(seen), ev_, 8), 0);
    CHECK_STR("kept", seen, "Dec 18 20:13:13.076");

    /* The mark has gone out of the text: everything counts again. */
    snprintf(seen, sizeof(seen), "Dec 18 01:00:00.000");
    CHECK_INT("wrapped out", wifi_epdg_login_parse(L2 L3, seen, sizeof(seen), ev_, 8), 2);
    CHECK_STR("from the text", seen, "Dec 18 16:04:42.609");

    /* Mixed, more than fit: the first max_events, and the mark still moves to the newest line. */
    seen[0] = '\0';
    CHECK_INT("cut", wifi_epdg_login_parse(L3 L2 L3 L2 L4, seen, sizeof(seen), ev_, 3), 3);
    CHECK_INT("cut 0", ev_[0], 36);
    CHECK_INT("cut 1", ev_[1], 0);
    CHECK_INT("cut 2", ev_[2], 36);
    CHECK_STR("newest of all", seen, "Dec 18 20:13:13.076");

    /* Empty text, a short line, a last line without a newline, a notify that is not a number. */
    seen[0] = '\0';
    CHECK_INT("empty", wifi_epdg_login_parse("", seen, sizeof(seen), ev_, 8), 0);
    CHECK_STR("still unset", seen, "");
    CHECK_INT("short", wifi_epdg_login_parse("Session timeout\n", seen, sizeof(seen), ev_, 8), 0);
    CHECK_INT("no notify number",
              wifi_epdg_login_parse("Dec 18 20:13:13.076  iked  0  Notification=x\n", seen, sizeof(seen), ev_, 8), 0);
    CHECK_INT("status notify",
              wifi_epdg_login_parse("Dec 18 20:13:13.076  iked  0  Notification=16390\n", seen, sizeof(seen), ev_, 8), 0);
    CHECK_STR("status notify leaves the stamp", seen, "");
    CHECK_INT("no newline", wifi_epdg_login_parse("Dec 18 20:13:13.076  iked  0  Session timeout", seen, sizeof(seen), ev_, 8), 1);
    CHECK_INT("timeout", ev_[0], 0);
    EXPECT_NO_EVENTS();
}

/* ====================================================================================== */
/* The check                                                                              */
/* ====================================================================================== */
static void t_command(void)
{
    prime();
    CHECK_STR("command", g_cmd,
              "PATH=/bin:/usr/bin:/sbin:/usr/sbin:$PATH; slog2info -b iked 2>/dev/null | "
              "grep -E 'Session timeout|Notification=' | tail -n 6");
}

static void t_first_poll_primes(void)
{
    prime();
    tick(30);
    EXPECT_NO_EVENTS();
    TIMEOUT();
    tick(30);
    EXPECT_EVENTS(NO_ANSWER(1));
}

static void t_silent_gateway_paused(void)
{
    prime();
    TIMEOUT();
    tick(30);
    TIMEOUT();
    tick(30);
    EXPECT_EVENTS(NO_ANSWER(1), NO_ANSWER(2));
    TIMEOUT();
    tick(30);
    EXPECT_EVENTS(NO_ANSWER(3), PAUSED);

    /* The streak starts over (the restart that follows would start it over too). */
    TIMEOUT();
    tick(30);
    EXPECT_EVENTS(NO_ANSWER(1));
}

static void t_silent_gateway_answered_before(void)
{
    /* A gateway that has answered this phone: its silence is the Wi-Fi's, so only logged. */
    g_answered = 1;
    prime();
    for (int i = 0; i < 4; i++)
    {
        TIMEOUT();
        tick(30);
    }
    EXPECT_EVENTS(NO_ANSWER(1), NO_ANSWER(2), NO_ANSWER(3), NO_ANSWER(4));
}

static void t_two_results_in_one_poll(void)
{
    prime();
    TIMEOUT();
    TIMEOUT();
    TIMEOUT();
    tick(30);
    EXPECT_EVENTS(NO_ANSWER(1), NO_ANSWER(2), NO_ANSWER(3), PAUSED);
}

static void t_refusal_breaks_timeouts(void)
{
    prime();
    TIMEOUT();
    TIMEOUT();
    REFUSED(24);
    TIMEOUT();
    tick(30);
    EXPECT_EVENTS(NO_ANSWER(1), NO_ANSWER(2), REFUSAL(24, 1), NO_ANSWER(1));
}

static void t_stale_address(void)
{
    /* Koodo: the gateway has given a tunnel before, so its refusals never pause Wi-Fi calling. */
    g_answered = 1;
    prime();
    REFUSED(36);
    tick(30);
    EXPECT_EVENTS(REFUSAL(36, 1));
    REFUSED(36);
    tick(30);
    EXPECT_EVENTS(REFUSAL(36, 2), CYCLE);

    /* Within 300 s of the cycle: none. */
    REFUSED(36);
    REFUSED(36);
    tick(30);
    EXPECT_EVENTS(REFUSAL(36, 1), REFUSAL(36, 2));
    tick(239);
    EXPECT_NO_EVENTS();
    tick(31); /* 300 s after the first: the second and last of the budget */
    EXPECT_EVENTS(CYCLE);

    /* Budget spent. */
    REFUSED(36);
    REFUSED(36);
    tick(400);
    EXPECT_EVENTS(REFUSAL(36, 1), REFUSAL(36, 2));
    REFUSED(36);
    tick(400);
    EXPECT_EVENTS(REFUSAL(36, 3));

    /* A tunnel gives it back. */
    g_tunnel = 1;
    tick(5);
    EXPECT_EVENTS("note_answered");
    g_tunnel = 0;
    REFUSED(36);
    tick(30);
    REFUSED(36);
    tick(30);
    EXPECT_EVENTS(REFUSAL(36, 1), REFUSAL(36, 2), CYCLE);
}

static void t_stale_address_other_notify(void)
{
    /* Only 36, and only in a row: another notify or a timeout in between starts the count over. */
    prime();
    REFUSED(36);
    REFUSED(24);
    REFUSED(36);
    TIMEOUT();
    REFUSED(36);
    tick(30);
    EXPECT_EVENTS(REFUSAL(36, 1), REFUSAL(24, 1), REFUSAL(36, 1), NO_ANSWER(1), REFUSAL(36, 1));
    REFUSED(24);
    REFUSED(24);
    REFUSED(24);
    tick(30);
    EXPECT_EVENTS(REFUSAL(24, 1), REFUSAL(24, 2), REFUSAL(24, 3), PAUSED_REFUSED);
}

static void t_refusing_gateway_paused(void)
{
    /* Vietnamobile: notify 36 every time. Both radio cycles first, then the pause; during a call it waits. */
    prime();
    for (int i = 0; i < 2; i++)
    {
        REFUSED(36);
        REFUSED(36);
        tick(300);
        EXPECT_EVENTS(REFUSAL(36, 1), REFUSAL(36, 2), CYCLE);
    }
    REFUSED(36);
    REFUSED(36);
    tick(300);
    EXPECT_EVENTS(REFUSAL(36, 1), REFUSAL(36, 2));
    g_idle = 0;
    REFUSED(36);
    tick(30);
    EXPECT_EVENTS(REFUSAL(36, 3));
    g_idle = 1;
    tick(30);
    EXPECT_EVENTS(PAUSED_REFUSED);
    tick(30); /* the count starts over */
    EXPECT_NO_EVENTS();
}

static void t_refusing_gateway_waits_for_cycles(void)
{
    /* Many refusals within the 300 s between cycles: no pause while a cycle is still to come. */
    prime();
    REFUSED(36);
    REFUSED(36);
    tick(30);
    EXPECT_EVENTS(REFUSAL(36, 1), REFUSAL(36, 2), CYCLE);
    REFUSED(36);
    REFUSED(36);
    REFUSED(36);
    REFUSED(36);
    tick(30);
    EXPECT_EVENTS(REFUSAL(36, 1), REFUSAL(36, 2), REFUSAL(36, 3), REFUSAL(36, 4));
}

static void t_refusing_gateway_answered_before(void)
{
    g_answered = 1;
    prime();
    for (int i = 0; i < 4; i++)
        REFUSED(24);
    tick(30);
    EXPECT_EVENTS(REFUSAL(24, 1), REFUSAL(24, 2), REFUSAL(24, 3), REFUSAL(24, 4));
}

static void t_stale_address_radio_off(void)
{
    prime();
    g_radio_off = 1;
    REFUSED(36);
    REFUSED(36);
    tick(30);
    EXPECT_EVENTS(REFUSAL(36, 1), REFUSAL(36, 2));
    g_radio_off = 0;
    tick(30);
    EXPECT_EVENTS(CYCLE);
}

static void t_nothing_during_call(void)
{
    prime();
    g_idle = 0;
    TIMEOUT();
    TIMEOUT();
    TIMEOUT();
    tick(30);
    EXPECT_EVENTS(NO_ANSWER(1), NO_ANSWER(2), NO_ANSWER(3));
    tick(30);
    EXPECT_NO_EVENTS();
    g_idle = 1;
    tick(30);
    EXPECT_EVENTS(PAUSED);

    g_idle = 0;
    REFUSED(36);
    REFUSED(36);
    tick(30);
    EXPECT_EVENTS(REFUSAL(36, 1), REFUSAL(36, 2));
    g_idle = 1;
    tick(30);
    EXPECT_EVENTS(CYCLE);
}

static void t_tunnel_resets_streaks(void)
{
    prime();
    TIMEOUT();
    TIMEOUT();
    tick(30);
    EXPECT_EVENTS(NO_ANSWER(1), NO_ANSWER(2));
    g_tunnel = 1;
    tick(1);
    tick(1); /* noted on every pass while it is up */
    EXPECT_EVENTS("note_answered", "note_answered");
    g_tunnel = 0;
    TIMEOUT();
    tick(30);
    EXPECT_EVENTS(NO_ANSWER(1));
    REFUSED(36);
    tick(30);
    g_tunnel = 1;
    tick(1);
    g_tunnel = 0;
    REFUSED(36);
    tick(30);
    EXPECT_EVENTS(REFUSAL(36, 1), "note_answered", REFUSAL(36, 1));
}

static void t_poll_limits(void)
{
    /* Wi-Fi calling off: nothing at all, not even with a tunnel. */
    g_tunnel = 1;
    tick(0);
    g_tunnel = 0;
    tick(100);
    CHECK_INT("polls", g_polls, 0);
    EXPECT_NO_EVENTS();

    /* At most once per 30 s. */
    prime();
    tick(29);
    CHECK_INT("polls", g_polls, 1);
    tick(1);
    CHECK_INT("polls", g_polls, 2);

    /* Not while Wi-Fi is not the default interface; the results wait for it. */
    g_wifi = 0;
    TIMEOUT();
    tick(30);
    tick(30);
    CHECK_INT("polls", g_polls, 2);
    EXPECT_NO_EVENTS();
    g_wifi = 1;
    tick(30);
    CHECK_INT("polls", g_polls, 3);
    EXPECT_EVENTS(NO_ANSWER(1));
}

static void t_lines_wrapped_out(void)
{
    /* More results than tail -n 6 shows between two polls: the mark is gone, so the 6 shown count. */
    g_answered = 1;
    prime();
    for (int i = 0; i < 7; i++)
        REFUSED(24);
    tick(30);
    EXPECT_EVENTS(REFUSAL(24, 1), REFUSAL(24, 2), REFUSAL(24, 3), REFUSAL(24, 4), REFUSAL(24, 5), REFUSAL(24, 6));
}

int main(void)
{
    RUN(t_parse);
    RUN(t_command);
    RUN(t_first_poll_primes);
    RUN(t_silent_gateway_paused);
    RUN(t_silent_gateway_answered_before);
    RUN(t_two_results_in_one_poll);
    RUN(t_refusal_breaks_timeouts);
    RUN(t_stale_address);
    RUN(t_stale_address_other_notify);
    RUN(t_stale_address_radio_off);
    RUN(t_refusing_gateway_paused);
    RUN(t_refusing_gateway_waits_for_cycles);
    RUN(t_refusing_gateway_answered_before);
    RUN(t_nothing_during_call);
    RUN(t_tunnel_resets_streaks);
    RUN(t_poll_limits);
    RUN(t_lines_wrapped_out);

    if (g_failed)
    {
        fprintf(stderr, "test_wifi_epdg_login: %d of %d scenario(s) failed\n", g_failed, g_run);
        return 1;
    }
    puts("test_wifi_epdg_login: OK");
    return 0;
}
