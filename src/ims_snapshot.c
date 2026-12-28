#include "ims_snapshot.h"
#include "ims_routes.h"
#include "ims_status.h"
#include "radio_state.h"
#include "wifi_calling.h"
#include "platform_clock.h"
#include "platform_lifecycle.h"
#include "platform_log.h"
#include "platform_paths.h"
#include "platform_pps.h"
#include "platform_proc.h"

#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define SETTLE_SEC 20 /* a lost tunnel is often replaced within seconds: one snapshot covers both */
#define STALL_SEC 45  /* before the 60 s restart that follows a tunnel lost with the phone's Wi-Fi off */
#define REGISTERED_SEC 600 /* a drop sooner than this follows a start or a move; it also spaces the snapshots out */
#define SHORT_CALL_SEC 2 /* a call that ends this soon was not ended by a person */
#define CALL_SETTLE_SEC 3 /* the network tries again within half a second; IMS signs in again after about 15 s */
#define EDGE_GAP_SEC 120 /* for a tunnel that comes and goes every minute */

static void take(const char *reason)
{
    char cmd[1024], low_log[600];

    /* Only the -slim package ships this file. A snapshot costs some 10 s of CPU and 1.5 MB of flash. */
    snprintf(low_log, sizeof(low_log), "%s/low-log", g_data_path);
    if (access(low_log, F_OK) == 0)
        return;

    log_msg("[BBE] SNAPSHOT: %s", reason);
    /* Returns once the raw logs are saved; the script scrubs them in the background. */
    snprintf(cmd, sizeof(cmd),
             "PATH=/proc/boot:/bin:/usr/bin:/sbin:/usr/sbin; export PATH; "
             "cat \"%s/volte-debug.sh\" | sh -s snap %s", g_data_path, reason);
    char *argv[] = {"/bin/sh", "-c", cmd, NULL};
    if (run_cmd_spawn(argv, NULL) != 0)
        log_msg("[BBE] SNAPSHOT: failed");
}

static time_t g_short_call = 0; /* when the last one ended, 0 once its snapshot is taken */

/* Bouygues, 2026-12-28: an incoming call rang for 0.2 s, showed as missed, and came again over 3G. */
void ims_snapshot_phone(const char *delta)
{
    static time_t since = 0; /* 0 while idle */
    static const char key[] = "phone_state::";

    while ((delta = strstr(delta, key)) != NULL)
    {
        time_t now = monotonic_sec();

        delta += sizeof(key) - 1;
        if (strncmp(delta, "idle", 4) != 0)
        {
            if (since == 0)
                since = now;
        }
        else if (since != 0)
        {
            if (now - since <= SHORT_CALL_SEC)
                g_short_call = now;
            since = 0;
        }
    }
}

static void short_call_poll(void)
{
    static time_t taken = 0;
    time_t now = monotonic_sec();

    if (g_short_call == 0 || now - g_short_call < CALL_SETTLE_SEC)
        return;
    g_short_call = 0;
    if (taken != 0 && now - taken < EDGE_GAP_SEC)
        return;
    taken = now;
    take("short-call");
}

void ims_snapshot_poll(void)
{
    static int tunnel = 0;
    static time_t edge = 0; /* the last change, 0 before the first */
    static time_t last_edge_taken = 0;
    static int settled_done = 0;
    static int stall_done = 0;

    int up = ims_routes_tunnel_up();
    time_t now = monotonic_sec();

    short_call_poll();
    if (up != tunnel)
    {
        if (up)
            log_msg("[BBE] TUNNEL: up");
        else
            log_msg("[BBE] TUNNEL: down after %lds", (long)(now - edge));
        tunnel = up;
        edge = now;
        settled_done = 0;
        stall_done = 0;
    }
    if (edge == 0)
        return;

    if (!settled_done && now - edge >= SETTLE_SEC)
    {
        settled_done = 1;
        if (last_edge_taken == 0 || now - last_edge_taken >= EDGE_GAP_SEC)
        {
            last_edge_taken = now;
            take(up ? "tunnel-up" : "tunnel-down");
        }
    }
    if (!stall_done && now - edge >= STALL_SEC)
    {
        stall_done = 1;
        if (!ims_status_registered())
            take(up ? "stalled-on-tunnel" : "stalled-after-tunnel");
    }
}

void ims_snapshot_before_stop(void)
{
    /* At startup an unregistered ims_rrm is normal and tells nothing. */
    if (ims_routes_tunnel_up() || (g_wifi_calling && g_lte_monitor_running && !ims_status_registered()))
        take("before-ims-stop");
}

/* The SIP log holds a few seconds and ims_rrm registers again within two, so a refused renewal is only caught at once. */
void ims_snapshot_registered(int registered)
{
    static time_t since = 0; /* 0 while not registered */
    time_t now = monotonic_sec();

    if (registered)
    {
        since = now;
        return;
    }
    if (since != 0 && now - since >= REGISTERED_SEC && pps_attr_contains(PPS_RADIO_PATH, "network_technology", "lte"))
        take("ims-dropped");
    since = 0;
}
