#include "wifi_epdg_login.h"
#include "wifi_calling.h"
#include "radio_power.h"
#include "radio_state.h"
#include "platform_clock.h"
#include "platform_lifecycle.h"
#include "platform_log.h"
#include "platform_pps.h"
#include "platform_proc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LOGIN_POLL_SEC 30
#define LOGIN_LINES 6           /* read per poll; a login takes up to 30 s, so few come between two polls */
#define FAILED_LOGINS 3         /* in a row with no answer, or refused with the same notify */
#define STALE_NOTIFY 36         /* INTERNAL_ADDRESS_FAILURE */
#define STALE_REFUSALS 2
#define RADIO_CYCLES 2          /* until a tunnel comes up */
#define RADIO_CYCLE_GAP_SEC 300

/* iked runs with -v3: "Session timeout" is a login the gateway never answered (3 sends, 30 s), and
   "[Status] Notification=N" one it refused with IKE notify N. tail -n is LOGIN_LINES. */
#define LOGIN_CMD                                                                                                   \
    "PATH=/bin:/usr/bin:/sbin:/usr/sbin:$PATH; slog2info -b iked 2>/dev/null | "                                    \
    "grep -E 'Session timeout|Notification=' | tail -n 6"

/* Moves past the line at p. */
static const char *next_line(const char *p)
{
    const char *end = strchr(p, '\n');
    return end ? end + 1 : p + strlen(p);
}

int wifi_epdg_login_parse(const char *slog, char *last_seen, size_t last_seen_len, int *events, int max_events)
{
    const char *start = slog;
    int n = 0;

    /* After the newest line stamped last_seen; from the top when that line has gone out of the text. */
    for (const char *line = slog; last_seen[0] && *line; line = next_line(line))
    {
        if (strncmp(line, last_seen, EPDG_STAMP_LEN) == 0)
            start = next_line(line);
    }

    for (const char *line = start; *line; line = next_line(line))
    {
        char text[256];
        snprintf(text, sizeof(text), "%.*s", (int)strcspn(line, "\n"), line);
        const char *notify = strstr(text, "Notification=");
        int event = notify ? atoi(notify + strlen("Notification=")) : -1;

        if (strlen(text) < EPDG_STAMP_LEN)
            continue;
        if (strstr(text, "Session timeout"))
            event = 0;
        else if (event <= 0 || event >= 16384)
            continue; /* not a login result: IKE numbers its status notifies from 16384 */
        snprintf(last_seen, last_seen_len, "%.*s", EPDG_STAMP_LEN, text);
        if (n < max_events)
            events[n++] = event;
    }
    return n;
}

void wifi_epdg_login_check(int tunnel_up)
{
    static time_t last_poll = 0;
    static time_t last_cycle = 0;
    static int primed = 0;
    static char last_seen[EPDG_STAMP_LEN + 1];
    static int timeouts = 0;       /* logins in a row the gateway never answered */
    static int refused = 0;        /* logins in a row refused with refused_notify */
    static int refused_notify = 0;
    static int cycles_left = RADIO_CYCLES;

    if (!g_wifi_calling)
        return;
    if (tunnel_up)
    {
        timeouts = 0;
        refused = 0;
        cycles_left = RADIO_CYCLES;
        wifi_calling_note_answered();
        return;
    }

    time_t now = monotonic_sec();
    if (last_poll != 0 && now - last_poll < LOGIN_POLL_SEC)
        return;
    last_poll = now;
    if (!pps_attr_contains(NET_STATUS_PATH, "default_interface", "bcm"))
        return;

    char out[2048];
    int events[LOGIN_LINES];
    if (run_cmd_capture(LOGIN_CMD, out, sizeof(out)) < 0)
        return;
    int n = wifi_epdg_login_parse(out, last_seen, sizeof(last_seen), events, LOGIN_LINES);
    /* The first poll only marks where this start begins: older lines must not act again after a restart. */
    if (!primed)
    {
        primed = 1;
        n = 0;
    }
    for (int i = 0; i < n; i++)
    {
        if (events[i] == 0)
        {
            timeouts++;
            refused = 0;
            log_msg("[BBE] EPDG_LOGIN: no answer from the gateway (%d in a row)", timeouts);
            continue;
        }
        timeouts = 0;
        refused = events[i] == refused_notify ? refused + 1 : 1;
        refused_notify = events[i];
        log_msg("[BBE] EPDG_LOGIN: refused, notify %d (%d in a row)", refused_notify, refused);
    }

    /* Checked on every poll, so an action held back by a call comes after it. */
    if (!pps_attr_contains("/pps/services/phone/public/status", "phone_state", "idle"))
        return;

    /* While a login runs, cellular-control holds bearer notifications for 600 ms and misses the "ready" of a new
       voice bearer, so a VoLTE call on LTE fails with 580 after 8 s; a gateway that never answers keeps the phone
       there for 30 s per login. One that has answered this phone before is left on: its silence is the Wi-Fi's. */
    /* A gateway that refuses them all does the same (Vietnamobile); with notify 36 the radio cycles below go first. */
    int refused_for_good = refused >= FAILED_LOGINS && (refused_notify != STALE_NOTIFY || cycles_left == 0);
    if ((timeouts >= FAILED_LOGINS || refused_for_good) && !wifi_calling_answered())
    {
        wifi_calling_pause();
        log_msg("[BBE] WIFI_CALLING: paused, the gateway %s %d logins; back after a reboot or when the "
                "switch is set again", refused_for_good ? "refused" : "did not answer",
                refused_for_good ? refused : timeouts);
        lifecycle_request_restart();
        timeouts = 0;
        refused = 0;
        return;
    }

    /* Notify 36 on one carrier: the login asked for an LTE address that is no longer the live one, and a radio
       off/on gives a fresh one. The budget is for a gateway that refuses every login with 36 for another reason. */
    if (refused_notify == STALE_NOTIFY && refused >= STALE_REFUSALS && cycles_left > 0 &&
        (last_cycle == 0 || now - last_cycle >= RADIO_CYCLE_GAP_SEC) &&
        !pps_attr_contains(PPS_RADIO_PATH, "power_status", "OFF"))
    {
        log_msg("[BBE] EPDG_ADDRESS: %d logins refused with notify 36, radio off and on for a fresh address", refused);
        last_cycle = now;
        cycles_left--;
        refused = 0;
        radio_power_off();
        radio_power_on();
    }
}
