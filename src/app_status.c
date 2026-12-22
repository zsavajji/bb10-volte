#include "app_status.h"
#include "dial_state.h"
#include "app_parse.h"
#include "switches.h"
#include "wifi_calling.h"
#include "data_dns.h"
#include "carrier_publish.h"
#include "carrier_profile.h"
#include "radio_state.h"
#include "platform_pps.h"
#include "platform_file.h"
#include "platform_proc.h"
#include "platform_paths.h"
#include "ims_status.h"
#include "sim_identity.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

char g_app_request_id[32];
static char g_debug_state[16] = "idle";
static char g_debug_file[64];
static char g_message[160];

void app_status_set_debug(const char *state, const char *file)
{
    snprintf(g_debug_state, sizeof(g_debug_state), "%s", state);
    snprintf(g_debug_file, sizeof(g_debug_file), "%s", file);
}

/* The app flips the first SWITCH_APP_COUNT switches. A file shipped in pkg/data comes back on a reinstall. */

/* Whether the app may see and flip this switch now. Wi-Fi calling also needs a known ePDG gateway for the
   SIM's network; the IMS signalling flag goes only into profiles built on the phone. */
int app_switch_available(switch_id_t id)
{
    char path[512];

    if (switch_path(id, g_dial.carrier_id, path, sizeof(path)) != 0)
        return 0;
    if (id == SWITCH_WIFI_CALLING)
    {
        return wifi_calling_offered();
    }
    if (id == SWITCH_IMS_SIGNALLING)
    {
        snprintf(path, sizeof(path), "%s/carrier-%d-volte.xml", g_data_path, g_dial.carrier_id);
        return access(path, F_OK) != 0;
    }
    return 1;
}

/* The addon's profile or the stock file. */
void app_read_apns(char *ims, char *internet, size_t len)
{
    char path[128];
    char *xml;

    ims[0] = internet[0] = '\0';
    if (g_dial.carrier_id <= 0 || !(xml = malloc(64 * 1024)))
        return;
    snprintf(path, sizeof(path), CARRIER_CONFIG_DIR "/%d.xml", g_dial.carrier_id);
    if (read_file(path, xml, 64 * 1024) >= 0)
    {
        app_parse_apn(xml, "ims", ims, len);
        app_parse_apn(xml, "internet", internet, len);
    }
    free(xml);
}

void app_status_write(const char *state, const char *message)
{
    char buf[4096];
    char knobs[192];
    char ims_apn[128], internet_apn[128];
    char dns_mode[16], dns_servers[40], dns_active[40];
    size_t i, used = 0;

    if (message)
        snprintf(g_message, sizeof(g_message), "%s", message);
    /* The pause restarts the daemon, whose first status has no message: say why Wi-Fi calling is off. */
    if (!g_message[0] && wifi_calling_paused())
        snprintf(g_message, sizeof(g_message), "Wi-Fi calling is paused: no login to the gateway worked");

    /* name:0|1 for every knob that can be flipped now; a per-carrier one waits for the carrier. */
    knobs[0] = '\0';
    for (i = 0; i < SWITCH_APP_COUNT; i++)
    {
        int n;

        if (!app_switch_available((switch_id_t)i))
            continue;
        n = snprintf(knobs + used, sizeof(knobs) - used, "%s%s:%d", used ? "," : "",
                     switch_name((switch_id_t)i), switch_on((switch_id_t)i, g_dial.carrier_id));
        if (n < 0 || (size_t)n >= sizeof(knobs) - used)
        {
            knobs[used] = '\0';
            break;
        }
        used += (size_t)n;
    }
    app_read_apns(ims_apn, internet_apn, sizeof(ims_apn));
    data_dns_status(dns_mode, sizeof(dns_mode), dns_servers, sizeof(dns_servers), dns_active,
                      sizeof(dns_active));
    snprintf(buf, sizeof(buf),
             "request=%s\n"
             "carrier=%d\n"
             "mode=%s\n"
             "state=%s\n"
             "imsi_domain=%s\n"
             "learned_domain=%s\n"
             "last_result=%s\n"
             "last_uri_domain=%s\n"
             "debug_state=%s\n"
             "debug_file=%s\n"
             "message=%s\n"
             "selection=%s\n"
             "auto_state=%s\n"
             "auto_note=%s\n"
             "knobs=%s\n"
             "dns=%s\n"
             "dns_servers=%s\n"
             "dns_active=%s\n"
             "carrier_list=%s\n"
             "mobile_data=%s\n"
             "ims=%s\n"
             "ims_rrm=%s\n"
             "mcc=%s\n"
             "mnc=%s\n"
             "ims_apn=%s\n"
             "internet_apn=%s\n"
             "updated=%ld\n",
             g_app_request_id, g_dial.carrier_id, dial_format_name(g_dial.mode), state, g_dial.imsi, g_dial.learned,
             g_dial.call.result, g_dial.call.uri, g_debug_state, g_debug_file, g_message,
             dial_selection_name(g_dial.selection), dial_auto_state_name(g_dial.auto_state),
             g_dial.auto_note, knobs, dns_mode, dns_servers, dns_active,
             carrier_publish_list_present() ? "ok" : "missing",
             pps_attr_contains(PPS_DATA_PATH, "data_service_mode", "ON") ? "on" : "off",
             ims_status_registered() ? "connected" : "disconnected",
             find_pid_by_name("ims_rrm", 0) > 0 ? "running" : "stopped",
             g_sim.mcc, g_sim.mnc, ims_apn, internet_apn, (long)time(NULL));
    write_file_replace(STATUS_PATH, buf, 0644); /* the app only reads it */
}
