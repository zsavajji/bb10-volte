#include "app_requests.h"
#include "app_status.h"
#include "dial_state.h"
#include "app_dial.h"
#include "app_debug_report.h"
#include "app_parse.h"
#include "ims_dca.h"
#include "carrier_lookup.h"
#include "ims_registration.h"
#include "carrier_publish.h"
#include "platform_lifecycle.h"
#include "sim_identity.h"
#include "platform_file.h"
#include "platform_paths.h"
#include "switches.h"
#include "wifi_calling.h"
#include "ims_patch.h"
#include "ims_voice_flag.h"
#include "platform_log.h"
#include "data_dns.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <glob.h>
#include <sys/stat.h>

/* The app writes its requests in its own sandbox, where only it and root can write. The shared documents
   folder is open to every app with access_shared, so a request read from it could come from any app. The
   sandbox name ends in a signing-dependent suffix, hence the glob. */
#define REQUEST_GLOB "/accounts/1000/appdata/com.zsavajji.voltedomain.*/data/volte-domain.request"
#define OLD_REQUEST_PATH DOCS_DIR "/volte-domain.request" /* where older apps wrote it */

static volatile int g_phone_changed;
static int g_inited = 0;

/* The newest request file if more than one install of the app exists, -1 if none. */
static int read_request(char *text, size_t len)
{
    glob_t g;
    const char *newest = NULL;
    time_t newest_mtime = 0;
    size_t i;
    int r = -1;

    if (glob(REQUEST_GLOB, 0, NULL, &g) != 0)
        return -1;
    for (i = 0; i < g.gl_pathc; i++)
    {
        struct stat st;
        if (lstat(g.gl_pathv[i], &st) == 0 && S_ISREG(st.st_mode) &&
            (!newest || st.st_mtime > newest_mtime))
        {
            newest = g.gl_pathv[i];
            newest_mtime = st.st_mtime;
        }
    }
    if (newest)
        r = read_file(newest, text, len);
    globfree(&g);
    return r;
}

static int carrier_file(const char *name)
{
    char path[600];

    snprintf(path, sizeof(path), "%s/%s-%d", g_data_path, name, g_dial.carrier_id);
    return g_dial.carrier_id > 0 && access(path, F_OK) == 0;
}

/* The text goes into a SIP header and over a printf format of ims_rrm: 1 to IMS_UA_MAX printable ASCII
   characters, no '%'. */
static int ims_ua_usable(const char *s)
{
    size_t n = strlen(s), i;

    for (i = 0; i < n && s[i] >= 0x20 && s[i] <= 0x7e && s[i] != '%'; i++)
        ;
    return n > 0 && n <= IMS_UA_MAX && i == n;
}

/* g_ims_ua from the first line of data/ims-ua-<id>, else from the list data/ims-ua (the SIM network's line, else
   the * line). An unusable per-carrier file falls through to the list; an unusable list line keeps the stock one. */
static void load_ims_ua(void)
{
    char path[600], text[256], plmn[8];
    int found;

    g_ims_ua[0] = '\0';
    snprintf(path, sizeof(path), "%s/ims-ua-%d", g_data_path, g_dial.carrier_id);
    if (g_dial.carrier_id > 0 && read_file(path, text, 128) > 0)
    {
        text[strcspn(text, "\r\n")] = '\0';
        if (ims_ua_usable(text))
        {
            memcpy(g_ims_ua, text, strlen(text) + 1);
            log_msg("[BBE] IMS_UA: \"%s\" (data/ims-ua-%d)", g_ims_ua, g_dial.carrier_id);
            return;
        }
        log_msg("[BBE] IMS_UA: data/ims-ua-%d is not a usable User-Agent, the list is used", g_dial.carrier_id);
    }

    snprintf(path, sizeof(path), "%s/ims-ua", g_data_path);
    snprintf(plmn, sizeof(plmn), "%s%s", g_sim.mcc, g_sim.mnc);
    found = list_file_find(path, plmn, text, sizeof(text));
    if (!found)
        return;
    if (!ims_ua_usable(text))
    {
        log_msg("[BBE] IMS_UA: the list line for %s is not usable, stock one kept", found == 1 ? plmn : "*");
        return;
    }
    memcpy(g_ims_ua, text, strlen(text) + 1);
    log_msg("[BBE] IMS_UA: \"%s\" (list, %s)", g_ims_ua, found == 1 ? plmn : "*");
}

void app_requests_init(void)
{
    dial_state_load(carrier_lookup_id(g_sim.mcc, g_sim.mnc, g_sim.gid1));

    g_ims_patch_home_domain = g_dial.mode == DIAL_SIP_LEARNED;

    /* data/rtcp-bw-<id> turns on the SDP bandwidth patch, so our SDP carries non-zero b=RS and b=RR. Set
       here, not with the DCA configs, because every start path runs this before ims_rrm starts. */
    g_ims_patch_rtcp_bw = switch_on(SWITCH_RTCP_BW, g_dial.carrier_id);
    if (g_ims_patch_rtcp_bw)
        log_msg("[BBE] RTCP_BW: patch on for carrier %d", g_dial.carrier_id);

    g_ims_patch_pani = carrier_file("ims-pani");
    if (g_ims_patch_pani)
        log_msg("[BBE] IMS_TEST: pani=1 for carrier %d", g_dial.carrier_id);
    load_ims_ua();

    /* A request left from before this start was already handled or is stale: only a newer one, written while
       the daemon runs, counts. This also stops a restart or fetch request from running again after the
       daemon starts over for it. */
    {
        char text[1024], m[16], req[32] = {0}, k[96], a[16];
        int r, d;
        if (read_request(text, sizeof(text)) >= 0 &&
            app_parse_request(text, m, sizeof(m), req, sizeof(req), &r, &d, k,
                                         sizeof(k), a, sizeof(a)))
            snprintf(g_app_request_id, sizeof(g_app_request_id), "%s", req);
    }

    /* Calls from before this start are never evaluated: remember the last one in the log. */
    app_dial_skip_past_calls();

    mkdir_p(DOCS_DIR, 0777);
    unlink(OLD_REQUEST_PATH); /* no longer read; unlink never follows a link */
    g_inited = 1;
    app_status_write("idle", "");
}

/* "<name>:<0|1>" from the app: flip the flag file, then make it take effect. "dns:<setting>" is the
   mobile DNS override, which never touches IMS. */
static void apply_knob(char *spec)
{
    char *colon = strchr(spec, ':');
    switch_id_t id;
    int on;

    if (strncmp(spec, "dns:", 4) == 0)
    {
        int rc = data_dns_set(spec + 4);
        if (rc == 0)
            app_status_write("idle", "Saved");
        else
            app_status_write("error", rc == -1 ? "Invalid DNS setting" : "Could not save the setting");
        return;
    }
    if (!colon)
    {
        app_status_write("error", "Unknown setting");
        return;
    }
    *colon = '\0';
    if (!switch_from_name(spec, &id) || id >= SWITCH_APP_COUNT ||
        (strcmp(colon + 1, "1") != 0 && strcmp(colon + 1, "0") != 0))
    {
        app_status_write("error", "Unknown setting");
        return;
    }
    on = colon[1] == '1';

    if (!app_switch_available(id))
    {
        /* Wi-Fi calling depends on the SIM's network having an ePDG in DNS, not on the carrier ID. */
        app_status_write("error", id == SWITCH_WIFI_CALLING ? "Wi-Fi calling is not offered: no ePDG gateway found for this network"
                                                            : "Carrier not known yet");
        return;
    }
    if (switch_on(id, g_dial.carrier_id) == on)
    {
        app_status_write("idle", "No change");
        return;
    }
    /* Checked before anything changes: these knobs restart IMS, and rtcp-bw also decides how ims_rrm is patched. */
    if (id != SWITCH_FORCE_IMS_VOICE && id != SWITCH_DATA_REATTACH && id != SWITCH_GPS_RELEASE && dial_call_active())
    {
        app_status_write("error", "A call is in progress; try again");
        return;
    }

    if (switch_set(id, g_dial.carrier_id, on) != 0)
    {
        app_status_write("error", "Could not save the setting");
        return;
    }
    log_msg("[BBE] KNOB: %s %s", switch_name(id), on ? "on" : "off");

    if (id == SWITCH_FORCE_IMS_VOICE)
    {
        /* ims_voice_flag_sync() runs every monitor loop and reads this. */
        g_force_ims_voice = on;
        app_status_write("idle", on ? "Saved" : "Saved; the phone drops the flag at its next network update");
        return;
    }

    if (id == SWITCH_DATA_REATTACH || id == SWITCH_GPS_RELEASE)
    {
        /* data_reattach_check() and radio_gps_check() read the flag file every pass; IMS is not involved. */
        app_status_write("idle", "Saved");
        return;
    }

    if (id == SWITCH_IMS_WITHOUT_DATA || id == SWITCH_WIFI_CALLING || id == SWITCH_IMS_SIGNALLING)
    {
        /* The profile and the data gate are set at start, so the daemon starts over, as for a new carrier list.
           Wi-Fi calling too: only the start sets up or removes the VPN adapter, repairs the aliases and reloads
           the carrier config, in that order. Setting the Wi-Fi calling switch, either way, also ends a pause. */
        if (id == SWITCH_WIFI_CALLING)
            wifi_calling_resume();
        app_status_write("applying", "Saved; restarting VoLTE...");
        lifecycle_request_restart();
        return;
    }

    if (id == SWITCH_RTCP_BW)
    {
        /* ims_patch_rrm_binary() patches ims_rrm on each start from this flag. */
        g_ims_patch_rtcp_bw = on;
    }
    else
    {
        /* no-cs, sms-over-ims: ims_dca_write() reads the flag file, ims_rrm reads the keys
           when it starts. */
        ims_dca_write();
        if (ims_dca_push() != 0)
        {
            app_status_write("error", "Could not apply the setting");
            return;
        }
    }
    if (dial_state_voice_off())
    {
        app_status_write("idle", "Saved; applies when VoLTE is on");
        return;
    }
    app_status_write("applying", "Restarting IMS...");
    ims_registration_reset_radio_budget();
    int ok = ims_registration_reconnect();
    if (dial_state_voice_off())
        return;
    app_status_write(ok ? "idle" : "error", ok ? "Saved; VoLTE restarted" : "IMS did not connect");
}

/* Downloads the carrier list now. A new list needs its XML built and reloaded, which only a clean start
   does, so the daemon starts over. A restart drops IMS, so not during a call. */
static void fetch_carrier_list(void)
{
    if (dial_call_active())
    {
        app_status_write("error", "A call is in progress; try again");
        return;
    }
    app_status_write("applying", "Downloading the carrier list...");
    log_msg("[BBE] FETCH: carrier list requested from the settings app");
    if (carrier_publish_refresh_list(1) < 0)
    {
        app_status_write("error", "Download failed. Connect to Wi-Fi or switch Mobile Data on, then try again");
        return;
    }
    app_status_write("applying", "Carrier list updated. Restarting VoLTE...");
    lifecycle_request_restart();
}

/* Same path as Apply with the stored format. With no carrier list yet there is no profile to restart
   with, so it fetches the list first. */
static void restart_ims(void)
{
    if (dial_call_active())
    {
        app_status_write("error", "A call is in progress; try again");
        return;
    }
    if (dial_state_voice_off())
    {
        app_status_write("error", "VoLTE is off. Choose Automatic or a format and tap Apply to turn it on");
        return;
    }
    log_msg("[BBE] RESTART_IMS: requested from the settings app");
    if (!carrier_publish_list_present())
    {
        fetch_carrier_list();
        return;
    }
    app_dial_apply(g_dial.mode, "IMS restarted");
}

/* For the loops that keep the monitor from polling: the boot wait for mobile data and IMS reconnects,
   which can block for many minutes. Unanswered, the app stays busy and Apply is greyed out. VoLTE off
   and the debug report run at once; anything else is answered "busy" so the app can retry later. */
void app_requests_poll_busy(void)
{
    char text[1024];
    char mode[16] = {0};
    char request[32] = {0};
    char knob[96] = {0};
    char action[16] = {0};
    int refresh = 0, debug = 0;

    if (!g_inited || read_request(text, sizeof(text)) < 0)
        return;
    if (!app_parse_request(text, mode, sizeof(mode), request, sizeof(request),
                                      &refresh, &debug, knob, sizeof(knob), action, sizeof(action)))
        return;
    if (!request[0] || strcmp(request, g_app_request_id) == 0)
        return;
    snprintf(g_app_request_id, sizeof(g_app_request_id), "%s", request);

    if (strcmp(mode, "off") == 0)
        app_dial_turn_off();
    else if (debug)
        app_debug_report_run();
    else if (strcmp(action, "fetch") == 0)
        fetch_carrier_list();
    else if (strcmp(action, "restart") == 0 && g_lte_monitor_running && !dial_state_voice_off())
    {
        /* Stuck reconnecting: drop the attempt and start clean. Before the monitor runs, the
           daemon is still starting up, which is the same thing. */
        if (dial_call_active())
            app_status_write("error", "A call is in progress; try again");
        else
        {
            log_msg("[BBE] RESTART_IMS: requested from the settings app while reconnecting");
            app_status_write("applying", "Restarting VoLTE...");
            lifecycle_request_restart();
        }
    }
    else if (strncmp(knob, "dns:", 4) == 0)
        apply_knob(knob); /* never blocks and never touches IMS */
    else if (strncmp(knob, "wifi-calling:", 13) == 0 || strncmp(knob, "ims-without-data:", 17) == 0 ||
             strncmp(knob, "ims-signalling:", 15) == 0)
        /* These only save a flag and restart the daemon, which drops the attempt in progress. On a network
           that refuses IMS the daemon is nearly always reconnecting, so they could otherwise not be flipped. */
        apply_knob(knob);
    else if (mode[0] || knob[0] || action[0])
        app_status_write("error", "VoLTE is still connecting; try again in a few minutes. VoLTE off works now.");
    else
        app_status_write("idle", "VoLTE is still connecting. VoLTE off works now.");
}

void app_requests_poll(void)
{
    char text[1024];
    char mode[16] = {0};
    char request[32] = {0};
    char knob[96] = {0};
    char action[16] = {0};
    int refresh = 0, debug = 0;

    if (!g_inited)
        return;

    /* ims_rrm logs the dialog end slightly after the phone state changes. */
    if (g_phone_changed && !dial_call_active())
    {
        g_phone_changed = 0;
        sleep(1);
        app_dial_after_call();
    }

    if (read_request(text, sizeof(text)) < 0)
        return;
    if (!app_parse_request(text, mode, sizeof(mode), request, sizeof(request),
                                      &refresh, &debug, knob, sizeof(knob), action, sizeof(action)))
        return;
    if (!request[0] || strcmp(request, g_app_request_id) == 0)
        return;
    snprintf(g_app_request_id, sizeof(g_app_request_id), "%s", request);

    (void)refresh;
    dial_state_scan_log();

    if (strcmp(action, "fetch") == 0)
    {
        fetch_carrier_list();
        return;
    }
    if (strcmp(action, "restart") == 0)
    {
        restart_ims();
        return;
    }

    if (mode[0])
    {
        app_dial_request(mode);
        return;
    }

    if (knob[0])
    {
        apply_knob(knob);
        return;
    }

    if (debug)
    {
        app_debug_report_run();
        return;
    }

    app_status_write("idle", "");
}

void app_requests_phone_changed(void)
{
    g_phone_changed = 1;
}
