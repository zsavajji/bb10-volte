/* Run with `make test`. Builds carrier_publish.c against a fake PPS, since it needs no phone for this. */
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

/* The real header needs QNX's slog2. */
#define PLATFORM_LOG_H
#define LOG_VERBOSE(...) ((void)0)
void log_msg(const char *fmt, ...);

static char g_link[600];
static int g_sleeps;
static ssize_t fake_readlink(char *buf, size_t size);
static int fake_unlink(void);
#define readlink(path, buf, size) fake_readlink(buf, size)
#define unlink(path) fake_unlink()
#define access(path, mode) 0
#define sleep(seconds) (g_sleeps++, 0)

#include "../src/carrier_publish.c"
#include "../src/switches.c"

#undef readlink
#undef unlink
#undef access
#undef sleep

#define XML "/data/carrier-70-volte.xml"
#define STOCK_PATH "/etc/carrier/config/70.xml"

sim_identity_t g_sim = {"621", "50", "", 0};
char g_data_path[512] = "/data";
char g_init_path[512] = "/init";
int g_wifi_calling;

static char g_home[256];
static char g_override[600];
static char g_signature[600];
static char g_last_log[128];
static int g_responsive;
static int g_override_writes;
static int g_home_writes;
static int g_radio_on, g_idle = 1, g_radio_stuck;
static char g_radio_trace[128]; /* radio commands and override writes, in order */
static char g_loads[1300];      /* every config cellular-control loaded, in order */
static char g_no_epdg[600];     /* the file whose ePDG was taken out */
static int g_copy_fails, g_strip_fails;

static ssize_t fake_readlink(char *buf, size_t size)
{
    size_t len = strlen(g_link);
    assert(len < size);
    memcpy(buf, g_link, len);
    return (ssize_t)len;
}

static int fake_unlink(void)
{
    g_link[0] = '\0';
    return 0;
}

void log_msg(const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    vsnprintf(g_last_log, sizeof(g_last_log), fmt, args);
    va_end(args);
}

/* The list stamp is the one file these tests keep on disk. */
int read_file(const char *path, char *buf, size_t max_len)
{
    if (strstr(path, CARRIER_GEN_NAME))
    {
        FILE *f = fopen(path, "r");
        size_t n = f ? fread(buf, 1, max_len - 1, f) : 0;
        if (f)
            fclose(f);
        if (n == 0)
            return -1;
        buf[n] = '\0';
        return (int)n;
    }
    if (strcmp(path, PPS_DATA_PATH) == 0)
        return snprintf(buf, max_len, "cdsc_xml::%s\n", g_override);
    return snprintf(buf, max_len, "%s", g_home);
}

int write_file(const char *path, const char *content, mode_t mode)
{
    (void)mode;
    FILE *f = fopen(path, "w");
    if (!f)
        return -1;
    fputs(content, f);
    fclose(f);
    return 0;
}

/* Behaves as seen on the phone: cellular-control reloads when the override changes. */
int append_file(const char *path, const char *content)
{
    if (strcmp(path, PPS_DATA_PATH) == 0)
    {
        g_override_writes++;
        strcat(g_radio_trace, g_radio_on ? "+" : "-");
        sscanf(content, "cdsc_xml::%599[^\n]", g_override);
        if (strcmp(content, "cdsc_xml::\n") == 0)
            g_override[0] = '\0';
        if (g_responsive)
        {
            snprintf(g_signature, sizeof(g_signature), "%s", g_override[0] ? g_override : STOCK_PATH);
            strcat(strcat(g_loads, g_signature), " ");
        }
    }
    else
    {
        g_home_writes++;
        snprintf(g_home, sizeof(g_home), "%s", content);
    }
    return 0;
}

int pps_attr_contains(const char *pps_path, const char *attr_name, const char *expected_val)
{
    if (strcmp(attr_name, "power_status") == 0)
        return strcmp(expected_val, g_radio_on ? "ON" : "OFF") == 0;
    if (strcmp(attr_name, "phone_state") == 0)
        return g_idle;
    (void)pps_path;
    return strstr(g_signature, expected_val) != NULL;
}

void radio_power_set(const char *state)
{
    strcat(g_radio_trace, state);
    if (strcmp(state, "ON") == 0 || !g_radio_stuck)
        g_radio_on = strcmp(state, "ON") == 0;
}
/* Their waits and retries are tested in test_radio_power.c; here only the order of commands counts. */
void radio_power_off(void) { radio_power_set("OFF"); }
int radio_power_on(void) { radio_power_set("ON"); return 1; }

/* Like procnto: an existing link is not replaced. */
int pathmgr_symlink(const char *path, const char *symlink)
{
    (void)symlink;
    if (g_link[0])
        return -1;
    snprintf(g_link, sizeof(g_link), "%s", path);
    return 0;
}

int carrier_lookup_id(const char *mcc, const char *mnc, const char *gid1)
{
    (void)mcc;
    (void)mnc;
    (void)gid1;
    return 70;
}

int carrier_profile_build(int carrier_id, const char *mcc, const char *mnc, const char *gid1, const char *config_dir,
                          const char *apns_path, const char *out_path, const char *ims_ip_type, int ims_signalling,
                          int without_data)
{
    (void)mcc;
    (void)mnc;
    (void)gid1;
    (void)without_data;
    (void)ims_ip_type;
    (void)ims_signalling;
    (void)carrier_id;
    (void)config_dir;
    (void)apns_path;
    (void)out_path;
    return 0;
}

int carrier_profile_set_data_gate(const char *path, int without_data)
{
    (void)path;
    (void)without_data;
    return 0;
}

int carrier_profile_set_epdg(const char *path, int on, int pfs, const char *const ips[], int n_ips)
{
    (void)pfs;
    (void)ips;
    (void)n_ips;
    if (strstr(path, "carrier-reload.xml"))
    {
        assert(!on);
        if (g_strip_fails)
            return -1;
        snprintf(g_no_epdg, sizeof(g_no_epdg), "%s", path);
    }
    return 0;
}

int wifi_epdg_gateway_load(const char *mcc, const char *mnc, epdg_ip_t ips[EPDG_GW_MAX])
{
    (void)mcc;
    (void)mnc;
    (void)ips;
    return 0;
}

int wifi_epdg_gateway_pfs(const char *mcc, const char *mnc)
{
    (void)mcc;
    (void)mnc;
    return 0;
}

int carrier_list_save_stock(const char *src, const char *dst)
{
    if (strstr(dst, "carrier-reload.xml"))
    {
        assert(strcmp(src, XML) == 0);
        return g_copy_fails ? -1 : 0;
    }
    return 0;
}

int carrier_list_fetch(const char *stock_path, const char *out_db, const char *out_apns)
{
    (void)stock_path;
    (void)out_db;
    (void)out_apns;
    return 0;
}

static void start_daemon(const char *home, int responsive)
{
    snprintf(g_home, sizeof(g_home), "%s", home);
    snprintf(g_signature, sizeof(g_signature), "%s", STOCK_PATH);
    g_override[0] = g_link[0] = g_last_log[0] = '\0';
    g_responsive = responsive;
    g_override_writes = g_home_writes = g_sleeps = 0;
    g_config_reloaded = 0;
    g_radio_trace[0] = g_loads[0] = g_no_epdg[0] = '\0';
}

static const char k_home_stock[] =
    "true_home_carrier:json:{\"mcc\":621,\"mnc\":50,\"npc\":1,\"id\":70,"
    "\"preloadedConfigFile\":\"/etc/carrier/config/70.xml\",\"downloadedConfigFile\":\"\"}\n";
static const char k_home_unknown[] =
    "true_home_carrier:json:{\"mcc\":621,\"mnc\":50,\"npc\":1,\"id\":-1,"
    "\"preloadedConfigFile\":\"\",\"downloadedConfigFile\":\"\"}\n";

int main(void)
{
    /* A stock-listed carrier: every value already matches, and it must still reload. */
    start_daemon(k_home_stock, 1);
    assert(carrier_publish_apply() == 1);
    assert(strcmp(g_link, XML) == 0);
    assert(g_home_writes == 0);
    assert(g_override_writes == 2);
    assert(g_override[0] == '\0');
    assert(strcmp(g_signature, STOCK_PATH) == 0);
    assert(strcmp(g_last_log, "[BBE] CARRIER_RELOADED") == 0);

    /* Startup can apply twice: the second time must not reload again. */
    assert(carrier_publish_apply() == 1);
    assert(g_override_writes == 2);
    /* A repaired Wi-Fi calling alias asks for the reload again. */
    g_last_log[0] = '\0';
    assert(carrier_publish_reload() == 1);
    assert(g_override_writes == 4);
    assert(strcmp(g_last_log, "[BBE] CARRIER_RELOADED") == 0);

    /* A link left by an earlier start (the built XML, before a hand-written one shipped) is replaced. */
    start_daemon(k_home_stock, 1);
    snprintf(g_link, sizeof(g_link), "/data/carrier-auto-70-volte.xml");
    assert(carrier_publish_apply() == 1);
    assert(strcmp(g_link, XML) == 0);
    assert(g_override[0] == '\0');
    assert(strcmp(g_last_log, "[BBE] CARRIER_RELOADED") == 0);

    /* Radio on: off before the first write, on again after the last one, and only once per reload. */
    start_daemon(k_home_stock, 1);
    g_radio_on = 1;
    assert(carrier_publish_apply() == 1);
    assert(strcmp(g_radio_trace, "OFF--ON") == 0);
    assert(strcmp(g_last_log, "[BBE] CARRIER_RELOADED") == 0);
    assert(carrier_publish_apply() == 1);
    assert(strcmp(g_radio_trace, "OFF--ON") == 0);

    /* It comes back on even if it never reports off, and even if the reload times out. */
    start_daemon(k_home_stock, 1);
    g_radio_stuck = 1;
    assert(carrier_publish_apply() == 1);
    assert(strcmp(g_radio_trace, "OFF++ON") == 0);
    g_radio_stuck = 0;
    start_daemon(k_home_stock, 0);
    assert(carrier_publish_apply() == 1);
    assert(strcmp(g_radio_trace, "OFF--ON") == 0);
    assert(g_radio_on == 1);

    /* Left alone in a call and in airplane mode (never turned on there); off and on with Wi-Fi calling too. */
    start_daemon(k_home_stock, 1);
    g_idle = 0;
    assert(carrier_publish_apply() == 1);
    assert(strcmp(g_radio_trace, "++") == 0);
    g_idle = 1;
    start_daemon(k_home_stock, 1);
    g_wifi_calling = 1;
    assert(carrier_publish_apply() == 1);
    assert(strcmp(g_radio_trace, "OFF--ON") == 0);

    /* With Wi-Fi calling the first load has no ePDG, so no tunnel can come up before the second one, which has it.
       If the copy cannot be made, the profile itself is loaded, as without Wi-Fi calling. */
    assert(strcmp(g_no_epdg, "/data/carrier-reload.xml") == 0);
    assert(strcmp(g_loads, "/data/carrier-reload.xml " STOCK_PATH " ") == 0);
    assert(strcmp(g_link, XML) == 0 && strcmp(g_last_log, "[BBE] CARRIER_RELOADED") == 0);
    for (int i = 0; i < 2; i++)
    {
        g_copy_fails = i == 0;
        g_strip_fails = i == 1;
        start_daemon(k_home_stock, 1);
        assert(carrier_publish_apply() == 1);
        assert(strcmp(g_loads, XML " " STOCK_PATH " ") == 0);
    }
    g_copy_fails = g_strip_fails = 0;
    g_wifi_calling = 0;
    start_daemon(k_home_stock, 1);
    assert(carrier_publish_apply() == 1);
    assert(strcmp(g_loads, XML " " STOCK_PATH " ") == 0);
    start_daemon(k_home_stock, 1);
    g_radio_on = 0;
    assert(carrier_publish_apply() == 1);
    assert(strcmp(g_radio_trace, "--") == 0);

    /* A carrier the lookup didn't find reloads the same way. */
    start_daemon(k_home_unknown, 1);
    assert(carrier_publish_apply() == 1);
    assert(g_home_writes == 1);
    assert(g_override_writes == 2);
    assert(g_override[0] == '\0');

    /* If cellular-control never answers, startup carries on with APN edits still possible. */
    start_daemon(k_home_stock, 0);
    assert(carrier_publish_apply() == 1);
    assert(g_override[0] == '\0');
    assert(g_sleeps <= CARRIER_RELOAD_WAIT_SECONDS);
    assert(strcmp(g_last_log, "[BBE] CARRIER_RELOAD_TIMEOUT") == 0);

    /* A fresh list waits its month, unless its stamp isn't this build's. */
    char dir[] = "/tmp/reload-test-XXXXXX", db[600], gen[600], buf[16] = "";
    assert(mkdtemp(dir));
    snprintf(g_data_path, sizeof(g_data_path), "%s", dir);
    snprintf(db, sizeof(db), "%s/" CARRIER_DB_NAME, dir);
    snprintf(gen, sizeof(gen), "%s/" CARRIER_GEN_NAME, dir);
    fclose(fopen(db, "w"));
    assert(write_file(gen, CARRIER_LIST_GEN, 0644) == 0);
    g_last_log[0] = '\0';
    assert(carrier_publish_refresh_list(0) == 0);
    assert(g_last_log[0] == '\0');
    assert(carrier_publish_list_present() == 1);
    /* 1: it downloaded a new list, which is what makes the app's buttons restart the daemon. */
    assert(write_file(gen, "0", 0644) == 0);
    assert(carrier_publish_refresh_list(0) == 1);
    assert(strcmp(g_last_log, "[BBE] CARRIER_DB_UPDATED") == 0 || strcmp(g_last_log, "[BBE] CARRIER_DB_LINKED") == 0);
    assert(read_file(gen, buf, sizeof(buf)) > 0 && strcmp(buf, CARRIER_LIST_GEN) == 0);
    /* A list from before the stamp existed has none. */
    remove(gen);
    assert(carrier_publish_refresh_list(0) == 1);
    remove(gen);
    remove(db);
    rmdir(dir);

    /* Ensure 0700 parent directories of carrier XML become 0711 (g+x,o+x) without breaking existing modes. */
    char proot[] = "/tmp/perms-test-XXXXXX";
    char psub[512];
    char pdata[544];
    char pxml[576];
    struct stat pst;
    assert(mkdtemp(proot));
    snprintf(psub, sizeof(psub), "%s/addon", proot);
    snprintf(pdata, sizeof(pdata), "%s/data", psub);
    snprintf(pxml, sizeof(pxml), "%s/carrier-36-volte.xml", pdata);
    assert(mkdir(psub, 0700) == 0);
    assert(mkdir(pdata, 0700) == 0);
    assert(chmod(psub, 0700) == 0 && chmod(pdata, 0700) == 0);
    assert(write_file(pxml, "<carrier/>", 0644) == 0);
    assert(ensure_parent_traverse(pxml) == 0);
    assert(stat(psub, &pst) == 0 && (pst.st_mode & 0777) == 0711);
    assert(stat(pdata, &pst) == 0 && (pst.st_mode & 0777) == 0711);
    remove(pxml);
    rmdir(pdata);
    rmdir(psub);
    rmdir(proot);

    puts("carrier reload tests passed");
    return 0;
}
