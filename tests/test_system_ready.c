/* Characterization test for src/radio_state.c and src/daemon_ready.c: pps_attr_contains(),
 * radio_state_read(), radio_state_ready(), the ims-without-data switch, radio_state_log_transition(),
 * ims_status_incoming_ready(), sim_identity_changed(), daemon_ready_check() and daemon_ready_wait().
 * (sim_identity_parse() and sim_identity_hash() are pinned by test_sim_carrier.c.)
 *
 * It pins today's behaviour so the file can be restructured without changing it. libc calls (sleep,
 * access) and neighbour modules are replaced by fakes that record one event line each; a scenario's
 * event list is compared whole. Only EFFECTS are recorded: commands to other modules, sleeps, exits
 * and log lines. Queries (PPS reads, the flag file, carrier_mgr's slog marker) are not recorded: they
 * are served from fake PPS objects per path, and change over time through the fake clock or after the
 * Nth sleep. Each scenario runs in a forked child, since radio_state.c keeps state in statics the
 * test never touches.
 *
 * Build and run (from the repo root):
 *   cc -std=gnu99 -Wall -Wno-unused-function -Isrc -Itests/qnx tests/test_system_ready.c -o build/test_system_ready && ./build/test_system_ready
 */
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

/* The real header needs QNX's slog2. */
#define PLATFORM_LOG_H
void log_msg(const char *fmt, ...);
void bbe_exit_fail(const char *err_msg, int code);
static void ev_verbose(const char *fmt, ...);
#define LOG_VERBOSE(...) ev_verbose(__VA_ARGS__)

/* ---- Event log: every effect on the outside world, in order ---- */
#define MAX_EV 600
static char g_ev[MAX_EV][256];
static int g_nev;

static void ev(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    if (g_nev < MAX_EV)
        vsnprintf(g_ev[g_nev++], sizeof(g_ev[0]), fmt, ap);
    va_end(ap);
}

static void ev_verbose(const char *fmt, ...)
{
    char text[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    ev("verbose %s", text);
}

void log_msg(const char *fmt, ...)
{
    char text[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    ev("log %s", text);
}

static void dump_events(const char *title, const char *const *list, int n)
{
    fprintf(stderr, "  %s:\n", title);
    for (int i = 0; i < n; i++)
        fprintf(stderr, "    %3d: [%s]\n", i, list[i]);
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
        g_nev = 0; /* a scenario may check several stages */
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
#define EXPECT_EVENTS(...) \
    do { const char *const want_[] = {__VA_ARGS__, NULL}; expect_events_at(__FILE__, __LINE__, want_); } while (0)
#define EXPECT_NONE() \
    do { const char *const want_[] = {NULL}; expect_events_at(__FILE__, __LINE__, want_); } while (0)

static void check_int_at(const char *file, int line, const char *what, long got, long want)
{
    if (got == want)
        return;
    fprintf(stderr, "FAIL %s:%d: %s: expected %ld, got %ld\n", file, line, what, want, got);
    _exit(1);
}
#define CHECK_INT(what, got, want) check_int_at(__FILE__, __LINE__, what, (long)(got), (long)(want))

static void check_str_at(const char *file, int line, const char *what, const char *got, const char *want)
{
    if (strcmp(got, want) == 0)
        return;
    fprintf(stderr, "FAIL %s:%d: %s\n  expected: [%s]\n  got:      [%s]\n", file, line, what, want, got);
    _exit(1);
}
#define CHECK_STR(what, got, want) check_str_at(__FILE__, __LINE__, what, got, want)

/* ---- Fake libc ---- */
static long g_now;              /* seconds, advanced by sleep() */
static int g_nsleep;            /* sleeps so far */
static void (*g_on_sleep)(int); /* called after each sleep with the count: the world changes */
static const char *g_flag;      /* the one path access() finds */

static unsigned int fake_sleep(unsigned int seconds)
{
    ev("sleep %u", seconds);
    g_now += seconds;
    g_nsleep++;
    if (g_on_sleep)
        g_on_sleep(g_nsleep);
    return 0;
}

static int fake_access(const char *path, int mode)
{
    if (mode != F_OK)
    {
        fprintf(stderr, "FAIL: access(%s, %d)\n", path, mode);
        _exit(1);
    }
    return g_flag && strcmp(path, g_flag) == 0 ? 0 : -1;
}

#define sleep(seconds) fake_sleep(seconds)
#define access(path, mode) fake_access(path, mode)

#include "platform_pps.c"
#include "sim_identity.c"
#include "radio_state.c"
#include "daemon_ready.c"
#include "status/sys/pps.h"
#include "ims_status.c"
#include "switches.c"

#undef sleep
#undef access

/* ---- Fake neighbours ---- */

/* switches.c links write_file(); only switch_set() calls it and this test never does. */
int write_file(const char *path, const char *content, mode_t mode)
{
    (void)path;
    (void)content;
    (void)mode;
    return -1;
}
char g_data_path[512] = "/test/data";
#define FLAG_PATH "/test/data/ims-without-data"
#define PHONE_PATH "/pps/services/phone/public/status"

static jmp_buf g_exit_jb;
void bbe_exit_fail(const char *err_msg, int code)
{
    ev("exit %s %d", err_msg, code);
    longjmp(g_exit_jb, 1);
}

void daemon_monitor_exit_if_stopped(void) { ev("daemon_monitor_exit_if_stopped"); }
void app_requests_init(void) { ev("app_requests_init"); }
static int g_restart_on_poll; /* on this answered pass the app flips a switch that starts the daemon over */
volatile sig_atomic_t g_restart_requested;
void app_requests_poll_busy(void)
{
    ev("app_requests_poll_busy");
    if (g_restart_on_poll && --g_restart_on_poll == 0)
        g_restart_requested = 1;
}
int daemon_monitor_run_until_stopped(int with_berry)
{
    ev("daemon_monitor_run_until_stopped %d", with_berry);
    return 0;
}
static int g_ims_pid, g_ims_stops;
int find_pid_by_name(const char *name, int self) { return strcmp(name, "ims_rrm") == 0 && self == 0 ? g_ims_pid : -1; }
void ims_service_stop(void)
{
    ev("ims_service_stop");
    g_ims_stops++;
    g_ims_pid = 0;
}
void carrier_publish_fix_before_lte(void) { ev("carrier_publish_fix_before_lte"); }
static char g_decided_for[16]; /* the SIM network wifi_calling_decide() saw */
int g_wifi_calling;
static int g_cached_gateway, g_dns_gateway;
bool wifi_calling_paused(void) { return false; }
bool wifi_calling_decide(bool lookup)
{
    ev("wifi_calling_decide %d", lookup);
    snprintf(g_decided_for, sizeof(g_decided_for), "%s/%s", g_sim.mcc, g_sim.mnc);
    g_wifi_calling = lookup ? g_dns_gateway : g_cached_gateway;
    return g_wifi_calling;
}

/* Fake PPS objects, one text per path (NULL: unreadable). */
static const char *g_radio, *g_uicc, *g_data, *g_phone, *g_ims, *g_ir92, *g_net;

int read_file(const char *path, char *buf, size_t max_len)
{
    const char *text;
    if (strcmp(path, PPS_RADIO_PATH) == 0)
        text = g_radio;
    else if (strcmp(path, PPS_UICC_PATH) == 0)
        text = g_uicc;
    else if (strcmp(path, PPS_DATA_PATH) == 0)
        text = g_data;
    else if (strcmp(path, PHONE_PATH) == 0)
        text = g_phone;
    else if (strcmp(path, PPS_IMS) == 0)
        text = g_ims;
    else if (strcmp(path, IR92_PATH) == 0)
        text = g_ir92;
    else if (strcmp(path, NET_STATUS_PATH) == 0)
        text = g_net;
    else
    {
        fprintf(stderr, "FAIL: read_file(%s)\n", path);
        _exit(1);
    }
    if (!text)
        return -1;
    snprintf(buf, max_len, "%s", text);
    return (int)strlen(buf);
}

/* carrier_mgr's newest slog marker: a rebrand is running until this time. */
static long g_busy_until;
int run_cmd_capture(const char *cmd, char *out, size_t max_len)
{
    (void)cmd;
    snprintf(out, max_len, "%s",
             g_now < g_busy_until
                 ? "Nov 13 14:30:14.913  carrier_mgr.6910044  low_rate_log  0  Start checking if we need to uninstall/preseed bars\n"
                 : "Nov 13 14:28:21.485  carrier_mgr.6910044  low_rate_log  0  Finished uninstall/preseed bars function\n");
    return (int)strlen(out);
}

/* One "name:encoding:value" line per call, like the real parser's attributes. Lines without two
   colons (object headers such as @status) are skipped. */
int ppsparse(char **pbuf, const char *objnames[], const char *attrnames[], pps_attrib_t *info, int flags)
{
    (void)objnames, (void)attrnames, (void)flags;
    for (;;)
    {
        char *line = *pbuf;
        if (!*line)
            return PPS_END;
        char *end = strchr(line, '\n');
        if (end)
            *end++ = '\0';
        *pbuf = end ? end : line + strlen(line);

        char *enc = strchr(line, ':');
        if (!enc)
            continue;
        *enc++ = '\0';
        char *val = strchr(enc, ':');
        if (!val)
            continue;
        info->attr_name = line;
        info->value = val + 1;
        return PPS_ATTRIBUTE;
    }
}

/* ---- The fake phone ---- */
#define SIM_GID "gid1::eeff\niccid::8949000000000000001\n"
#define SIM_HPLMN_234_30 "imsi_hplmn:json:{\"mcc\":\"234\",\"mnc\":\"30\"}\n"
#define UICC_OK "@status_private\n" SIM_GID SIM_HPLMN_234_30 "uicc_state:json:{\"state\":\"READY\"}\n"
#define UICC_PIN "@status_private\n" SIM_GID SIM_HPLMN_234_30 "uicc_state:json:{\"state\":\"PIN_REQUIRED\"}\n"
#define UICC_NO_HPLMN "@status_private\n" SIM_GID "uicc_state:json:{\"state\":\"READY\"}\n"
#define RADIO_LTE "@status_public\nnetwork_technology::lte\n"
#define RADIO_3G "@status_public\nnetwork_technology::umts\n"
#define DATA_ON "@status_persistent\ndata_service_mode::ON\n"
#define DATA_OFF_TXT "@status_persistent\ndata_service_mode::OFF\n"
#define PHONE_IDLE "@status\nphone_state::idle\n"
#define PHONE_ACTIVE "@status\nphone_state::active\n"
#define NET_WIFI "@status_public\ndefault_interface::bcm0\n"

static void world(void)
{
    g_radio = RADIO_LTE;
    g_uicc = UICC_OK;
    g_data = DATA_ON;
    g_phone = PHONE_IDLE;
    g_ims = "@status_public\nallowVoLteProvisioning::1\n";
    g_ir92 = "@ir92\nUsePreconditions:b:true\nSMS_Format::3GPP\n";
    g_flag = NULL;
    g_net = NULL;
    g_wifi_calling = 0;
    g_cached_gateway = 0;
    g_dns_gateway = 0;
}

#define LOST_LTE "log [BBE] DROPPED: LTE_LOST", "verbose Connection dropped: LTE network lost"
#define LOST_SIM "log [BBE] DROPPED: SIM_NOT_READY", "verbose Connection dropped: SIM status changed from READY"
#define LOST_DATA "log [BBE] DROPPED: DATA_OFF", "verbose Connection dropped: Cellular data disabled"
#define RESTORED                                                                                                    \
    "log [BBE] RESTORED: ALL_SERVICES_OK", "verbose All conditions satisfied (LTE, SIM, Data). Restoring IMS..."

/* ====================================================================================== */
/* 1. pps_attr_contains()                                                       */
/* ====================================================================================== */
static int pps_has(const char *text, const char *attr, const char *val)
{
    g_radio = text;
    return pps_attr_contains(PPS_RADIO_PATH, attr, val);
}

static void t_pps_check(void)
{
    const char *na = "network_technology";
    /* Present with the value. */
    CHECK_INT("lte", pps_has("@status_public\nnetwork_technology::lte\n", na, "lte"), 1);
    CHECK_INT("lte, no header", pps_has("network_technology::lte\n", na, "lte"), 1);
    CHECK_INT("lte, no final newline", pps_has("network_technology::lte", na, "lte"), 1);
    CHECK_INT("lte after others", pps_has("a::x\nb::y\nnetwork_technology::lte\nc::z\n", na, "lte"), 1);
    CHECK_INT("json value", pps_has("network_technology:json:{\"t\":\"lte\"}\n", na, "lte"), 1);
    /* Substring match, case sensitive. */
    CHECK_INT("substring", pps_has("network_technology::lte_advanced\n", na, "lte"), 1);
    CHECK_INT("substring in the middle", pps_has("network_technology::xltex\n", na, "lte"), 1);
    CHECK_INT("case", pps_has("network_technology::LTE\n", na, "lte"), 0);
    CHECK_INT("other value", pps_has("network_technology::umts\n", na, "lte"), 0);
    CHECK_INT("empty value", pps_has("network_technology::\n", na, "lte"), 0);
    /* Absent attribute, empty or unreadable object. */
    CHECK_INT("absent", pps_has("@status_public\npower_status::on\n", na, "lte"), 0);
    CHECK_INT("empty object", pps_has("", na, "lte"), 0);
    CHECK_INT("header only", pps_has("@status_public\n", na, "lte"), 0);
    CHECK_INT("unreadable", pps_has(NULL, na, "lte"), 0);
    /* Another attribute holds the value, or its name. */
    CHECK_INT("other attribute has value", pps_has("other::lte\n", na, "lte"), 0);
    CHECK_INT("value on another attr, ours differs", pps_has("network_technology::umts\nnote::lte\n", na, "lte"), 0);
    CHECK_INT("name as value", pps_has("other::network_technology\n", na, "lte"), 0);
    CHECK_INT("longer name", pps_has("network_technology_x::lte\n", na, "lte"), 0);
    CHECK_INT("shorter name", pps_has("network::lte\n", na, "lte"), 0);
    /* Repeated attribute: any match counts. */
    CHECK_INT("repeat, second matches", pps_has("network_technology::umts\nnetwork_technology::lte\n", na, "lte"), 1);
    CHECK_INT("repeat, first matches", pps_has("network_technology::lte\nnetwork_technology::umts\n", na, "lte"), 1);
    /* Reads the path it is given. */
    g_radio = "x::y\n";
    g_uicc = "uicc_state:json:{\"state\":\"READY\"}\n";
    CHECK_INT("path", pps_attr_contains(PPS_UICC_PATH, "uicc_state", UICC_READY), 1);
    CHECK_INT("path", pps_attr_contains(PPS_RADIO_PATH, "uicc_state", UICC_READY), 0);
    EXPECT_NONE();
}

/* ====================================================================================== */
/* 2. radio_state_read(), radio_state_ready(), the ims-without-data switch            */
/* ====================================================================================== */
static void state_is(int lte, int sim, int data)
{
    radio_state_t s = radio_state_read();
    check_int_at(__FILE__, __LINE__, "lte_ok", s.lte_ok, lte);
    check_int_at(__FILE__, __LINE__, "sim_ok", s.sim_ok, sim);
    check_int_at(__FILE__, __LINE__, "data_ok", s.data_ok, data);
}

static void t_get_state(void)
{
    world();
    state_is(1, 1, 1);

    g_radio = RADIO_3G;
    state_is(0, 1, 1);
    g_radio = NULL;
    state_is(0, 1, 1);
    g_radio = "@status_public\nnetwork_technology::lte_advanced\n";
    state_is(1, 1, 1);
    g_radio = RADIO_LTE;

    g_uicc = UICC_PIN;
    state_is(1, 0, 1);
    g_uicc = NULL;
    state_is(1, 0, 1);
    /* The state field is matched, so NOT_READY is not ready. */
    g_uicc = "uicc_state:json:{\"state\":\"NOT_READY\",\"add_info\":0,\"presence\":\"YES\"}\n";
    state_is(1, 0, 1);
    g_uicc = "uicc_state:json:{\"state\":\"READY\",\"add_info\":0,\"presence\":\"YES\"}\n";
    state_is(1, 1, 1);
    g_uicc = UICC_OK;

    g_data = DATA_OFF_TXT;
    state_is(1, 1, 0);
    g_data = NULL;
    state_is(1, 1, 0);
    g_data = "data_service_mode::ONLY_WIFI\n"; /* substring "ON" */
    state_is(1, 1, 1);
    g_data = DATA_ON;

    g_radio = RADIO_3G;
    g_uicc = UICC_PIN;
    g_data = DATA_OFF_TXT;
    state_is(0, 0, 0);
    EXPECT_NONE();
}

static void t_ims_without_data(void)
{
    world();
    CHECK_INT("no flag", switch_on(SWITCH_IMS_WITHOUT_DATA, 0), 0);
    g_flag = "/test/data/other";
    CHECK_INT("another file", switch_on(SWITCH_IMS_WITHOUT_DATA, 0), 0);
    g_flag = FLAG_PATH;
    CHECK_INT("flag", switch_on(SWITCH_IMS_WITHOUT_DATA, 0), 1);

    /* The flag overrides mobile data, and nothing else. */
    g_data = DATA_OFF_TXT;
    state_is(1, 1, 1);
    g_data = NULL;
    state_is(1, 1, 1);
    g_radio = RADIO_3G;
    g_uicc = UICC_PIN;
    state_is(0, 0, 1);

    /* The path follows g_data_path. */
    snprintf(g_data_path, sizeof(g_data_path), "/elsewhere");
    CHECK_INT("moved", switch_on(SWITCH_IMS_WITHOUT_DATA, 0), 0);
    g_flag = "/elsewhere/ims-without-data";
    CHECK_INT("moved flag", switch_on(SWITCH_IMS_WITHOUT_DATA, 0), 1);
    EXPECT_NONE();
}

static void t_is_state_ready(void)
{
    static const int want[8] = {0, 0, 0, 0, 0, 0, 0, 1}; /* index: lte * 4 + sim * 2 + data */
    for (int i = 0; i < 8; i++)
    {
        radio_state_t s = {(i >> 2) & 1, (i >> 1) & 1, i & 1};
        check_int_at(__FILE__, __LINE__, "radio_state_ready", radio_state_ready(&s), want[i]);
    }
    /* Any non-zero counts, and the result is 0 or 1. */
    radio_state_t big = {2, 3, 4};
    CHECK_INT("non-zero", radio_state_ready(&big), 1);
    radio_state_t neg = {-1, 1, 1};
    CHECK_INT("negative", radio_state_ready(&neg), 1);
}

/* network_service values from testers' phones. */
static void t_emergency_only(void)
{
    static const struct { unsigned long service; int want; } c[] = {
        {0x1000001, 1}, {0x1, 1},                        /* another carrier's LTE, or an attach refused */
        {0x3200400, 0}, {0x20040a, 0}, {0x1200400, 0},   /* registered on LTE */
        {0x1000401, 0},                                  /* TBayTel: IMS registered, no LTE data bit */
        {0, 0},
    };
    char text[80];
    g_radio = text;
    for (size_t i = 0; i < sizeof(c) / sizeof(c[0]); i++)
    {
        snprintf(text, sizeof(text), "@status_public\n[n]network_service:n:%lu\npower_status::ON\n", c[i].service);
        check_int_at(__FILE__, __LINE__, text, radio_state_emergency_only(), c[i].want);
    }
    g_radio = NULL;
    CHECK_INT("unreadable", radio_state_emergency_only(), 0);
}

static void t_wifi_only_state(void)
{
    g_radio = RADIO_3G;
    g_net = NET_WIFI;
    radio_state_t state = radio_state_read();
    CHECK_INT("Wi-Fi calling off", radio_state_ready(&state), 0);

    g_wifi_calling = 1;
    state = radio_state_read();
    CHECK_INT("Wi-Fi calling on", radio_state_ready(&state), 1);
    CHECK_INT("LTE is still absent", state.lte_ok, 0);

    g_data = DATA_OFF_TXT;
    state = radio_state_read();
    CHECK_INT("data is required", radio_state_ready(&state), 0);

    g_data = DATA_ON;
    g_net = NULL;
    state = radio_state_read();
    CHECK_INT("Wi-Fi lost", radio_state_ready(&state), 0);
    EXPECT_NONE();
}

/* ====================================================================================== */
/* 3. radio_state_log_transition()                                                               */
/* ====================================================================================== */
static void trans(int ol, int os, int od, int nl, int ns, int nd)
{
    radio_state_t o = {ol, os, od}, n = {nl, ns, nd};
    radio_state_log_transition(o, n);
}

static void t_transition_lost(void)
{
    trans(1, 1, 1, 0, 1, 1);
    EXPECT_EVENTS(LOST_LTE);
    trans(1, 1, 1, 1, 0, 1);
    EXPECT_EVENTS(LOST_SIM);
    trans(1, 1, 1, 1, 1, 0);
    EXPECT_EVENTS(LOST_DATA);
    /* Several at once: one line each, in the order LTE, SIM, data. */
    trans(1, 1, 1, 0, 0, 1);
    EXPECT_EVENTS(LOST_LTE, LOST_SIM);
    trans(1, 1, 1, 0, 1, 0);
    EXPECT_EVENTS(LOST_LTE, LOST_DATA);
    trans(1, 1, 1, 1, 0, 0);
    EXPECT_EVENTS(LOST_SIM, LOST_DATA);
    trans(1, 1, 1, 0, 0, 0);
    EXPECT_EVENTS(LOST_LTE, LOST_SIM, LOST_DATA);
}

static void t_transition_restored(void)
{
    /* From every not-ready state. */
    for (int i = 0; i < 7; i++)
    {
        trans((i >> 2) & 1, (i >> 1) & 1, i & 1, 1, 1, 1);
        EXPECT_EVENTS(RESTORED);
    }
}

static void t_transition_silent(void)
{
    trans(1, 1, 1, 1, 1, 1);
    EXPECT_NONE();
    /* Not ready before and after, whatever changed. */
    for (int o = 0; o < 7; o++)
        for (int n = 0; n < 7; n++)
        {
            trans((o >> 2) & 1, (o >> 1) & 1, o & 1, (n >> 2) & 1, (n >> 1) & 1, n & 1);
            EXPECT_NONE();
        }
}

/* ====================================================================================== */
/* 4. ims_status_incoming_ready()                                                                 */
/* ====================================================================================== */
static void t_incoming_ready(void)
{
    world();
    CHECK_INT("ready", ims_status_incoming_ready(), 1);

    g_ims = "@status_public\nallowVoLteProvisioning::0\n";
    CHECK_INT("provisioning 0", ims_status_incoming_ready(), 0);
    g_ims = "@status_public\nallowVoLteProvisioning::true\n";
    CHECK_INT("provisioning true", ims_status_incoming_ready(), 0);
    g_ims = "@status_public\nallowVoLteProvisioning::10\n";
    CHECK_INT("provisioning, substring", ims_status_incoming_ready(), 1);
    g_ims = "@status_public\nstatus::idle\n";
    CHECK_INT("no provisioning attribute", ims_status_incoming_ready(), 0);
    g_ims = "@status_public\nother::1\n";
    CHECK_INT("1 on another attribute", ims_status_incoming_ready(), 0);
    g_ims = NULL;
    CHECK_INT("ims object unreadable", ims_status_incoming_ready(), 0);
    g_ims = "@status_public\nallowVoLteProvisioning::1\n";

    g_ir92 = NULL;
    CHECK_INT("no ir92 file", ims_status_incoming_ready(), 0);
    g_ir92 = "";
    CHECK_INT("empty ir92 file", ims_status_incoming_ready(), 0);
    g_ir92 = "@ir92\nUsePreconditions:b:false\n";
    CHECK_INT("preconditions false", ims_status_incoming_ready(), 0);
    g_ir92 = "@ir92\nSMS_Format::3GPP\n";
    CHECK_INT("no preconditions line", ims_status_incoming_ready(), 0);
    g_ir92 = "@ir92\nSMS_Format::3GPP\nUsePreconditions:b:true\namr_modeset_list::0,2,4,7\n";
    CHECK_INT("line in the middle", ims_status_incoming_ready(), 1);
    g_ir92 = "UsePreconditions:b:true";
    CHECK_INT("bare line", ims_status_incoming_ready(), 1);
    g_ir92 = "usepreconditions:b:true\n";
    CHECK_INT("case", ims_status_incoming_ready(), 0);

    /* Both missing. */
    g_ims = NULL;
    g_ir92 = NULL;
    CHECK_INT("nothing", ims_status_incoming_ready(), 0);
    EXPECT_NONE();
}

/* ====================================================================================== */
/* 5. sim_identity_changed()                                                                */
/* ====================================================================================== */
static void known_sim(const char *mcc, const char *mnc, const char *gid1, unsigned long id)
{
    snprintf(g_sim.mcc, sizeof(g_sim.mcc), "%s", mcc);
    snprintf(g_sim.mnc, sizeof(g_sim.mnc), "%s", mnc);
    snprintf(g_sim.gid1, sizeof(g_sim.gid1), "%s", gid1);
    g_sim.id = id;
}

static void t_sim_changed(void)
{
    world();
    unsigned long id = sim_identity_hash(UICC_OK);
    known_sim("234", "30", "eeff", id);

    /* Same SIM. */
    CHECK_INT("same", sim_identity_changed(), 0);
    EXPECT_NONE();

    /* Another carrier. */
    g_uicc = "@status_private\ngid1::eeff\nimsi_hplmn:json:{\"mcc\":\"234\",\"mnc\":\"15\"}\nuicc_state:json:{\"state\":\"READY\"}\n";
    CHECK_INT("mnc", sim_identity_changed(), 1);
    EXPECT_EVENTS("log [BBE] SIM_CHANGED: mcc=234 mnc=15 (was 234 30)");
    g_uicc = "@status_private\ngid1::eeff\nimsi_hplmn:json:{\"mcc\":\"310\",\"mnc\":\"260\"}\nuicc_state:json:{\"state\":\"READY\"}\n";
    CHECK_INT("mcc", sim_identity_changed(), 1);
    EXPECT_EVENTS("log [BBE] SIM_CHANGED: mcc=310 mnc=260 (was 234 30)");
    /* A different GID1 is another carrier too; the line shows the same numbers on both sides. */
    g_uicc = "@status_private\ngid1::aa00\nimsi_hplmn:json:{\"mcc\":\"234\",\"mnc\":\"30\"}\nuicc_state:json:{\"state\":\"READY\"}\n";
    CHECK_INT("gid1", sim_identity_changed(), 1);
    EXPECT_EVENTS("log [BBE] SIM_CHANGED: mcc=234 mnc=30 (was 234 30)");
    g_uicc = "@status_private\nimsi_hplmn:json:{\"mcc\":\"234\",\"mnc\":\"30\"}\nuicc_state:json:{\"state\":\"READY\"}\n";
    CHECK_INT("gid1 gone", sim_identity_changed(), 1);
    EXPECT_EVENTS("log [BBE] SIM_CHANGED: mcc=234 mnc=30 (was 234 30)");

    /* No GID1 on both sides is the same carrier; the hashes then decide. */
    const char *no_gid1 = "@status_private\niccid::8949000000000000001\n" SIM_HPLMN_234_30 "uicc_state:json:{\"state\":\"READY\"}\n";
    g_uicc = no_gid1;
    known_sim("234", "30", "", sim_identity_hash(no_gid1));
    CHECK_INT("both without gid1", sim_identity_changed(), 0);
    EXPECT_NONE();
    known_sim("234", "30", "", sim_identity_hash(no_gid1) + 1);
    CHECK_INT("both without gid1, other SIM", sim_identity_changed(), 1);
    EXPECT_EVENTS("log [BBE] SIM_CHANGED: new SIM, same carrier");

    /* Same carrier, another SIM. */
    known_sim("234", "30", "eeff", id);
    g_uicc = "@status_private\ngid1::eeff\niccid::8949000000000000002\n" SIM_HPLMN_234_30 "uicc_state:json:{\"state\":\"READY\"}\n";
    CHECK_INT("new SIM", sim_identity_changed(), 1);
    EXPECT_EVENTS("log [BBE] SIM_CHANGED: new SIM, same carrier");

    /* A hash unknown on either side: nothing to compare. */
    known_sim("234", "30", "eeff", 0);
    CHECK_INT("old hash unknown", sim_identity_changed(), 0);
    known_sim("234", "30", "eeff", id);
    g_uicc = "@status_private\ngid1::eeff\n" SIM_HPLMN_234_30 "uicc_state:json:{\"state\":\"READY\"}\n";
    CHECK_INT("new hash unknown", sim_identity_changed(), 0);
    known_sim("234", "30", "eeff", 0);
    CHECK_INT("both unknown", sim_identity_changed(), 0);
    EXPECT_NONE();

    /* SIM not ready, whatever it says. */
    known_sim("234", "30", "eeff", id);
    g_uicc = "@status_private\ngid1::aa00\nimsi_hplmn:json:{\"mcc\":\"310\",\"mnc\":\"260\"}\nuicc_state:json:{\"state\":\"PIN_REQUIRED\"}\n";
    CHECK_INT("not ready", sim_identity_changed(), 0);
    g_uicc = "@status_private\ngid1::eeff\niccid::8949000000000000002\n" SIM_HPLMN_234_30 "uicc_state:json:{\"state\":\"PIN_REQUIRED\"}\n";
    CHECK_INT("not ready, other SIM", sim_identity_changed(), 0);
    /* Unreadable object, or no usable HPLMN. */
    g_uicc = NULL;
    CHECK_INT("unreadable", sim_identity_changed(), 0);
    g_uicc = UICC_NO_HPLMN;
    CHECK_INT("no hplmn", sim_identity_changed(), 0);
    g_uicc = "@status_private\ngid1::eeff\nimsi_hplmn:json:{\"mcc\":\"234\"}\nuicc_state:json:{\"state\":\"READY\"}\n";
    CHECK_INT("no mnc", sim_identity_changed(), 0);
    EXPECT_NONE();

    /* The globals are only read. */
    CHECK_STR("mcc", g_sim.mcc, "234");
    CHECK_STR("mnc", g_sim.mnc, "30");
    CHECK_STR("gid1", g_sim.gid1, "eeff");
    CHECK_INT("sim id", g_sim.id, id);
}

/* ====================================================================================== */
/* 6. daemon_ready_check()                                                                        */
/* ====================================================================================== */
/* Runs daemon_ready_check(); returns 1 when bbe_exit_fail() was called (it never returns in the daemon). */
static int run_ready_check(void)
{
    if (setjmp(g_exit_jb))
        return 1;
    daemon_ready_check();
    return 0;
}

static void t_ready_failures(void)
{
    /* All of them wrong at once: the first in priority order is reported, and only it. */
    world();
    g_phone = PHONE_ACTIVE;
    g_uicc = UICC_PIN;
    g_data = DATA_OFF_TXT;
    g_radio = RADIO_3G;
    CHECK_INT("exit", run_ready_check(), 1);
    EXPECT_EVENTS("exit CALL_ACTIVE 1");

    g_phone = NULL;
    CHECK_INT("exit", run_ready_check(), 1);
    EXPECT_EVENTS("exit CALL_ACTIVE 1");
    g_phone = "@status\nother::1\n";
    CHECK_INT("exit", run_ready_check(), 1);
    EXPECT_EVENTS("exit CALL_ACTIVE 1");

    g_phone = PHONE_IDLE;
    CHECK_INT("exit", run_ready_check(), 1);
    EXPECT_EVENTS("exit SIM_NOT_READY 1");
    g_uicc = NULL;
    CHECK_INT("exit", run_ready_check(), 1);
    EXPECT_EVENTS("exit SIM_NOT_READY 1");

    g_uicc = UICC_NO_HPLMN;
    CHECK_INT("exit", run_ready_check(), 1);
    EXPECT_EVENTS("exit SIM_UNSUPPORTED 1");

    g_uicc = UICC_OK;
    CHECK_INT("exit", run_ready_check(), 1);
    EXPECT_EVENTS("exit DATA_OFF 1");
    g_data = NULL;
    CHECK_INT("exit", run_ready_check(), 1);
    EXPECT_EVENTS("exit DATA_OFF 1");

    /* The knob lets the failed data check pass; LTE is then waited for, not failed. */
    g_flag = FLAG_PATH;
    g_radio = RADIO_LTE;
    CHECK_INT("exit", run_ready_check(), 0);
    EXPECT_NONE();
}

static void t_ready_fills_carrier(void)
{
    world();
    known_sim("111", "222", "abc", 77);
    CHECK_INT("exit", run_ready_check(), 0);
    EXPECT_NONE();
    CHECK_STR("mcc", g_sim.mcc, "234");
    CHECK_STR("mnc", g_sim.mnc, "30");
    CHECK_STR("gid1", g_sim.gid1, "eeff");
    CHECK_INT("sim id", g_sim.id, sim_identity_hash(UICC_OK));
    CHECK_INT("sim id set", g_sim.id != 0, 1);

    /* A SIM without GID1 clears it, and one without an ICCID has hash 0. */
    g_uicc = "@status_private\n" SIM_HPLMN_234_30 "uicc_state:json:{\"state\":\"READY\"}\n";
    CHECK_INT("exit", run_ready_check(), 0);
    CHECK_STR("gid1 cleared", g_sim.gid1, "");
    CHECK_INT("sim id 0", g_sim.id, 0);
}

static void t_ready_fills_before_failing(void)
{
    /* The SIM is read before the data check: a DATA_OFF exit leaves the carrier filled in. */
    world();
    g_data = DATA_OFF_TXT;
    known_sim("111", "222", "abc", 77);
    CHECK_INT("exit", run_ready_check(), 1);
    EXPECT_EVENTS("exit DATA_OFF 1");
    CHECK_STR("mcc", g_sim.mcc, "234");
    CHECK_STR("mnc", g_sim.mnc, "30");
    CHECK_STR("gid1", g_sim.gid1, "eeff");
    CHECK_INT("sim id set", g_sim.id != 0, 1);

    /* SIM_UNSUPPORTED: a failed parse leaves g_sim as it was. */
    g_uicc = UICC_NO_HPLMN;
    known_sim("111", "222", "abc", 77);
    CHECK_INT("exit", run_ready_check(), 1);
    EXPECT_EVENTS("exit SIM_UNSUPPORTED 1");
    CHECK_STR("mcc", g_sim.mcc, "111");
    CHECK_STR("mnc", g_sim.mnc, "222");
    CHECK_STR("gid1", g_sim.gid1, "abc");
    CHECK_INT("sim id", g_sim.id, 77);

    /* A HPLMN with an MCC but no MNC: nothing is copied either. */
    g_uicc = "@status_private\ngid1::eeff\nimsi_hplmn:json:{\"mcc\":\"310\"}\nuicc_state:json:{\"state\":\"READY\"}\n";
    known_sim("111", "222", "abc", 77);
    CHECK_INT("exit", run_ready_check(), 1);
    EXPECT_EVENTS("exit SIM_UNSUPPORTED 1");
    CHECK_STR("mcc", g_sim.mcc, "111");
    CHECK_STR("mnc", g_sim.mnc, "222");
    CHECK_STR("gid1", g_sim.gid1, "abc");
}

static void lte_after_two_sleeps(int n)
{
    if (n == 2)
        g_radio = RADIO_LTE;
}

static void t_ready_waits_for_lte(void)
{
    world();
    g_radio = RADIO_3G;
    g_on_sleep = lte_after_two_sleeps;
    CHECK_INT("exit", run_ready_check(), 0);
    EXPECT_EVENTS("verbose LTE network not available. Waiting for LTE connection...", "log [BBE] WAITING_FOR_LTE",
                  "daemon_monitor_exit_if_stopped", "sleep 3", "daemon_monitor_exit_if_stopped", "sleep 3",
                  "verbose LTE network detected. Proceeding...", "log [BBE] LTE_CONNECTED");
    CHECK_STR("mcc", g_sim.mcc, "234");
}

static void lte_after_one_sleep(int n)
{
    if (n == 1)
        g_radio = RADIO_LTE;
}

static void t_ready_waits_for_lte_once(void)
{
    world();
    g_radio = NULL; /* an unreadable radio object is "no LTE" */
    g_on_sleep = lte_after_one_sleep;
    CHECK_INT("exit", run_ready_check(), 0);
    EXPECT_EVENTS("verbose LTE network not available. Waiting for LTE connection...", "log [BBE] WAITING_FOR_LTE",
                  "daemon_monitor_exit_if_stopped", "sleep 3", "verbose LTE network detected. Proceeding...",
                  "log [BBE] LTE_CONNECTED");
}

/* ====================================================================================== */
/* 7. daemon_ready_wait()                                                                   */
/* ====================================================================================== */
enum { OK, CALL, SIMNR, UNSUP, DATAOFF };

static void set_failure(int f)
{
    world();
    g_data = DATA_ON;
    switch (f)
    {
    case CALL: g_phone = PHONE_ACTIVE; break;
    case SIMNR: g_uicc = UICC_PIN; break;
    case UNSUP: g_uicc = UICC_NO_HPLMN; break;
    case DATAOFF: g_data = DATA_OFF_TXT; break;
    }
}

/* The failure in force after the Nth sleep. */
static const int g_script[] = {CALL, CALL, SIMNR, UNSUP, DATAOFF, DATAOFF, SIMNR, DATAOFF, OK};
static void run_script(int n)
{
    set_failure(n < (int)(sizeof(g_script) / sizeof(g_script[0])) ? g_script[n] : OK);
}

#define ES3 "daemon_monitor_exit_if_stopped", "sleep 3"

static void t_wait_ready_at_once(void)
{
    world();
    daemon_ready_wait();
    EXPECT_EVENTS("daemon_monitor_exit_if_stopped", "sleep 5", "wifi_calling_decide 0", "carrier_publish_fix_before_lte");
}

static void t_wait_wifi_without_gateway_cache(void)
{
    g_radio = RADIO_3G;
    g_net = NET_WIFI;
    g_flag = "/test/data/wifi-calling";
    g_dns_gateway = 1;
    CHECK_INT("gateway refreshed from Wi-Fi", daemon_ready_wait(), 1);
    EXPECT_EVENTS("daemon_monitor_exit_if_stopped", "sleep 5", "wifi_calling_decide 0",
                  "wifi_calling_decide 1", "log [BBE] READY_ON_WIFI");
}

static void t_wait_wifi_from_gateway_cache(void)
{
    g_radio = "@status_public\npower_status::OFF\n";
    g_net = NET_WIFI;
    g_cached_gateway = 1;
    CHECK_INT("gateway still to be refreshed", daemon_ready_wait(), 0);
    EXPECT_EVENTS("daemon_monitor_exit_if_stopped", "sleep 5", "wifi_calling_decide 0", "log [BBE] READY_ON_WIFI");
}

static void t_wait_failures_logged_on_change(void)
{
    set_failure(g_script[0]);
    g_on_sleep = run_script;
    daemon_ready_wait();
    EXPECT_EVENTS(
        "log [BBE] NOT_READY: CALL_ACTIVE", ES3,                       /* each failure is logged once... */
        ES3,
        "log [BBE] NOT_READY: SIM_NOT_READY", ES3,                     /* ...and again when it changes */
        "log [BBE] NOT_READY: SIM_UNSUPPORTED", ES3,
        "log [BBE] NOT_READY: DATA_OFF", "app_requests_init", "app_requests_poll_busy", ES3,
        "app_requests_poll_busy", ES3,                               /* init only once, poll every pass */
        "log [BBE] NOT_READY: SIM_NOT_READY", ES3,                     /* no poll for the other failures */
        "log [BBE] NOT_READY: DATA_OFF", "app_requests_poll_busy", ES3, /* logged again, no second init */
        "daemon_monitor_exit_if_stopped", "sleep 5", "wifi_calling_decide 0", "carrier_publish_fix_before_lte");
}

static void t_wait_busy_until(void)
{
    /* carrier_mgr busy for 14 s from the start; the 5 s settle sleep comes first. */
    world();
    g_busy_until = 14;
    daemon_ready_wait();
    EXPECT_EVENTS("daemon_monitor_exit_if_stopped", "sleep 5", "log [BBE] WAITING_FOR_CARRIER_MGR", ES3, ES3, ES3,
                  "log [BBE] CARRIER_MGR_DONE: waited 9s", "wifi_calling_decide 0", "carrier_publish_fix_before_lte");
}

#define X5 ES3, ES3, ES3, ES3, ES3
#define X10 X5, X5
#define X60 X10, X10, X10, X10, X10, X10

static void t_wait_busy_timeout(void)
{
    /* Busy for good: 60 sleeps of 3 s, then the timeout line, no "done" line, and the wait goes on. */
    world();
    g_busy_until = 1000000;
    daemon_ready_wait();
    EXPECT_EVENTS("daemon_monitor_exit_if_stopped", "sleep 5", "log [BBE] WAITING_FOR_CARRIER_MGR", X60,
                  "log [BBE] CARRIER_MGR_WAIT_TIMEOUT", "wifi_calling_decide 0", "carrier_publish_fix_before_lte");
    CHECK_INT("clock", g_now, 5 + 180);
}

static void t_wait_busy_ends_at_limit(void)
{
    /* Idle again at exactly 180 s: still "done", not a timeout. */
    world();
    g_busy_until = 5 + 180;
    daemon_ready_wait();
    EXPECT_EVENTS("daemon_monitor_exit_if_stopped", "sleep 5", "log [BBE] WAITING_FOR_CARRIER_MGR", X60,
                  "log [BBE] CARRIER_MGR_DONE: waited 180s", "wifi_calling_decide 0", "carrier_publish_fix_before_lte");
}

static void order_world(int n)
{
    /* Sleeps: 1 the failed pass, 2 the settle, 3 the carrier_mgr wait, 4 and 5 the LTE wait. */
    if (n == 1)
        g_data = DATA_ON;
    if (n == 5)
        g_radio = RADIO_LTE;
}

static void t_wait_whole_order(void)
{
    world();
    g_data = DATA_OFF_TXT;
    g_radio = RADIO_3G;
    g_busy_until = 3 + 5 + 1; /* busy at the first check after the settle, idle after one wait */
    g_on_sleep = order_world;
    daemon_ready_wait();
    EXPECT_EVENTS("log [BBE] NOT_READY: DATA_OFF", "app_requests_init", "app_requests_poll_busy", ES3,
                  "daemon_monitor_exit_if_stopped", "sleep 5", "log [BBE] WAITING_FOR_CARRIER_MGR", ES3,
                  "log [BBE] CARRIER_MGR_DONE: waited 3s", "wifi_calling_decide 0", "carrier_publish_fix_before_lte",
                  "verbose LTE network not available. Waiting for LTE connection...", "log [BBE] WAITING_FOR_LTE",
                  "app_requests_poll_busy", ES3, "app_requests_poll_busy", ES3,
                  "verbose LTE network detected. Proceeding...", "log [BBE] LTE_CONNECTED");
}

static void t_wait_lte_answers_app(void)
{
    /* No LTE, perhaps because of a switch: the app is answered, and flipping one starts the daemon over. */
    world();
    g_radio = RADIO_3G;
    g_restart_on_poll = 2;
    g_on_sleep = order_world;
    daemon_ready_wait();
    EXPECT_EVENTS("daemon_monitor_exit_if_stopped", "sleep 5", "wifi_calling_decide 0", "carrier_publish_fix_before_lte",
                  "verbose LTE network not available. Waiting for LTE connection...", "log [BBE] WAITING_FOR_LTE",
                  "app_requests_init", "app_requests_poll_busy", ES3, "app_requests_poll_busy",
                  "daemon_monitor_exit_if_stopped", "daemon_monitor_run_until_stopped 1", "sleep 3",
                  "app_requests_poll_busy", ES3, "app_requests_poll_busy", ES3,
                  "verbose LTE network detected. Proceeding...", "log [BBE] LTE_CONNECTED");
}

/* Registered, as ims_status_parse() reads it. */
#define IMS_REGISTERED "@status_public\nstatus::connected\ndefault_ran::LTE\ndeviceConfig:json:[\"VoLTE\"]\n"

static void data_on_after(int n)
{
    if (n == 3)
        g_data = DATA_ON;
}

static void t_wait_data_off_stops_ims(void)
{
    /* An ims_rrm registered from before the start: stopped once, as the monitor does when data goes off. */
    g_data = DATA_OFF_TXT;
    g_ims = IMS_REGISTERED;
    g_ims_pid = 77;
    g_on_sleep = data_on_after;
    daemon_ready_wait();
    EXPECT_EVENTS("log [BBE] NOT_READY: DATA_OFF", "log [BBE] DATA_OFF: stopping IMS, calls use 3G or 2G",
                  "ims_service_stop", "app_requests_init", "app_requests_poll_busy", ES3, "app_requests_poll_busy", ES3,
                  "app_requests_poll_busy", ES3, "daemon_monitor_exit_if_stopped", "sleep 5", "wifi_calling_decide 0",
                  "carrier_publish_fix_before_lte");
}

static void t_wait_data_off_leaves_ims(void)
{
    /* Not registered (the boot's own ims_rrm), or a status left by one that is gone: nothing to stop. */
    g_data = DATA_OFF_TXT;
    g_ims_pid = 77;
    g_on_sleep = data_on_after;
    daemon_ready_wait();
    CHECK_INT("stops", g_ims_stops, 0);
    g_data = DATA_OFF_TXT;
    g_ims = IMS_REGISTERED;
    g_ims_pid = 0;
    g_nsleep = 0;
    daemon_ready_wait();
    CHECK_INT("stops", g_ims_stops, 0);

    /* During a call the call comes first. */
    g_phone = PHONE_ACTIVE;
    g_data = DATA_OFF_TXT;
    g_ims_pid = 77;
    CHECK_STR("call first", ready_failure(), "CALL_ACTIVE");
}

static void t_wait_data_off_switch_restarts(void)
{
    /* A switch flipped in the app while data is off takes effect at once. */
    g_data = DATA_OFF_TXT;
    g_restart_on_poll = 2;
    g_on_sleep = data_on_after;
    daemon_ready_wait();
    EXPECT_EVENTS("log [BBE] NOT_READY: DATA_OFF", "app_requests_init", "app_requests_poll_busy", ES3,
                  "app_requests_poll_busy", "daemon_monitor_exit_if_stopped", "daemon_monitor_run_until_stopped 1",
                  "sleep 3", "app_requests_poll_busy", ES3, "daemon_monitor_exit_if_stopped", "sleep 5",
                  "wifi_calling_decide 0", "carrier_publish_fix_before_lte");
    CHECK_INT("flag", g_restart_requested, 0);
}

#define UICC_OTHER "@status_private\ngid1::eeff\nimsi_hplmn:json:{\"mcc\":\"310\",\"mnc\":\"260\"}\nuicc_state:json:{\"state\":\"READY\"}\n"

static void sim_swapped_then_lte(int n)
{
    /* Sleeps: 1 the settle, 2 the first LTE wait (the SIM is swapped), 3 the second (LTE comes). */
    if (n == 2)
        g_uicc = UICC_OTHER;
    if (n == 3)
        g_radio = RADIO_LTE;
}

static void t_wait_lte_sim_swapped(void)
{
    /* Another carrier's SIM put in while waiting for LTE: the old profile may keep LTE away for good, so the
       daemon starts over in the same pass. */
    world();
    g_radio = RADIO_3G;
    g_on_sleep = sim_swapped_then_lte;
    daemon_ready_wait();
    EXPECT_EVENTS("daemon_monitor_exit_if_stopped", "sleep 5", "wifi_calling_decide 0", "carrier_publish_fix_before_lte",
                  "verbose LTE network not available. Waiting for LTE connection...", "log [BBE] WAITING_FOR_LTE",
                  "app_requests_init", "app_requests_poll_busy", ES3, "app_requests_poll_busy",
                  "log [BBE] SIM_CHANGED: mcc=310 mnc=260 (was 234 30)", "daemon_monitor_exit_if_stopped",
                  "daemon_monitor_run_until_stopped 1", "sleep 3", "verbose LTE network detected. Proceeding...",
                  "log [BBE] LTE_CONNECTED");
}

static void sim_swapped_in_check(int n)
{
    if (n == 1)
        g_uicc = UICC_OTHER;
    if (n == 2)
        g_radio = RADIO_LTE;
}

static void t_ready_check_sim_swapped(void)
{
    /* The "check" action answers nobody and starts nothing over: it does not look at the SIM while it waits. */
    world();
    g_radio = RADIO_3G;
    g_on_sleep = sim_swapped_in_check;
    CHECK_INT("exit", run_ready_check(), 0);
    EXPECT_EVENTS("verbose LTE network not available. Waiting for LTE connection...", "log [BBE] WAITING_FOR_LTE",
                  "daemon_monitor_exit_if_stopped", "sleep 3", "daemon_monitor_exit_if_stopped", "sleep 3",
                  "verbose LTE network detected. Proceeding...", "log [BBE] LTE_CONNECTED");
}

static void t_wait_data_knob(void)
{
    /* With the knob on, data off is not a failure, and the settings app is not woken for it. */
    world();
    g_data = DATA_OFF_TXT;
    g_flag = FLAG_PATH;
    daemon_ready_wait();
    EXPECT_EVENTS("daemon_monitor_exit_if_stopped", "sleep 5", "wifi_calling_decide 0", "carrier_publish_fix_before_lte");
}

static void t_wait_carrier_filled(void)
{
    world();
    known_sim("111", "222", "abc", 77);
    daemon_ready_wait();
    CHECK_STR("mcc", g_sim.mcc, "234");
    CHECK_STR("mnc", g_sim.mnc, "30");
    CHECK_STR("gid1", g_sim.gid1, "eeff");
    CHECK_INT("sim id", g_sim.id, sim_identity_hash(UICC_OK));
    CHECK_STR("Wi-Fi calling decided for the new SIM", g_decided_for, "234/30");
}

/* ====================================================================================== */
/* Harness: each scenario in a forked child, so the statics of radio_state.c start fresh. */
/* ====================================================================================== */
static int g_failed;

static void run(const char *name, void (*fn)(void))
{
    fflush(NULL);
    pid_t pid = fork();
    if (pid < 0)
    {
        perror("fork");
        exit(2);
    }
    if (pid == 0)
    {
        alarm(20); /* a loop that no longer ends fails the scenario */
        g_nev = 0;
        g_now = 0;
        world();
        fn();
        _exit(0);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
    {
        fprintf(stderr, "FAILED: %s\n", name);
        g_failed++;
    }
}
#define RUN(fn) run(#fn, fn)

int main(void)
{
    RUN(t_pps_check);
    RUN(t_get_state);
    RUN(t_ims_without_data);
    RUN(t_is_state_ready);
    RUN(t_emergency_only);
    RUN(t_wifi_only_state);
    RUN(t_transition_lost);
    RUN(t_transition_restored);
    RUN(t_transition_silent);
    RUN(t_incoming_ready);
    RUN(t_sim_changed);
    RUN(t_ready_failures);
    RUN(t_ready_fills_carrier);
    RUN(t_ready_fills_before_failing);
    RUN(t_ready_waits_for_lte);
    RUN(t_ready_waits_for_lte_once);
    RUN(t_wait_ready_at_once);
    RUN(t_wait_wifi_without_gateway_cache);
    RUN(t_wait_wifi_from_gateway_cache);
    RUN(t_wait_failures_logged_on_change);
    RUN(t_wait_busy_until);
    RUN(t_wait_busy_timeout);
    RUN(t_wait_busy_ends_at_limit);
    RUN(t_wait_whole_order);
    RUN(t_wait_lte_answers_app);
    RUN(t_wait_data_off_stops_ims);
    RUN(t_wait_data_off_leaves_ims);
    RUN(t_wait_data_off_switch_restarts);
    RUN(t_wait_lte_sim_swapped);
    RUN(t_ready_check_sim_swapped);
    RUN(t_wait_data_knob);
    RUN(t_wait_carrier_filled);

    if (g_failed)
    {
        fprintf(stderr, "test_system_ready: %d scenario(s) failed\n", g_failed);
        return 1;
    }
    puts("test_system_ready: OK");
    return 0;
}
