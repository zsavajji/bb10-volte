/* Characterization test for the carrier list code of src/carrier_publish.c that test_carrier_reload.c
 * leaves uncovered: carrier_publish_refresh_list(), carrier_publish_link_list(), carrier_publish_list_present(),
 * the per-carrier switch lookups, carrier_publish_fix_before_lte() and the ePDG block of carrier_publish_apply().
 *
 * It pins today's behaviour so the file can be split without changing it: what is downloaded and
 * when, the links made and removed, the files written, the PPS text appended, the arguments handed
 * to the list code, and the exact log lines. The file system (access, stat, readlink, unlink,
 * chmod), the path manager, the clock and the neighbour modules are fakes that record one event
 * line per effect; queries are scripted. Each scenario runs in a forked child, since carrier_publish.c
 * keeps state in statics.
 *
 * Build and run (from the repo root):
 *   cc -std=gnu99 -Wall -Wno-unused-function -Isrc -Itests/qnx tests/test_carrier_list_refresh.c -o build/test_carrier_list_refresh && ./build/test_carrier_list_refresh
 */
#include "check_fake.h"

#include <time.h>

/* ---- The world: files that exist, links, the clock, scripted answers ---- */
static const char *g_exist[16];
static int g_nexist;
static struct { char path[300]; char target[300]; } g_links[8];
static int g_nlinks;
static int g_stock_at_ids; /* the stock carrierIds.xml is a plain file: the path manager will not replace it */
static int g_db_mtime_set;
static time_t g_db_mtime;
static time_t g_now;
static const char *g_stamp;     /* content of the list stamp file, NULL when absent */
static const char *g_home_pps;  /* content of the carrier manager object, NULL when unreadable */
static const char *g_data_pps = "cdsc_xml::\n";
static int g_save_rc, g_fetch_rc;
static int g_symlink_rc, g_symlink_errno;
static int g_carrier_id = 70;
static int g_lte_up;

static void add_exist(const char *path)
{
    g_exist[g_nexist++] = strdup(path);
}

static int has(const char *path)
{
    for (int i = 0; i < g_nexist; i++)
        if (strcmp(g_exist[i], path) == 0)
            return 1;
    return 0;
}

static int link_slot(const char *path)
{
    for (int i = 0; i < g_nlinks; i++)
        if (g_links[i].path[0] && strcmp(g_links[i].path, path) == 0)
            return i;
    return -1;
}

static int fake_access(const char *path)
{
    return has(path) ? 0 : -1;
}

static int fake_stat(const char *path, struct stat *st)
{
    if (strcmp(path, "/data/carrierIds.xml") != 0 || !g_db_mtime_set)
        return -1;
    memset(st, 0, sizeof(*st));
    st->st_mtime = g_db_mtime;
    return 0;
}

static ssize_t fake_readlink(const char *path, char *buf, size_t size)
{
    int i = link_slot(path);
    if (i < 0)
        return -1;
    size_t len = strlen(g_links[i].target);
    if (len > size)
        len = size;
    memcpy(buf, g_links[i].target, len);
    return (ssize_t)len;
}

static int fake_unlink(const char *path)
{
    int i = link_slot(path);
    ev("unlink %s", path);
    if (i < 0)
        return -1;
    g_links[i].path[0] = '\0';
    return 0;
}

static int fake_chmod(const char *path, mode_t mode)
{
    ev("chmod %s %o", path, (unsigned)mode);
    return 0;
}

static time_t fake_time(time_t *t)
{
    if (t)
        *t = g_now;
    return g_now;
}

static unsigned fake_sleep(unsigned seconds)
{
    ev("sleep %u", seconds);
    return 0;
}

#define access(path, mode) fake_access(path)
#define stat(path, st) fake_stat(path, st)
#define readlink fake_readlink
#define unlink fake_unlink
#define chmod fake_chmod
#define time fake_time
#define sleep fake_sleep
#include "../src/carrier_publish.c"
#include "../src/switches.c"
#undef access
#undef stat
#undef readlink
#undef unlink
#undef chmod
#undef time
#undef sleep

sim_identity_t g_sim = {"621", "50", "", 0};
char g_data_path[512] = "/data";
char g_init_path[512] = "/init";
radio_state_t g_radio_state;

/* Like procnto: an existing link is not replaced. */
int pathmgr_symlink(const char *target, const char *name)
{
    ev("symlink %s -> %s", name, target);
    if (g_symlink_rc)
    {
        errno = g_symlink_errno;
        return -1;
    }
    if (link_slot(name) >= 0 || (g_stock_at_ids && strcmp(name, CARRIER_IDS_PATH) == 0))
    {
        errno = EEXIST;
        return -1;
    }
    snprintf(g_links[g_nlinks].path, sizeof(g_links[0].path), "%s", name);
    snprintf(g_links[g_nlinks++].target, sizeof(g_links[0].target), "%s", target);
    return 0;
}

static void set_link(const char *name, const char *target)
{
    snprintf(g_links[g_nlinks].path, sizeof(g_links[0].path), "%s", name);
    snprintf(g_links[g_nlinks++].target, sizeof(g_links[0].target), "%s", target);
}

static const char *link_target(const char *name)
{
    int i = link_slot(name);
    return i < 0 ? NULL : g_links[i].target;
}

int read_file(const char *path, char *buf, size_t max_len)
{
    const char *text = NULL;
    if (strcmp(path, "/data/carrier-list.gen") == 0)
        text = g_stamp;
    else if (strcmp(path, PPS_CARRIER_MGR_PATH) == 0)
        text = g_home_pps;
    else if (strcmp(path, PPS_DATA_PATH) == 0)
        text = g_data_pps;
    if (!text)
        return -1;
    return snprintf(buf, max_len, "%s", text);
}

int write_file(const char *path, const char *content, mode_t mode)
{
    ev("write %s [%s] %o", path, content, (unsigned)mode);
    return 0;
}

int append_file(const char *path, const char *content)
{
    ev("append %s %s", path, content);
    return 0;
}

void radio_power_set(const char *state) { (void)state; }
void radio_power_off(void) {}
int radio_power_on(void) { return 1; }

int pps_attr_contains(const char *pps_path, const char *attr_name, const char *expected_val)
{
    (void)expected_val;
    if (strcmp(pps_path, PPS_RADIO_PATH) == 0 && strcmp(attr_name, "network_technology") == 0 &&
        strcmp(expected_val, "lte") == 0)
        return g_lte_up;
    if (strcmp(attr_name, "power_status") == 0)
        return 0; /* radio off: the cycle around a reload is test_carrier_reload.c's */
    return 1; /* the data service always shows the config as loaded */
}

int carrier_lookup_id(const char *mcc, const char *mnc, const char *gid1)
{
    /* the carrier list knows the SIM 621/50/ only */
    if (strcmp(mcc, "621") || strcmp(mnc, "50") || strcmp(gid1, ""))
        return -1;
    return g_carrier_id;
}

int carrier_profile_build(int carrier_id, const char *mcc, const char *mnc, const char *gid1, const char *config_dir,
                          const char *apns_path, const char *out_path, const char *ims_ip_type, int ims_signalling,
                          int without_data)
{
    ev("build %d %s/%s/%s %s %s %s ip=%s sig=%d nodata=%d", carrier_id, mcc, mnc, gid1, config_dir, apns_path,
       out_path, ims_ip_type ? ims_ip_type : "none", ims_signalling, without_data);
    add_exist(out_path);
    return 0;
}

int carrier_profile_set_data_gate(const char *path, int without_data)
{
    ev("data_gate %s %d", path, without_data);
    return 0;
}

int carrier_profile_set_epdg(const char *path, int on, int pfs, const char *const ips[], int n_ips)
{
    char line[200];
    int off = snprintf(line, sizeof(line), "epdg %s %d%s", path, on, pfs ? " pfs" : "");
    for (int i = 0; i < n_ips; i++)
        off += snprintf(line + off, sizeof(line) - off, " %s", ips[i]);
    ev("%s", line);
    return 0;
}

int g_wifi_calling;
static int g_epdg_gw; /* gateways in the cache */
static int g_epdg_pfs; /* data/epdg-networks marks the network for PFS */

int wifi_epdg_gateway_pfs(const char *mcc, const char *mnc)
{
    ev("pfs? %s%s", mcc, mnc);
    return g_epdg_pfs;
}

int wifi_epdg_gateway_load(const char *mcc, const char *mnc, epdg_ip_t ips[EPDG_GW_MAX])
{
    (void)mcc;
    (void)mnc;
    for (int i = 0; i < g_epdg_gw && i < EPDG_GW_MAX; i++)
        snprintf(ips[i], sizeof(epdg_ip_t), "192.0.2.%d", i + 1);
    return g_epdg_gw;
}

int carrier_list_save_stock(const char *src, const char *dst)
{
    ev("save_stock %s %s", src, dst);
    return g_save_rc;
}

int carrier_list_fetch(const char *stock_path, const char *out_db, const char *out_apns)
{
    ev("fetch %s %s %s", stock_path, out_db, out_apns);
    if (g_fetch_rc == 0)
        add_exist(out_db);
    return g_fetch_rc;
}

#define DB "/data/carrierIds.xml"
#define STOCK "/data/carrierIds.stock.xml"
#define APNS "/data/carrier-apns.tsv"
#define GEN "/data/carrier-list.gen"
#define IDS "/base/etc/carrier/ids/carrierIds.xml"
#define DAY (24 * 3600)

#define E_SAVE "save_stock " IDS " " STOCK
#define E_FETCH "fetch " STOCK " " DB " " APNS
#define E_UPDATED "log [BBE] CARRIER_DB_UPDATED"
#define E_STAMP "write " GEN " [2] 644"
#define E_SYMLINK "symlink " IDS " -> " DB
#define E_LINKED "log [BBE] CARRIER_DB_LINKED"

/* A list on disk of this age with this stamp. */
static void list_on_disk(long age_seconds, const char *stamp)
{
    g_now = 1700000000;
    g_db_mtime = g_now - age_seconds;
    g_db_mtime_set = 1;
    g_stamp = stamp;
    add_exist(DB);
}

/* ====================================================================================== */
/* carrier_publish_refresh_list                                                                      */
/* ====================================================================================== */
static void t_refresh_fresh(void)
{
    list_on_disk(1000, "2");
    CHECK_INT("rc", carrier_publish_refresh_list(0), 0);
    EXPECT_NO_EVENTS();
}

static void t_refresh_fresh_edge(void)
{
    list_on_disk(30 * DAY - 1, "2");
    CHECK_INT("rc", carrier_publish_refresh_list(0), 0);
    EXPECT_NO_EVENTS();
}

static void t_refresh_exactly_30_days(void)
{
    list_on_disk(30 * DAY, "2");
    CHECK_INT("rc", carrier_publish_refresh_list(0), 1);
    EXPECT_EVENTS(E_SAVE, E_FETCH, E_UPDATED, E_STAMP, E_SYMLINK, E_LINKED);
}

static void t_refresh_older_than_30_days(void)
{
    list_on_disk(31 * DAY, "2");
    CHECK_INT("rc", carrier_publish_refresh_list(0), 1);
    EXPECT_EVENTS(E_SAVE, E_FETCH, E_UPDATED, E_STAMP, E_SYMLINK, E_LINKED);
    CHECK_STR("linked", link_target(IDS), DB);
}

static void t_refresh_stamp_missing(void)
{
    list_on_disk(1000, NULL);
    CHECK_INT("rc", carrier_publish_refresh_list(0), 1);
    EXPECT_EVENTS(E_SAVE, E_FETCH, E_UPDATED, E_STAMP, E_SYMLINK, E_LINKED);
}

static void t_refresh_stamp_different(void)
{
    list_on_disk(1000, "1");
    CHECK_INT("rc", carrier_publish_refresh_list(0), 1);
    EXPECT_EVENTS(E_SAVE, E_FETCH, E_UPDATED, E_STAMP, E_SYMLINK, E_LINKED);
}

static void t_refresh_stamp_with_newline(void)
{
    /* The stamp is compared as written: a trailing newline is a different stamp. */
    list_on_disk(1000, "2\n");
    CHECK_INT("rc", carrier_publish_refresh_list(0), 1);
    EXPECT_EVENTS(E_SAVE, E_FETCH, E_UPDATED, E_STAMP, E_SYMLINK, E_LINKED);
}

static void t_refresh_stamp_longer(void)
{
    list_on_disk(1000, "22");
    CHECK_INT("rc", carrier_publish_refresh_list(0), 1);
}

static void t_refresh_force(void)
{
    list_on_disk(1000, "2");
    CHECK_INT("rc", carrier_publish_refresh_list(1), 1);
    EXPECT_EVENTS(E_SAVE, E_FETCH, E_UPDATED, E_STAMP, E_SYMLINK, E_LINKED);
}

static void t_refresh_force_any_nonzero(void)
{
    list_on_disk(1000, "2");
    CHECK_INT("rc", carrier_publish_refresh_list(-3), 1);
}

static void t_refresh_no_list(void)
{
    g_now = 1700000000;
    g_stamp = "2";
    CHECK_INT("rc", carrier_publish_refresh_list(0), 1);
    EXPECT_EVENTS(E_SAVE, E_FETCH, E_UPDATED, E_STAMP, E_SYMLINK, E_LINKED);
}

static void t_refresh_already_linked(void)
{
    list_on_disk(31 * DAY, "2");
    set_link(IDS, DB);
    g_save_rc = -1; /* would fail, but the stock copy is skipped: the stock file is behind the link */
    CHECK_INT("rc", carrier_publish_refresh_list(0), 1);
    EXPECT_EVENTS(E_FETCH, E_UPDATED, E_STAMP);
    CHECK_STR("link kept", link_target(IDS), DB);
}

static void t_refresh_linked_elsewhere_copies_stock(void)
{
    list_on_disk(31 * DAY, "2");
    set_link(IDS, "/data/other.xml");
    CHECK_INT("rc", carrier_publish_refresh_list(0), 1);
    EXPECT_EVENTS(E_SAVE, E_FETCH, E_UPDATED, E_STAMP, "unlink " IDS, E_SYMLINK, E_LINKED);
    CHECK_STR("relinked", link_target(IDS), DB);
}

static void t_refresh_stock_copy_fails(void)
{
    list_on_disk(31 * DAY, "2");
    g_save_rc = -1;
    CHECK_INT("rc", carrier_publish_refresh_list(0), -1);
    EXPECT_EVENTS(E_SAVE, "log [BBE] CARRIER_DB_STOCK_COPY_FAILED");
}

static void t_refresh_stock_copy_fails_positive(void)
{
    list_on_disk(31 * DAY, "2");
    g_save_rc = 5;
    CHECK_INT("rc", carrier_publish_refresh_list(0), -1);
    EXPECT_EVENTS(E_SAVE, "log [BBE] CARRIER_DB_STOCK_COPY_FAILED");
}

static void t_refresh_fetch_fails(void)
{
    list_on_disk(31 * DAY, "2");
    g_fetch_rc = -1;
    CHECK_INT("rc", carrier_publish_refresh_list(0), -1);
    EXPECT_EVENTS(E_SAVE, E_FETCH, "log [BBE] CARRIER_DB_FETCH_FAILED");
}

static void t_refresh_fetch_fails_already_linked(void)
{
    list_on_disk(31 * DAY, "2");
    set_link(IDS, DB);
    g_fetch_rc = 2;
    CHECK_INT("rc", carrier_publish_refresh_list(0), -1);
    EXPECT_EVENTS(E_FETCH, "log [BBE] CARRIER_DB_FETCH_FAILED");
}

static void t_refresh_link_fails(void)
{
    list_on_disk(31 * DAY, "2");
    g_stock_at_ids = 1;
    CHECK_INT("rc", carrier_publish_refresh_list(0), 1);
    EXPECT_EVENTS(E_SAVE, E_FETCH, E_UPDATED, E_STAMP, E_SYMLINK,
                  "verbose pathmgr_symlink " IDS " -> " DB " failed: File exists", "log [BBE] CARRIER_DB_LINK_FAILED");
}

static void t_refresh_uses_data_path(void)
{
    snprintf(g_data_path, sizeof(g_data_path), "/alt/data");
    g_now = 1700000000;
    CHECK_INT("rc", carrier_publish_refresh_list(0), 1);
    EXPECT_EVENTS("save_stock " IDS " /alt/data/carrierIds.stock.xml",
                  "fetch /alt/data/carrierIds.stock.xml /alt/data/carrierIds.xml /alt/data/carrier-apns.tsv",
                  E_UPDATED, "write /alt/data/carrier-list.gen [2] 644", "symlink " IDS " -> /alt/data/carrierIds.xml",
                  E_LINKED);
}

/* A new list makes the next apply build the carrier XML again; a failed refresh does not. */
static int count_ev(const char *prefix)
{
    int n = 0;
    for (int i = 0; i < g_nev; i++)
        if (strncmp(g_ev[i], prefix, strlen(prefix)) == 0)
            n++;
    return n;
}

static void apply_world(void)
{
    g_carrier_id = 70;
    g_home_pps = "true_home_carrier:json:{\"mcc\":621,\"mnc\":50,\"npc\":1,\"id\":70,"
                 "\"preloadedConfigFile\":\"/etc/carrier/config/70.xml\",\"downloadedConfigFile\":\"\"}\n";
}

static void t_refresh_success_rebuilds_carrier_xml(void)
{
    apply_world();
    CHECK_INT("apply", carrier_publish_apply(), 1);
    CHECK_INT("built once", count_ev("build "), 1);
    CHECK_INT("apply again", carrier_publish_apply(), 1);
    CHECK_INT("not built again", count_ev("build "), 1);
    g_nev = 0;
    list_on_disk(31 * DAY, "2");
    CHECK_INT("refresh", carrier_publish_refresh_list(0), 1);
    g_nev = 0;
    CHECK_INT("apply after refresh", carrier_publish_apply(), 1);
    CHECK_INT("built again", count_ev("build "), 1);
}

static void t_refresh_failure_keeps_built_xml(void)
{
    apply_world();
    CHECK_INT("apply", carrier_publish_apply(), 1);
    g_nev = 0;
    list_on_disk(31 * DAY, "2");
    g_fetch_rc = -1;
    CHECK_INT("refresh", carrier_publish_refresh_list(0), -1);
    g_nev = 0;
    CHECK_INT("apply after failed refresh", carrier_publish_apply(), 1);
    CHECK_INT("not built again", count_ev("build "), 0);
}

static void t_refresh_nothing_to_do_keeps_built_xml(void)
{
    apply_world();
    CHECK_INT("apply", carrier_publish_apply(), 1);
    g_nev = 0;
    list_on_disk(1000, "2");
    CHECK_INT("refresh", carrier_publish_refresh_list(0), 0);
    CHECK_INT("apply", carrier_publish_apply(), 1);
    CHECK_INT("not built again", count_ev("build "), 0);
}

/* ====================================================================================== */
/* carrier_publish_link_list                                                                         */
/* ====================================================================================== */
static void t_link_list_missing(void)
{
    carrier_publish_link_list();
    EXPECT_NO_EVENTS();
    CHECK_STR("no link", link_target(IDS), NULL);
}

/* An install emptied data/ while our link stayed: the dead link goes, so the stock list shows again. */
static void t_link_dead_removed(void)
{
    set_link(IDS, DB);
    carrier_publish_link_list();
    EXPECT_EVENTS("unlink " IDS, "log [BBE] CARRIER_DB_DEAD_LINK_REMOVED");
    CHECK_STR("no link", link_target(IDS), NULL);
}

/* A link to something else (a built XML, say) is not ours to drop while the list is missing. */
static void t_link_missing_other_link_kept(void)
{
    set_link(IDS, "/data/old.xml");
    carrier_publish_link_list();
    EXPECT_NO_EVENTS();
    CHECK_STR("kept", link_target(IDS), "/data/old.xml");
}

static void t_link_already_linked(void)
{
    add_exist(DB);
    set_link(IDS, DB);
    carrier_publish_link_list();
    EXPECT_NO_EVENTS();
}

static void t_link_stock_list(void)
{
    add_exist(DB);
    carrier_publish_link_list();
    EXPECT_EVENTS(E_SYMLINK, E_LINKED);
    CHECK_STR("link", link_target(IDS), DB);
}

static void t_link_linked_elsewhere(void)
{
    add_exist(DB);
    set_link(IDS, "/data/carrierIds.stock.xml");
    carrier_publish_link_list();
    EXPECT_EVENTS("unlink " IDS, E_SYMLINK, E_LINKED);
    CHECK_STR("link", link_target(IDS), DB);
}

static void t_link_fails(void)
{
    add_exist(DB);
    g_symlink_rc = -1;
    g_symlink_errno = EPERM;
    carrier_publish_link_list();
    EXPECT_EVENTS(E_SYMLINK, "verbose pathmgr_symlink " IDS " -> " DB " failed: Operation not permitted",
                  "log [BBE] CARRIER_DB_LINK_FAILED");
}

static void t_link_over_a_real_file(void)
{
    /* The stock file is not a link: it is not removed, and the path manager refuses. */
    add_exist(DB);
    g_stock_at_ids = 1;
    carrier_publish_link_list();
    EXPECT_EVENTS(E_SYMLINK, "verbose pathmgr_symlink " IDS " -> " DB " failed: File exists",
                  "log [BBE] CARRIER_DB_LINK_FAILED");
}

static void t_link_elsewhere_then_fails(void)
{
    add_exist(DB);
    set_link(IDS, "/data/old.xml");
    g_symlink_rc = -1;
    g_symlink_errno = EACCES;
    carrier_publish_link_list();
    EXPECT_EVENTS("unlink " IDS, E_SYMLINK, "verbose pathmgr_symlink " IDS " -> " DB " failed: Permission denied",
                  "log [BBE] CARRIER_DB_LINK_FAILED");
    CHECK_STR("old link is gone", link_target(IDS), NULL);
}

static void t_link_uses_data_path(void)
{
    snprintf(g_data_path, sizeof(g_data_path), "/alt/data");
    add_exist("/alt/data/carrierIds.xml");
    carrier_publish_link_list();
    EXPECT_EVENTS("symlink " IDS " -> /alt/data/carrierIds.xml", E_LINKED);
}

/* ====================================================================================== */
/* carrier_publish_list_present                                                                      */
/* ====================================================================================== */
static void t_present_yes(void)
{
    add_exist(DB);
    CHECK_INT("rc", carrier_publish_list_present(), 1);
    EXPECT_NO_EVENTS();
}

static void t_present_no(void)
{
    add_exist(STOCK);
    add_exist(IDS);
    CHECK_INT("rc", carrier_publish_list_present(), 0);
}

static void t_present_data_path(void)
{
    add_exist(DB);
    snprintf(g_data_path, sizeof(g_data_path), "/alt/data");
    CHECK_INT("elsewhere", carrier_publish_list_present(), 0);
    add_exist("/alt/data/carrierIds.xml");
    CHECK_INT("there", carrier_publish_list_present(), 1);
}

/* ====================================================================================== */
/* per-carrier switch lookup, as carrier_publish.c does it                                 */
/* ====================================================================================== */
/* The SIM's carrier id, which find_carrier_xml() hands to switch_on(). */
static int sim_flag(switch_id_t id)
{
    return switch_on(id, carrier_lookup_id(g_sim.mcc, g_sim.mnc, g_sim.gid1));
}

static void t_flag_set(void)
{
    add_exist("/data/ims-ipv6-70");
    CHECK_INT("ims-ipv6", sim_flag(SWITCH_IMS_IPV6), 1);
    EXPECT_NO_EVENTS();
}

static void t_flag_not_shipped(void)
{
    add_exist("/data/ims-ipv6-70");
    CHECK_INT("other name", sim_flag(SWITCH_IMS_SIGNALLING), 0);
}

static void t_flag_other_carrier(void)
{
    add_exist("/data/ims-ipv6-71");
    CHECK_INT("other id", sim_flag(SWITCH_IMS_IPV6), 0);
}

static void t_flag_follows_carrier_id(void)
{
    g_carrier_id = 1234;
    add_exist("/data/ims-ipv6-1234");
    add_exist("/data/ims-ipv6-70");
    CHECK_INT("id 1234", sim_flag(SWITCH_IMS_IPV6), 1);
    switch_id_t unknown;
    CHECK_INT("not the name's own file", switch_from_name("ims-ipv6-70", &unknown), 0);
}

static void t_flag_no_carrier_id(void)
{
    g_carrier_id = -1;
    add_exist("/data/ims-ipv6--1");
    add_exist("/data/ims-ipv6-0");
    add_exist("/data/ims-ipv6-70");
    CHECK_INT("negative id", sim_flag(SWITCH_IMS_IPV6), 0);
    g_carrier_id = 0;
    CHECK_INT("zero id", sim_flag(SWITCH_IMS_IPV6), 0);
}

static void t_flag_looks_the_sim_up(void)
{
    add_exist("/data/ims-ipv6-70");
    snprintf(g_sim.mnc, sizeof(g_sim.mnc), "99");
    CHECK_INT("another SIM, unknown carrier", sim_flag(SWITCH_IMS_IPV6), 0);
}

static void t_flag_data_path(void)
{
    add_exist("/data/ims-ipv6-70");
    snprintf(g_data_path, sizeof(g_data_path), "/alt/data");
    CHECK_INT("elsewhere", sim_flag(SWITCH_IMS_IPV6), 0);
    add_exist("/alt/data/ims-ipv6-70");
    CHECK_INT("there", sim_flag(SWITCH_IMS_IPV6), 1);
}

/* ====================================================================================== */
/* carrier_publish_fix_before_lte                                                               */
/* ====================================================================================== */
#define DEFAULT_XML "/data/carrier-default-volte.xml"
#define E_PUBLISH_DEFAULT                                                                                           \
    "chmod " DEFAULT_XML " 644", "verbose Carrier XML resolved to: " DEFAULT_XML,                                   \
        "append " PPS_DATA_PATH " cdsc_xml::" DEFAULT_XML "\n"

static void t_fix_lte_up(void)
{
    g_carrier_id = -1;
    add_exist(DEFAULT_XML);
    g_lte_up = 1;
    carrier_publish_fix_before_lte();
    EXPECT_NO_EVENTS();
}

static void t_fix_lte_down_default_xml(void)
{
    g_carrier_id = -1;
    add_exist(DEFAULT_XML);
    g_lte_up = 0;
    carrier_publish_fix_before_lte();
    EXPECT_EVENTS("log [BBE] CARRIER_XML_FALLBACK: mcc=621 mnc=50", "data_gate " DEFAULT_XML " 0", "epdg " DEFAULT_XML " 0", E_PUBLISH_DEFAULT);
}

static void t_fix_lte_down_nothing_to_apply(void)
{
    g_carrier_id = -1;
    g_lte_up = 0;
    carrier_publish_fix_before_lte();
    EXPECT_NO_EVENTS();
}

static void t_fix_lte_down_hand_written_xml(void)
{
    g_carrier_id = 70;
    add_exist("/data/carrier-70-volte.xml");
    g_lte_up = 0;
    carrier_publish_fix_before_lte();
    /* The carrier manager object has no home carrier to publish, so the override stays as the way out. */
    EXPECT_EVENTS("data_gate /data/carrier-70-volte.xml 0", "epdg /data/carrier-70-volte.xml 0",
                  "chmod /data/carrier-70-volte.xml 644",
                  "symlink /base/etc/carrier/config/70.xml -> /data/carrier-70-volte.xml",
                  "log [BBE] CARRIER_LINK_FAILED: id=70", "chmod /data/carrier-70-volte.xml 644",
                  "verbose Carrier XML resolved to: /data/carrier-70-volte.xml",
                  "append " PPS_DATA_PATH " cdsc_xml::/data/carrier-70-volte.xml\n");
}

static void t_fix_lte_down_without_data(void)
{
    g_carrier_id = -1;
    add_exist(DEFAULT_XML);
    add_exist("/data/ims-without-data");
    g_lte_up = 0;
    carrier_publish_fix_before_lte();
    EXPECT_EVENTS("log [BBE] CARRIER_XML_FALLBACK: mcc=621 mnc=50", "data_gate " DEFAULT_XML " 1", "epdg " DEFAULT_XML " 0", E_PUBLISH_DEFAULT);
}

/* ---- The built XML gets the carrier's switches ---- */
static void t_flags_reach_build(void)
{
    apply_world();
    add_exist("/data/ims-ipv6-70");
    add_exist("/data/ims-signalling-70");
    add_exist("/data/ims-without-data");
    CHECK_INT("apply", carrier_publish_apply(), 1);
    CHECK_INT("one build", count_ev("build "), 1);
    CHECK_STR("args", g_ev[0],
              "build 70 621/50/ " CARRIER_CONFIG_DIR " /data/carrier-apns.tsv /data/carrier-auto-70-volte.xml ip=IPv6 sig=1 nodata=1");
}

/* ---- A switch turned off: the build must read the stock config, not our link to the last build ---- */
static void t_build_from_stock(void)
{
    apply_world();
    set_link(CARRIER_CONFIG_DIR "/70.xml", "/data/carrier-auto-70-volte.xml"); /* left by the last daemon */
    CHECK_INT("apply", carrier_publish_apply(), 1);
    CHECK_STR("link dropped first", g_ev[0], "unlink " CARRIER_CONFIG_DIR "/70.xml");
    CHECK_INT("then built", strncmp(g_ev[1], "build 70 ", 9), 0);
    CHECK_STR("linked again", link_target(CARRIER_CONFIG_DIR "/70.xml"), "/data/carrier-auto-70-volte.xml");
}

/* ---- The ePDG block follows g_wifi_calling, decided at start, not the switch file ---- */
static void apply_default_xml(void)
{
    g_carrier_id = -1;
    add_exist(DEFAULT_XML);
    g_epdg_gw = 2;
    CHECK_INT("apply", carrier_publish_apply(), 1);
}

static void t_epdg_on_without_switch_file(void)
{
    g_wifi_calling = 1;
    apply_default_xml();
    EXPECT_EVENTS("log [BBE] CARRIER_XML_FALLBACK: mcc=621 mnc=50", "data_gate " DEFAULT_XML " 0", "pfs? 62150",
                  "epdg " DEFAULT_XML " 1 192.0.2.1 192.0.2.2", E_PUBLISH_DEFAULT);
}

static void t_epdg_off_with_switch_file(void)
{
    g_wifi_calling = 0;
    add_exist("/data/wifi-calling");
    apply_default_xml();
    EXPECT_EVENTS("log [BBE] CARRIER_XML_FALLBACK: mcc=621 mnc=50", "data_gate " DEFAULT_XML " 0",
                  "epdg " DEFAULT_XML " 0 192.0.2.1 192.0.2.2", E_PUBLISH_DEFAULT);
}

/* PFS follows the list, only with Wi-Fi calling on, and is logged once however often the profile is built. */
static void t_epdg_pfs_from_list(void)
{
    g_wifi_calling = 1;
    g_epdg_pfs = 1;
    apply_default_xml();
    EXPECT_EVENTS("log [BBE] CARRIER_XML_FALLBACK: mcc=621 mnc=50", "data_gate " DEFAULT_XML " 0", "pfs? 62150",
                  "log [BBE] EPDG_PFS: on for 62150", "epdg " DEFAULT_XML " 1 pfs 192.0.2.1 192.0.2.2", E_PUBLISH_DEFAULT);
    apply_default_xml();
    EXPECT_EVENTS("log [BBE] CARRIER_XML_FALLBACK: mcc=621 mnc=50", "data_gate " DEFAULT_XML " 0", "pfs? 62150",
                  "epdg " DEFAULT_XML " 1 pfs 192.0.2.1 192.0.2.2", E_PUBLISH_DEFAULT);
    g_wifi_calling = 0;
    apply_default_xml();
    EXPECT_EVENTS("log [BBE] CARRIER_XML_FALLBACK: mcc=621 mnc=50", "data_gate " DEFAULT_XML " 0",
                  "epdg " DEFAULT_XML " 0 192.0.2.1 192.0.2.2", E_PUBLISH_DEFAULT);
}

int main(void)
{
    RUN(t_refresh_fresh);
    RUN(t_refresh_fresh_edge);
    RUN(t_refresh_exactly_30_days);
    RUN(t_refresh_older_than_30_days);
    RUN(t_refresh_stamp_missing);
    RUN(t_refresh_stamp_different);
    RUN(t_refresh_stamp_with_newline);
    RUN(t_refresh_stamp_longer);
    RUN(t_refresh_force);
    RUN(t_refresh_force_any_nonzero);
    RUN(t_refresh_no_list);
    RUN(t_refresh_already_linked);
    RUN(t_refresh_linked_elsewhere_copies_stock);
    RUN(t_refresh_stock_copy_fails);
    RUN(t_refresh_stock_copy_fails_positive);
    RUN(t_refresh_fetch_fails);
    RUN(t_refresh_fetch_fails_already_linked);
    RUN(t_refresh_link_fails);
    RUN(t_refresh_uses_data_path);
    RUN(t_refresh_success_rebuilds_carrier_xml);
    RUN(t_refresh_failure_keeps_built_xml);
    RUN(t_refresh_nothing_to_do_keeps_built_xml);
    RUN(t_link_list_missing);
    RUN(t_link_dead_removed);
    RUN(t_link_missing_other_link_kept);
    RUN(t_link_already_linked);
    RUN(t_link_stock_list);
    RUN(t_link_linked_elsewhere);
    RUN(t_link_fails);
    RUN(t_link_over_a_real_file);
    RUN(t_link_elsewhere_then_fails);
    RUN(t_link_uses_data_path);
    RUN(t_present_yes);
    RUN(t_present_no);
    RUN(t_present_data_path);
    RUN(t_flag_set);
    RUN(t_flag_not_shipped);
    RUN(t_flag_other_carrier);
    RUN(t_flag_follows_carrier_id);
    RUN(t_flag_no_carrier_id);
    RUN(t_flag_looks_the_sim_up);
    RUN(t_flag_data_path);
    RUN(t_fix_lte_up);
    RUN(t_fix_lte_down_default_xml);
    RUN(t_fix_lte_down_nothing_to_apply);
    RUN(t_fix_lte_down_hand_written_xml);
    RUN(t_fix_lte_down_without_data);
    RUN(t_flags_reach_build);
    RUN(t_build_from_stock);
    RUN(t_epdg_on_without_switch_file);
    RUN(t_epdg_off_with_switch_file);
    RUN(t_epdg_pfs_from_list);
    printf("%d of %d scenarios failed\n", g_failed, g_run);
    if (!g_failed)
        printf("carrier_list_refresh: all ok\n");
    return g_failed ? 1 : 0;
}
