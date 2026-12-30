#include "carrier_publish.h"
#include "platform_paths.h"
#include "carrier_lookup.h"
#include "carrier_profile.h"
#include "carrier_list.h"
#include "carrier_list_fetch.h"
#include "radio_state.h"
#include "radio_power.h"
#include "platform_pps.h"
#include "sim_identity.h"
#include "switches.h"
#include "wifi_epdg_gateway.h"
#include "wifi_calling.h"
#include "platform_log.h"
#include "platform_file.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/pathmgr.h>
#include <sys/stat.h>

#define CARRIER_DB_MAX_AGE_SECONDS (30 * 24 * 3600)
#define CARRIER_RELOAD_WAIT_SECONDS 15

static int g_built_carrier_id = -1;
static char g_built_sim[64]; /* mcc/mnc/gid1: a stock carrier's APNs follow the SIM's row, not only its ID */
static int g_config_reloaded = 0;
static int g_pfs_logged = 0;

/*
 * Prefers a hand-written XML for this SIM's carrier ID, then one built on the phone. A SIM with no
 * carrier ID can only use the optional default XML, reported through carrier_id as -1.
 */
static int find_carrier_xml(char *out_path, size_t max_len, int *carrier_id)
{
    *carrier_id = carrier_lookup_id(g_sim.mcc, g_sim.mnc, g_sim.gid1);
    if (*carrier_id > 0)
    {
        snprintf(out_path, max_len, "%s/carrier-%d-volte.xml", g_data_path, *carrier_id);
        if (access(out_path, R_OK) == 0)
            return 1;

        char apns_path[600];
        snprintf(apns_path, sizeof(apns_path), "%s/" CARRIER_APNS_NAME, g_data_path);
        snprintf(out_path, max_len, "%s/carrier-auto-%d-volte.xml", g_data_path, *carrier_id);

        /* Build once per SIM and refresh. */
        char sim[sizeof(g_built_sim)];
        snprintf(sim, sizeof(sim), "%s/%s/%s", g_sim.mcc, g_sim.mnc, g_sim.gid1);
        if (*carrier_id == g_built_carrier_id && strcmp(sim, g_built_sim) == 0 && access(out_path, R_OK) == 0)
            return 1;

        /* Until a reboot, <id>.xml is our link to the last build, and a build from it keeps every setting that
           build added: a switch turned off (ims-ipv6, ims-signalling) changed nothing. So each build starts from
           the stock config, as after a reboot; apply links it again. A stock file is no link and stays. */
        char config_link[96], current[600];
        snprintf(config_link, sizeof(config_link), CARRIER_CONFIG_DIR "/%d.xml", *carrier_id);
        if (readlink(config_link, current, sizeof(current)) > 0)
            unlink(config_link);

        if (carrier_profile_build(*carrier_id, g_sim.mcc, g_sim.mnc, g_sim.gid1, CARRIER_CONFIG_DIR, apns_path, out_path,
                                  switch_on(SWITCH_IMS_IPV6, *carrier_id) ? "IPv6" : NULL,
                                  switch_on(SWITCH_IMS_SIGNALLING, *carrier_id), switch_on(SWITCH_IMS_WITHOUT_DATA, 0)) == 0)
        {
            g_built_carrier_id = *carrier_id;
            snprintf(g_built_sim, sizeof(g_built_sim), "%s", sim);
            log_msg("[BBE] CARRIER_XML_BUILT: id=%d", *carrier_id);
            return 1;
        }
    }

    *carrier_id = -1;
    snprintf(out_path, max_len, "%s/carrier-default-volte.xml", g_data_path);
    if (access(out_path, R_OK) != 0)
        return 0;

    log_msg("[BBE] CARRIER_XML_FALLBACK: mcc=%s mnc=%s", g_sim.mcc, g_sim.mnc);
    return 1;
}

/* Ensure parent directories up to (not including) /var have g+x,o+x so
 * cellular-control (running with supplementary group 0/nto) can traverse 0700 addon dirs. */
static int ensure_parent_traverse(const char *file_path)
{
    char dir[600];
    char *slash;

    if (snprintf(dir, sizeof(dir), "%s", file_path) >= (int)sizeof(dir))
        return -1;

    while ((slash = strrchr(dir, '/')) != NULL && slash != dir)
    {
        struct stat st;
        *slash = '\0';
        if (strcmp(dir, "/var") == 0)
            break;
        if (stat(dir, &st) == 0 && S_ISDIR(st.st_mode))
        {
            mode_t want = st.st_mode | S_IXGRP | S_IXOTH;
            if ((want & 07777) != (st.st_mode & 07777) && chmod(dir, want & 07777) != 0)
                return -1;
        }
    }
    return 0;
}

/* The data service refuses every APN change while this override is set. */
static void publish_override_xml(const char *carrier_xml)
{
    char cmd_buf[576];

    chmod(carrier_xml, 0644);
    if (ensure_parent_traverse(carrier_xml) != 0)
        log_msg("[BBE] CARRIER_DIR_CHMOD_FAILED: %s", carrier_xml);
    LOG_VERBOSE("Carrier XML resolved to: %s", carrier_xml);

    snprintf(cmd_buf, sizeof(cmd_buf), "cdsc_xml::%s\n", carrier_xml);
    append_file(PPS_DATA_PATH, cmd_buf);
}

static void clear_override_xml(void)
{
    char status[4096];
    if (read_file(PPS_DATA_PATH, status, sizeof(status)) >= 0 && strstr(status, "cdsc_xml::/"))
        append_file(PPS_DATA_PATH, "cdsc_xml::\n");
}

static int path_linked_to(const char *path, const char *target)
{
    char current[600];
    ssize_t len = readlink(path, current, sizeof(current) - 1);
    if (len <= 0)
        return 0;

    current[len] = '\0';
    return strcmp(current, target) == 0;
}

/*
 * A path manager link does not survive a reboot, so every start makes it again. pathmgr_symlink will
 * not replace an existing link, so a stale one (say to a built XML) is removed first. Stock files are
 * not links and are never removed.
 */
static int link_path(char *target, char *path)
{
    char current[600];

    if (path_linked_to(path, target))
        return 1;

    if (readlink(path, current, sizeof(current)) > 0)
        unlink(path);
    if (pathmgr_symlink(target, path) != 0)
        LOG_VERBOSE("pathmgr_symlink %s -> %s failed: %s", path, target, strerror(errno));
    return path_linked_to(path, target);
}

/*
 * carrier_mgr looks the SIM up before this addon starts, and only refreshBranding (which can also remove
 * carrier apps) looks again. So this publishes the values that lookup would find, in the form
 * cellular-control and ims_rrm read. A later lookup then finds the same answer.
 */
static int publish_home_carrier(int carrier_id)
{
    char status[1024];
    char wanted_id[32];
    char config[96];
    char cmd_buf[512];

    if (read_file(PPS_CARRIER_MGR_PATH, status, sizeof(status)) < 0)
        return 0;

    const char *home = strstr(status, "true_home_carrier:json:");
    if (!home)
        return 0;

    snprintf(wanted_id, sizeof(wanted_id), "\"id\":%d,", carrier_id);
    snprintf(config, sizeof(config), "/etc/carrier/config/%d.xml", carrier_id);
    if (strstr(home, wanted_id) && strstr(home, config))
        return 1;

    const char *npc = strstr(home, "\"npc\":");
    if (!npc)
        return 0;

    npc += 6;
    snprintf(cmd_buf, sizeof(cmd_buf),
             "true_home_carrier:json:{\"mcc\":%d,\"mnc\":%d,\"npc\":%.*s,\"id\":%d,"
             "\"preloadedConfigFile\":\"%s\",\"downloadedConfigFile\":\"\"}\n",
             atoi(g_sim.mcc), atoi(g_sim.mnc), (int)strspn(npc, "-0123456789"), npc, carrier_id, config);
    append_file(PPS_CARRIER_MGR_PATH, cmd_buf);
    log_msg("[BBE] CARRIER_PUBLISHED: id=%d", carrier_id);
    return 1;
}

static int wait_config_loaded(const char *path)
{
    for (int i = 0; i < CARRIER_RELOAD_WAIT_SECONDS; i++)
    {
        if (pps_attr_contains(PPS_DATA_PATH, "payment_profile_data_signature", path))
            return 1;
        sleep(1);
    }
    return 0;
}

/* A reload with the internet or ims bearer open leaves it behind: cellular-control sends qct_rrm the deconfigure
   before the deactivate, qct_rrm ignores it, and the bearer number stays taken by an object nobody owns. A call
   whose voice bearer gets that number never has QCI 1 and ends with 580 after 8 s (seen on Viettel, Beeline and
   Vodafone IT; about two of the 16 numbers per reload). With the radio off every bearer is closed first, and
   leftovers of earlier reloads go too (measured on the Passport). Returns 1 when the radio has to be turned on
   again. Not during a call, and not in airplane mode, where nothing is open. */
/* With Wi-Fi calling ims_rrm already runs at the reload, so it loses its LTE registration for these seconds and
   registers again (Passport, 2.51-107 to -110: four starts of four). */
static int radio_off_for_reload(void)
{
    if (!pps_attr_contains(PPS_RADIO_PATH, "power_status", "ON") ||
        !pps_attr_contains("/pps/services/phone/public/status", "phone_state", "idle"))
        return 0;

    log_msg("[BBE] CARRIER_RELOAD: radio off meanwhile");
    radio_power_off();
    sleep(2); /* cellular-control sets its bearers up again once the radio is off */
    return 1;
}

/* What the override shows for the first of the two loads. With Wi-Fi calling that is a copy without the ePDG: a fast
   gateway had the tunnel up between the loads, and the second load then took it down and set the ePDG up again within
   a second. vpn_pps still held the closing profile and refused the new one (error 80), nobody asked again, and every
   login failed with "Profile not found" until a restart (Vietnamobile, 2026-12-22). */
static const char *first_load_xml(const char *carrier_xml, char *copy, size_t size)
{
    if (!g_wifi_calling)
        return carrier_xml;
    snprintf(copy, size, "%s/carrier-reload.xml", g_data_path);
    if (carrier_list_save_stock(carrier_xml, copy) == 0 && carrier_profile_set_epdg(copy, 0, 0, NULL, 0) >= 0)
        return copy;
    log_msg("[BBE] CARRIER_RELOAD: no copy without the ePDG");
    return carrier_xml;
}

/*
 * cellular-control reads the carrier config before root is available, and does not watch the file
 * afterwards. Changing the override makes it read again; clearing it then loads the linked profile,
 * which keeps APN edits working.
 */
static void reload_carrier_config(const char *carrier_xml, int carrier_id)
{
    char config[96], copy[600];

    if (g_config_reloaded)
        return;
    g_config_reloaded = 1;

    snprintf(config, sizeof(config), "/etc/carrier/config/%d.xml", carrier_id);
    const char *first = first_load_xml(carrier_xml, copy, sizeof(copy));
    int radio_off = radio_off_for_reload();
    publish_override_xml(first);
    int loaded = wait_config_loaded(first);
    clear_override_xml();
    loaded = wait_config_loaded(config) && loaded;
    if (radio_off)
    {
        sleep(3); /* the signature is published before the services are loaded */
        radio_power_on();
    }
    log_msg(loaded ? "[BBE] CARRIER_RELOADED" : "[BBE] CARRIER_RELOAD_TIMEOUT");
}

/*
 * Serves the profile as the carrier's normal config, which keeps the APN editable in Settings. Reloads
 * once per daemon start, even when the values already match, since matching values do not show that
 * cellular-control read the file. The override is the fallback when linking or publishing fails: VoLTE
 * matters more than the editable APN.
 */
int carrier_publish_apply(void)
{
    char carrier_xml[512];
    char config_link[96];
    int carrier_id;

    if (!find_carrier_xml(carrier_xml, sizeof(carrier_xml), &carrier_id))
        return 0;
    if (carrier_profile_set_data_gate(carrier_xml, switch_on(SWITCH_IMS_WITHOUT_DATA, 0)) < 0)
        log_msg("[BBE] CARRIER_XML_DATA_GATE_FAILED: %s", carrier_xml);

    /* The gateways are the last DNS answer for the SIM's network (wifi_calling_decide() refreshes it). */
    epdg_ip_t gw[EPDG_GW_MAX];
    const char *gw_ips[EPDG_GW_MAX];
    int n_gw = wifi_epdg_gateway_load(g_sim.mcc, g_sim.mnc, gw);
    for (int i = 0; i < n_gw; i++)
        gw_ips[i] = gw[i];
    /* PFS on the IPsec rekey for the networks data/epdg-networks marks. Telus (302220, also Koodo) is the proven one:
       its ePDG answers a rekey without a key exchange with NO_PROPOSAL_CHOSEN and the tunnel ends every 2 h 42 min.
       The other 55 come from Samsung's per-operator settings and are untested here. Logged once per daemon start:
       this runs on every carrier reload. */
    int pfs = g_wifi_calling && wifi_epdg_gateway_pfs(g_sim.mcc, g_sim.mnc);
    if (pfs && !g_pfs_logged)
    {
        log_msg("[BBE] EPDG_PFS: on for %s%s", g_sim.mcc, g_sim.mnc);
        g_pfs_logged = 1;
    }
    if (carrier_profile_set_epdg(carrier_xml, g_wifi_calling, pfs, gw_ips, n_gw) < 0)
        log_msg("[BBE] CARRIER_XML_EPDG_FAILED: %s", carrier_xml);

    if (carrier_id > 0)
    {
        chmod(carrier_xml, 0644);
        if (ensure_parent_traverse(carrier_xml) != 0)
            log_msg("[BBE] CARRIER_DIR_CHMOD_FAILED: %s", carrier_xml);
        snprintf(config_link, sizeof(config_link), CARRIER_CONFIG_DIR "/%d.xml", carrier_id);
        if (link_path(carrier_xml, config_link) && publish_home_carrier(carrier_id))
        {
            reload_carrier_config(carrier_xml, carrier_id);
            clear_override_xml();
            return 1;
        }
        log_msg("[BBE] CARRIER_LINK_FAILED: id=%d", carrier_id);
    }

    publish_override_xml(carrier_xml);
    return 1;
}

/* Makes cellular-control load the carrier config again, as at startup. */
int carrier_publish_reload(void)
{
    g_config_reloaded = 0;
    return carrier_publish_apply();
}

/* A wrong XML can keep LTE down, so replacing it can't wait for LTE. */
void carrier_publish_fix_before_lte(void)
{
    if (!pps_attr_contains(PPS_RADIO_PATH, "network_technology", "lte"))
        carrier_publish_apply();
}

void carrier_publish_link_list(void)
{
    char target[600];
    char path[] = CARRIER_IDS_PATH;
    snprintf(target, sizeof(target), "%s/" CARRIER_DB_NAME, g_data_path);

    /* An install can empty data/ while our link stays until a reboot. Through the dead link the SIM is
       found in no list and the stock copy for a new download cannot be made, so every fetch fails (Spark NZ,
       twice on 2026-12-14: hours on no carrier profile, Wi-Fi calling with no ePDG). Removing it shows the
       stock list again. */
    if (access(target, R_OK) != 0)
    {
        if (path_linked_to(path, target) && unlink(path) == 0)
            log_msg("[BBE] CARRIER_DB_DEAD_LINK_REMOVED");
        return;
    }
    if (path_linked_to(path, target))
        return;

    log_msg(link_path(target, path) ? "[BBE] CARRIER_DB_LINKED" : "[BBE] CARRIER_DB_LINK_FAILED");
}

/* With no APN and no Wi-Fi the download cannot happen, and the stock list and default XML stay in use. */
/* ponytail: startup blocks for up to two 60 s downloads, only while the list is missing or stale; move it to a thread if that delay shows on real starts. */
/* 1 when the list was downloaded and linked, 0 when there was nothing to do, -1 when the download failed. */
int carrier_publish_refresh_list(int force)
{
    char db[600], stock[600], apns[600];
    struct stat st;

    snprintf(db, sizeof(db), "%s/" CARRIER_DB_NAME, g_data_path);
    snprintf(stock, sizeof(stock), "%s/" CARRIER_STOCK_NAME, g_data_path);
    snprintf(apns, sizeof(apns), "%s/" CARRIER_APNS_NAME, g_data_path);

    /* The stamp is the list code version that wrote the list: a bump fetches again without waiting
       for the age limit. Older installs have no stamp and download once. */
    char gen_path[600], gen[16] = "";
    snprintf(gen_path, sizeof(gen_path), "%s/" CARRIER_GEN_NAME, g_data_path);
    read_file(gen_path, gen, sizeof(gen));
    if (!force && stat(db, &st) == 0 && time(NULL) - st.st_mtime < CARRIER_DB_MAX_AGE_SECONDS &&
        strcmp(gen, CARRIER_LIST_GEN) == 0)
        return 0;

    if (!path_linked_to(CARRIER_IDS_PATH, db) && carrier_list_save_stock(CARRIER_IDS_PATH, stock) != 0)
    {
        log_msg("[BBE] CARRIER_DB_STOCK_COPY_FAILED");
        return -1;
    }

    if (carrier_list_fetch(stock, db, apns) != 0)
    {
        log_msg("[BBE] CARRIER_DB_FETCH_FAILED");
        return -1;
    }

    log_msg("[BBE] CARRIER_DB_UPDATED");
    write_file(gen_path, CARRIER_LIST_GEN, 0644);
    g_built_carrier_id = -1;
    carrier_publish_link_list();
    return 1;
}

/* Without it only the stock list is known, so a carrier it doesn't have gets no profile. */
int carrier_publish_list_present(void)
{
    char db[600];
    snprintf(db, sizeof(db), "%s/" CARRIER_DB_NAME, g_data_path);
    return access(db, R_OK) == 0;
}
