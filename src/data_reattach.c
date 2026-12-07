#include "data_reattach.h"
#include "platform_paths.h"
#include "ims_registration.h"
#include "daemon_monitor.h"
#include "radio_state.h"
#include "platform_pps.h"
#include "data_dns.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* The network can detach mobile data (EMM cause 10 "implicitly detached", PS domain: the Classic
 * on 2026-11-28 at 18:32:10), and this modem stack then never attaches again. msm0 stays down
 * while LTE, voice and the data switch all read normal, cellular_restarter suspends itself
 * because msm0 has no DNS, and only a radio power cycle brought data back (in 7 s).
 *
 * The signal is msm0 without an IP while the modem still reports LTE data service: DATA_LTE
 * stayed set through the whole outage (network_service 0x0020040a). Bit 0x2000000 is not a data
 * bit: it is the IMS voice bit, which radio_voice_flag.c clears whenever IMS is down, so it is missing
 * on every phone where IMS is not registered.
 * msm0 must have been up since the daemon started, so a SIM with no data plan or a wrong APN
 * never gets a cycle, and neither does any phone where mobile_inet_iface() finds nothing.
 *
 * "msm0" here means the internet APN's interface: mobile_inet_iface() finds it, since it is msm1
 * whenever the ims PDN came up first (the Classic, 2026-11-28). Watching a fixed msm0 there
 * would have watched the ims PDN. */

#define NET_STATUS_PATH "/pps/services/networking/status_public"
#define PHONE_STATUS_PATH "/pps/services/phone/public/status"

#define NET_SERVICE_DATA_LTE 0x200000UL /* as in radio_voice_flag.c */

#define HOLD_SEC 30          /* every condition held this long before a cycle */
#define BOOT_GRACE_SEC 300   /* no cycle this soon after the daemon starts */
#define SECOND_BACKOFF_SEC 120
#define BACKOFF_SEC 300      /* before the third cycle and every later one */
#define UP_RESET_SEC 60      /* msm0 up this long starts the back-off over */
#define VERIFY_SEC 60        /* how long a cycle gets to bring msm0 back */

static time_t monotonic_sec(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec;
}

/* Logs a decision taken while msm0 is down, once until the decision changes. */
static void say(reattach_state_t *st, const reattach_in_t *in, const char *fmt, long n)
{
    char what[64];
    if (st->said == fmt)
        return;
    st->said = fmt;
    snprintf(what, sizeof(what), fmt, n);
    log_msg("[BBE] DATA_REATTACH: internet down, %s (network_service 0x%08lx%s)", what, in->service,
            in->wifi_default ? ", Wi-Fi is the default" : "");
}

reattach_action_t data_reattach_decide(const reattach_in_t *in, reattach_state_t *st, time_t now)
{
    if (!st->start)
        st->start = now;

    if (!in->knob)
    {
        st->hold_since = 0;
        return REATTACH_NONE;
    }

    if (in->inet_up)
    {
        if (st->verifying)
            log_msg("[BBE] DATA_REATTACH: recovered after %lds", (long)(now - st->cycle_end));
        else if (st->said || !st->armed)
            log_msg("[BBE] DATA_REATTACH: internet up");
        st->armed = 1;
        st->verifying = 0;
        st->said = NULL;
        st->hold_since = 0;
        if (!st->up_since)
            st->up_since = now;
        if (st->attempts && now - st->up_since >= UP_RESET_SEC)
        {
            log_msg("[BBE] DATA_REATTACH: up for %ds, back-off reset", UP_RESET_SEC);
            st->attempts = 0;
        }
        return REATTACH_NONE;
    }
    st->up_since = 0;

    if (st->verifying && now - st->cycle_end >= VERIFY_SEC)
    {
        log_msg("[BBE] DATA_REATTACH: still down %ds after the cycle (network_service 0x%08lx)",
                VERIFY_SEC, in->service);
        st->verifying = 0;
    }

    /* A cycle can't help without coverage (no DATA_LTE: limited service), and must never fight
       the user's own switches or drop a call. */
    const char *gate = !in->radio_on                           ? "radio off"
                       : !in->lte                              ? "no LTE"
                       : !(in->service & NET_SERVICE_DATA_LTE) ? "no LTE data service"
                       : !in->data_on                          ? "mobile data off"
                       : !in->phone_idle                       ? "call in progress"
                       : in->stopping                          ? "daemon stopping"
                       : !st->armed                            ? "not up since the daemon started"
                                                               : NULL;
    if (gate)
    {
        st->hold_since = 0;
        say(st, in, gate, 0);
        return REATTACH_NONE;
    }

    if (!st->hold_since)
        st->hold_since = now;
    if (now - st->hold_since < HOLD_SEC)
    {
        say(st, in, "holding %lds", HOLD_SEC);
        return REATTACH_NONE;
    }
    if (now - st->start < BOOT_GRACE_SEC)
    {
        say(st, in, "boot grace, %lds left", (long)(BOOT_GRACE_SEC - (now - st->start)));
        return REATTACH_NONE;
    }
    long backoff = st->attempts == 1 ? SECOND_BACKOFF_SEC : BACKOFF_SEC;
    if (st->attempts && now - st->cycle_end < backoff)
    {
        say(st, in, "back-off, %lds left", (long)(backoff - (now - st->cycle_end)));
        return REATTACH_NONE;
    }

    /* ponytail: retries every 5 minutes for as long as msm0 stays down, so a network that
       refuses data after it worked (a used-up plan) gets a cycle every 5 minutes; cap the
       attempts if that shows up. */
    st->attempts++;
    log_msg("[BBE] DATA_REATTACH: cycling the radio, attempt %d (network_service 0x%08lx%s)",
            st->attempts, in->service, in->wifi_default ? ", Wi-Fi is the default" : "");
    st->hold_since = 0;
    st->said = NULL;
    st->verifying = 1;
    st->cycle_end = now; /* the caller moves it to the end of the cycle */
    return REATTACH_CYCLE_RADIO;
}

static unsigned long network_service(void)
{
    const char *key = "network_service:n:";
    char buf[2048];
    if (read_file(PPS_RADIO_PATH, buf, sizeof(buf)) < 0)
        return 0;
    const char *pos = strstr(buf, key);
    return pos ? strtoul(pos + strlen(key), NULL, 10) : 0;
}

/* The internet APN's interface has an IP. */
static int inet_up(void)
{
    char name[8], text[8192];
    return mobile_inet_iface(name, sizeof(name), text, sizeof(text)) &&
           strstr(text, "\nip_ok::yes\n") != NULL;
}

static void read_down_inputs(reattach_in_t *in)
{
    in->radio_on = pps_check_attribute_contains(PPS_RADIO_PATH, "power_status", "ON");
    in->lte = pps_check_attribute_contains(PPS_RADIO_PATH, "network_technology", "lte");
    in->service = network_service();
    in->data_on = pps_check_attribute_contains(PPS_DATA_PATH, "data_service_mode", "ON");
    in->phone_idle = pps_check_attribute_contains(PHONE_STATUS_PATH, "phone_state", "idle") &&
                     !pps_check_attribute_contains(PHONE_STATUS_PATH, "phone_active", "true");
    in->wifi_default = pps_check_attribute_contains(NET_STATUS_PATH, "default_interface", "bcm");
    in->stopping = g_stop_requested || g_restart_requested || !g_lte_monitor_running;
}

void data_reattach_check(void)
{
    static reattach_state_t st;
    reattach_in_t in;
    char knob[600];

    memset(&in, 0, sizeof(in));
    snprintf(knob, sizeof(knob), "%s/data-reattach", g_data_path);
    in.knob = access(knob, F_OK) == 0;
    /* While all is well this is the only PPS read. */
    in.inet_up = in.knob && inet_up();
    if (in.knob && !in.inet_up)
        read_down_inputs(&in);

    if (data_reattach_decide(&in, &st, monotonic_sec()) != REATTACH_CYCLE_RADIO)
        return;

    /* Same sequence as reset_radio_if_stalled(): an ON sent while the radio is still shutting
       down is lost, which leaves the phone with no mobile network.
       ponytail: start.sh sends SIGKILL 20 s after SIGTERM, so a stop that arrives during a
       shutdown slower than that still leaves the radio off; only a stop already pending is
       ruled out (decide). */
    set_radio_power("OFF");
    for (int i = 0; i < 30 && !pps_check_attribute_contains(PPS_RADIO_PATH, "power_status", "OFF"); i++)
        sleep(1);
    set_radio_power("ON");
    st.cycle_end = monotonic_sec();
}
