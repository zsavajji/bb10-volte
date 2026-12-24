/* Characterization test for the status decoders of the daemon: src/daemon_self_test.c (daemon_self_test_ims_status() and
 * daemon_self_test_voice_flag_and_routes(), which only ran on the phone through --self-test), the PPS decoders of
 * src/daemon_indicator.c (ims_status_parse, ims_status_registered, daemon_indicator_icon_state, daemon_indicator_pid) and
 * src/ims_voice_flag.c (ims_voice_flag_next, ims_voice_flag_sync).
 *
 * It pins today's behaviour so the files can be restructured without changing it. The PPS decoder
 * of libpps is replaced by tests/qnx/status/sys/pps.h, a small model of PPS text; PPS objects the
 * code reads are scripted per path, and every write (append_file) and log line is an event.
 * Each scenario runs in a forked child, since ims_voice_flag.c keeps state in a static.
 *
 * Build and run (from the repo root):
 *   cc -std=gnu99 -Wall -Wno-unused-function -Isrc -Itests/qnx/status -Itests/qnx tests/test_ims_status.c -o build/test_ims_status && ./build/test_ims_status
 */
#include "check_fake.h"

#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <sys/pps.h>

/* ---- Scripted PPS objects: path -> text; anything else cannot be read ---- */
static const char *g_obj_path[4];
static const char *g_obj_text[4];
static int g_nobj;

static void script_object(const char *path, const char *text)
{
    int i;
    for (i = 0; i < g_nobj && strcmp(g_obj_path[i], path) != 0; i++)
        ;
    g_obj_path[i] = path;
    g_obj_text[i] = text;
    if (i == g_nobj)
        g_nobj++;
}

int read_file(const char *path, char *buf, size_t max_len)
{
    for (int i = 0; i < g_nobj; i++)
        if (strcmp(path, g_obj_path[i]) == 0)
            return snprintf(buf, max_len, "%s", g_obj_text[i]);
    return -1;
}

int append_file(const char *path, const char *content)
{
    ev("append %s %s", path, content);
    return 0;
}

/* ---- daemon_indicator_pid(): the lock file the monitor holds ---- */
static int g_lock_open_ok = 1;
static int g_lock_getlk_rc;
static short g_lock_type = F_UNLCK;
static int g_lock_pid;

static int fake_open(const char *path, int flags, ...)
{
    if (!g_lock_open_ok || strcmp(path, "/var/tmp/bb10-volte/volte-berry.lock") != 0 || flags != (O_RDWR | O_CLOEXEC))
        return -1;
    return 77;
}

static int fake_fcntl(int fd, int cmd, ...)
{
    va_list ap;
    va_start(ap, cmd);
    struct flock *lock = va_arg(ap, struct flock *);
    va_end(ap);
    if (fd != 77 || cmd != F_GETLK || lock->l_type != F_WRLCK)
        return -1;
    if (g_lock_getlk_rc == 0)
    {
        lock->l_type = g_lock_type;
        lock->l_pid = g_lock_pid;
    }
    return g_lock_getlk_rc;
}

static int fake_close(int fd)
{
    if (fd == 77)
    {
        ev("close lock");
        return 0;
    }
    return close(fd);
}

#define open fake_open
#define fcntl fake_fcntl
#define close fake_close
#include "../src/daemon_indicator.c"
#include "../src/ims_status.c"
#include "../src/ims_voice_flag.c"
#include "../src/ims_routes.c"
#include "../src/daemon_self_test.c"
#undef open
#undef fcntl
#undef close

/* ---- Neighbours the sources reference ---- */
int daemon_idle_open(struct pollfd *fds) { (void)fds; return 0; }
void daemon_idle_close(struct pollfd *fds, int count) { (void)fds, (void)count; }
void lifecycle_wake_workers(void) {}
void ims_snapshot_registered(int registered) { (void)registered; }
char g_init_path[512] = "/init";
char g_data_path[512] = "/data";
radio_state_t g_radio_state;

int lifecycle_start_worker(pthread_t *thread, void *(*fn)(void *))
{
    (void)thread;
    (void)fn;
    return -1;
}

/* For the Wi-Fi calling icon: is IMS on Wi-Fi. */
int g_wifi_calling;
static int g_ims_on_wifi;

int pps_attr_contains(const char *pps_path, const char *attr_name, const char *expected_val)
{
    if (strcmp(pps_path, PPS_IMS) == 0 && strcmp(attr_name, "default_ran") == 0 && strcmp(expected_val, "WIFI") == 0)
        return g_ims_on_wifi;
    return 0;
}

int mkdir_p(const char *path, mode_t mode)
{
    (void)path;
    (void)mode;
    return 0;
}

int run_cmd_capture(const char *cmd, char *out, size_t max_len) { (void)cmd; (void)out; (void)max_len; return 0; }


int run_cmd_spawn(char *const argv[], const char *log_path)
{
    (void)argv;
    (void)log_path;
    return 0;
}

/* ====================================================================================== */
/* daemon_self_test.c                                                                             */
/* ====================================================================================== */
static void t_self_test(void)
{
    cap_begin();
    int rc = daemon_self_test_ims_status();
    const char *out = cap_end();
    CHECK_INT("rc", rc, 0);
    CHECK_STR("stdout", out, "[BBE] PPS decoder: 7 cases passed\n");
    EXPECT_NO_EVENTS();
}

static void t_voice_flag_self_test(void)
{
    cap_begin();
    int rc = daemon_self_test_voice_flag_and_routes();
    const char *out = cap_end();
    CHECK_INT("rc", rc, 0);
    CHECK_STR("stdout", out, "[BBE] Voice flag: 5 cases passed\n[BBE] Route parser: 4 cases passed\n");
    EXPECT_NO_EVENTS();
}

/* ====================================================================================== */
/* ims_status_parse                                                                    */
/* ====================================================================================== */
#define HEAD "@status_public\n"
#define OK_STATUS "status::connected\n"
#define OK_RAN "default_ran::LTE\n"
#define OK_CFG "deviceConfig:json:[\"VoLTE\"]\n"

static const struct
{
    const char *name;
    const char *pps;
    int want;
} k_parse[] = {
    {"all three", HEAD OK_STATUS OK_RAN OK_CFG, 1},
    {"no header", OK_STATUS OK_RAN OK_CFG, 1},
    {"delta flags", HEAD "[n]status::connected\n[n]default_ran::LTE\n[n]deviceConfig:json:[\"VoLTE\"]\n", 1},
    {"order: config first", HEAD OK_CFG OK_RAN OK_STATUS, 1},
    {"order: ran first", HEAD OK_RAN OK_CFG OK_STATUS, 1},
    {"unrelated attributes around", HEAD "foo::bar\n" OK_STATUS "n:n:5\n" OK_RAN "x:json:{\"a\":[1,2]}\n" OK_CFG "tail::z\n", 1},
    {"no trailing newline", HEAD OK_STATUS OK_RAN "deviceConfig:json:[\"VoLTE\"]", 1},
    {"VoLTE among others", HEAD OK_STATUS OK_RAN "deviceConfig:json:[\"SMS\",\"VoWiFi\",\"VoLTE\"]\n", 1},
    {"VoLTE with spaces", HEAD OK_STATUS OK_RAN "deviceConfig:json:[ \"SMS\" , \"VoLTE\" ]\n", 1},
    {"missing status", HEAD OK_RAN OK_CFG, 0},
    {"missing default_ran", HEAD OK_STATUS OK_CFG, 0},
    {"missing deviceConfig", HEAD OK_STATUS OK_RAN, 0},
    {"status disconnected", HEAD "status::disconnected\n" OK_RAN OK_CFG, 0},
    {"status connecting", HEAD "status::connecting\n" OK_RAN OK_CFG, 0},
    {"status capitalised", HEAD "status::Connected\n" OK_RAN OK_CFG, 0},
    {"status empty", HEAD "status::\n" OK_RAN OK_CFG, 0},
    {"WIFI: registered over the ePDG", HEAD OK_STATUS "default_ran::WIFI\n" OK_CFG, 1},
    {"WIFI, disconnected", HEAD "status::disconnected\ndefault_ran::WIFI\n" OK_CFG, 0},
    {"WIFI without VoLTE", HEAD OK_STATUS "default_ran::WIFI\ndeviceConfig:json:[\"SMS\"]\n", 0},
    {"lower case wifi", HEAD OK_STATUS "default_ran::wifi\n" OK_CFG, 0},
    {"WLAN", HEAD OK_STATUS "default_ran::WLAN\n" OK_CFG, 0},
    {"WLAN with VoWiFi", HEAD OK_STATUS "default_ran::WLAN\ndeviceConfig:json:[\"VoWiFi\",\"VoLTE\"]\n", 0},
    {"IWLAN", HEAD OK_STATUS "default_ran::IWLAN\n" OK_CFG, 0},
    {"lower case lte", HEAD OK_STATUS "default_ran::lte\n" OK_CFG, 0},
    {"LTE with a suffix", HEAD OK_STATUS "default_ran::LTE+\n" OK_CFG, 0},
    {"UMTS", HEAD OK_STATUS "default_ran::UMTS\n" OK_CFG, 0},
    {"deviceConfig without VoLTE", HEAD OK_STATUS OK_RAN "deviceConfig:json:[\"SMS\",\"VoWiFi\"]\n", 0},
    {"deviceConfig empty", HEAD OK_STATUS OK_RAN "deviceConfig:json:[]\n", 0},
    {"VoLTE in lower case", HEAD OK_STATUS OK_RAN "deviceConfig:json:[\"volte\"]\n", 0},
    {"VoLTE as a prefix", HEAD OK_STATUS OK_RAN "deviceConfig:json:[\"VoLTE2\"]\n", 0},
    {"deviceConfig is a string", HEAD OK_STATUS OK_RAN "deviceConfig::VoLTE\n", 0},
    {"deviceConfig is an object", HEAD OK_STATUS OK_RAN "deviceConfig:json:{\"a\":\"VoLTE\"}\n", 0},
    {"status is json, not a string", HEAD "status:json:5\n" OK_RAN OK_CFG, 0},
    {"malformed: array not closed", HEAD OK_STATUS OK_RAN "deviceConfig:json:[\"VoLTE\"\n", 0},
    {"malformed: bare word", HEAD OK_STATUS OK_RAN "deviceConfig:json:[VoLTE]\n", 0},
    {"malformed: trailing comma garbage", HEAD OK_STATUS OK_RAN "deviceConfig:json:[\"VoLTE\"}\n", 0},
    {"empty buffer", "", 0},
    {"header only", HEAD, 0},
    {"garbage", "hello world\n", 0},
};

static void t_parse_table(void)
{
    for (size_t i = 0; i < sizeof(k_parse) / sizeof(k_parse[0]); i++)
    {
        char buf[1024];
        snprintf(buf, sizeof(buf), "%s", k_parse[i].pps);
        if (ims_status_parse(buf) != k_parse[i].want)
        {
            fprintf(stderr, "FAIL parse case \"%s\": expected %d\n", k_parse[i].name, k_parse[i].want);
            _exit(1);
        }
    }
    EXPECT_NO_EVENTS();
}

/* ====================================================================================== */
/* ims_status_registered                                                                       */
/* ====================================================================================== */
static void t_connected_unreadable(void)
{
    CHECK_INT("rc", ims_status_registered(), 0);
    EXPECT_NO_EVENTS();
}

static void t_connected_yes(void)
{
    script_object("/pps/services/ims/status_public", HEAD OK_STATUS OK_RAN OK_CFG);
    CHECK_INT("rc", ims_status_registered(), 1);
    EXPECT_NO_EVENTS();
}

static void t_connected_no(void)
{
    script_object("/pps/services/ims/status_public", HEAD "status::disconnected\n" OK_RAN OK_CFG);
    CHECK_INT("rc", ims_status_registered(), 0);
}

static void t_connected_other_object_ignored(void)
{
    /* Only the IMS status object counts. */
    script_object("/pps/services/ims/status", HEAD OK_STATUS OK_RAN OK_CFG);
    script_object("/pps/services/ims/control", HEAD OK_STATUS OK_RAN OK_CFG);
    CHECK_INT("rc", ims_status_registered(), 0);
}

/* ====================================================================================== */
/* daemon_indicator_check                                                                         */
/* ====================================================================================== */
#define P_IMS "/pps/services/ims/status_public"
#define P_ICON "/pps/system/navigator/status/bb_service"
#define ICON_OBJ(state) "@bb_service\ndat:json:{\"bb_service\":{\"state\":\"" state "\"}}\n"

/* connected: the IMS object says registered on LTE with VoLTE. icon: the indicator object, NULL for none. */
static void berry(int connected, const char *icon, int want_ret, const char *want_line)
{
    script_object(P_IMS, connected ? HEAD OK_STATUS OK_RAN OK_CFG : HEAD "status::disconnected\n" OK_RAN OK_CFG);
    if (icon)
        script_object(P_ICON, icon);
    cap_begin();
    int rc = daemon_indicator_check();
    const char *out = cap_end();
    CHECK_INT("rc", rc, want_ret);
    CHECK_STR("stdout", out, want_line);
}

static void t_berry_on_on(void) { berry(1, ICON_OBJ("on"), 0, "[BBE] VoLTE_connected=1 berry_state=1\n"); }
static void t_berry_off_off(void) { berry(0, ICON_OBJ("off"), 0, "[BBE] VoLTE_connected=0 berry_state=0\n"); }
static void t_berry_on_off(void) { berry(1, ICON_OBJ("off"), 1, "[BBE] VoLTE_connected=1 berry_state=0\n"); }
static void t_berry_off_on(void) { berry(0, ICON_OBJ("on"), 1, "[BBE] VoLTE_connected=0 berry_state=1\n"); }
/* An indicator state it cannot read, no indicator object, or an empty one: -1, which never matches. */
static void t_berry_unknown_state(void) { berry(1, ICON_OBJ("busy"), 1, "[BBE] VoLTE_connected=1 berry_state=-1\n"); }
static void t_berry_no_icon_off(void) { berry(0, NULL, 1, "[BBE] VoLTE_connected=0 berry_state=-1\n"); }
static void t_berry_no_icon_on(void) { berry(1, NULL, 1, "[BBE] VoLTE_connected=1 berry_state=-1\n"); }
static void t_berry_empty_icon(void) { berry(1, "", 1, "[BBE] VoLTE_connected=1 berry_state=-1\n"); }

/* ====================================================================================== */
/* daemon_indicator_icon_state                                                                              */
/* ====================================================================================== */
#define ICON(state) "@bb_service\ndat:json:{\"bb_service\":{\"state\":\"" state "\"}}\n"

static const struct
{
    const char *name;
    const char *pps;
    int want;
} k_icon[] = {
    {"on", ICON("on"), 1},
    {"off", ICON("off"), 0},
    {"on with delta flag", "[n]dat:json:{\"bb_service\":{\"state\":\"on\"}}\n", 1},
    {"off, as set_icon writes it", "[n]dat:json:{\"bb_service\":{\"state\":\"off\"}}\n", 0},
    {"on, no header", "dat:json:{\"bb_service\":{\"state\":\"on\"}}\n", 1},
    {"on with other keys", "dat:json:{\"x\":1,\"bb_service\":{\"y\":[1],\"state\":\"on\",\"z\":\"q\"}}\n", 1},
    {"on after another attribute", "@bb_service\nother::x\ndat:json:{\"bb_service\":{\"state\":\"on\"}}\n", 1},
    {"upper case", ICON("ON"), -1},
    {"other value", ICON("blink"), -1},
    {"empty value", ICON(""), -1},
    {"state missing", "dat:json:{\"bb_service\":{}}\n", -1},
    {"state is a number", "dat:json:{\"bb_service\":{\"state\":1}}\n", -1},
    {"bb_service missing", "dat:json:{\"other\":{\"state\":\"on\"}}\n", -1},
    {"bb_service is a string", "dat:json:{\"bb_service\":\"on\"}\n", -1},
    {"dat missing", "foo::bar\n", -1},
    {"dat is a string", "dat::on\n", -1},
    {"state on dat itself", "dat:json:{\"state\":\"on\"}\n", -1},
    {"malformed json", "dat:json:{\"bb_service\":{\"state\":\"on\"}\n", -1},
    {"empty buffer", "", -1},
    {"header only", "@bb_service\n", -1},
};

static void t_icon_table(void)
{
    for (size_t i = 0; i < sizeof(k_icon) / sizeof(k_icon[0]); i++)
    {
        char buf[512];
        snprintf(buf, sizeof(buf), "%s", k_icon[i].pps);
        if (daemon_indicator_icon_state(buf) != k_icon[i].want)
        {
            fprintf(stderr, "FAIL icon case \"%s\": expected %d\n", k_icon[i].name, k_icon[i].want);
            _exit(1);
        }
    }
    EXPECT_NO_EVENTS();
}

/* ====================================================================================== */
/* The Wi-Fi calling icon                                                                        */
/* ====================================================================================== */
#define P_WIFI_ICON "/pps/system/navigator/status/wifi_calling"
#define WIFI_ICON(state) "dat:json:{\"wifi_calling\":{\"state\":\"" state "\"}}\n"

static void t_wifi_icon_rule(void)
{
    /* offered, registered, over Wi-Fi -> icon */
    static const struct { int on, reg, over; const char *want; } k[] = {
        {1, 1, 1, "available"},   /* white */
        {1, 1, 0, "unavailable"}, /* grey: registered on LTE */
        {1, 0, 1, "unavailable"}, /* a tunnel with no registration */
        {1, 0, 0, "unavailable"},
        {0, 1, 1, "off"},         /* switched off or not offered by the network */
        {0, 1, 0, "off"},
    };
    for (size_t i = 0; i < sizeof(k) / sizeof(k[0]); i++)
    {
        g_wifi_calling = k[i].on;
        g_ims_on_wifi = k[i].over;
        CHECK_STR("icon", wifi_icon_wanted(k[i].reg), k[i].want);
    }
}

static void t_wifi_icon_written_on_change_only(void)
{
    script_object(P_WIFI_ICON, "@wifi_calling\n" WIFI_ICON("available"));
    set_wifi_icon("available");
    EXPECT_NO_EVENTS();
    set_wifi_icon("unavailable");
    EXPECT_EVENTS("append " P_WIFI_ICON " " WIFI_ICON("unavailable"));
}

static void t_wifi_icon_no_object(void)
{
    set_wifi_icon("off"); /* never created by us */
    EXPECT_NO_EVENTS();
}

/* ====================================================================================== */
/* daemon_indicator_pid                                                                        */
/* ====================================================================================== */
static void t_pid_held(void)
{
    g_lock_type = F_WRLCK;
    g_lock_pid = 4242;
    CHECK_INT("pid", daemon_indicator_pid(), 4242);
    EXPECT_EVENTS("close lock");
}

static void t_pid_read_lock_counts(void)
{
    g_lock_type = F_RDLCK;
    g_lock_pid = 17;
    CHECK_INT("pid", daemon_indicator_pid(), 17);
    EXPECT_EVENTS("close lock");
}

static void t_pid_free(void)
{
    g_lock_type = F_UNLCK;
    g_lock_pid = 4242;
    CHECK_INT("pid", daemon_indicator_pid(), 0);
    EXPECT_EVENTS("close lock");
}

static void t_pid_no_lock_file(void)
{
    g_lock_open_ok = 0;
    CHECK_INT("pid", daemon_indicator_pid(), 0);
    EXPECT_NO_EVENTS();
}

static void t_pid_getlk_fails(void)
{
    g_lock_getlk_rc = -1;
    g_lock_type = F_WRLCK;
    g_lock_pid = 4242;
    CHECK_INT("pid", daemon_indicator_pid(), 0);
    EXPECT_EVENTS("close lock");
}

/* ====================================================================================== */
/* ims_voice_flag_next                                                                    */
/* ====================================================================================== */
#define LTE 0x200000UL
#define VOICE 0x2000000UL

static const struct
{
    unsigned long service;
    int ims_up;
    unsigned long want;
} k_next[] = {
    {0x20040AUL, 1, 0x220040AUL},       /* the self test's cases */
    {0x220040AUL, 1, 0x220040AUL},
    {0x220040AUL, 0, 0x20040AUL},
    {0x2002UL, 1, 0x2002UL},
    {0x2002002UL, 1, 0x2002UL},
    {0, 1, 0},                          /* nothing set */
    {0, 0, 0},
    {LTE, 1, LTE | VOICE},              /* LTE alone */
    {LTE, 0, LTE},
    {LTE | VOICE, 0, LTE},
    {VOICE, 1, 0},                      /* the bit without LTE is cleared even with IMS up */
    {VOICE, 0, 0},
    {0xFFFFFFFFUL, 1, 0xFFFFFFFFUL},    /* every bit */
    {0xFFFFFFFFUL, 0, 0xFDFFFFFFUL},
    {0xFFDFFFFFUL, 1, 0xFDDFFFFFUL},    /* every bit but LTE: voice cleared */
    {LTE, 2, LTE | VOICE},              /* any non-zero ims_up counts */
    {LTE, -1, LTE | VOICE},
    {0x1UL, 0, 0x1UL},                  /* other bits stay */
    {0x1UL | LTE, 1, 0x1UL | LTE | VOICE},
};

static void t_next_table(void)
{
    for (size_t i = 0; i < sizeof(k_next) / sizeof(k_next[0]); i++)
    {
        unsigned long got = ims_voice_flag_next(k_next[i].service, k_next[i].ims_up);
        if (got != k_next[i].want)
        {
            fprintf(stderr, "FAIL ims_voice_flag_next case %zu: 0x%lx,%d -> 0x%lx, expected 0x%lx\n", i,
                    k_next[i].service, k_next[i].ims_up, got, k_next[i].want);
            _exit(1);
        }
    }
}

/* ====================================================================================== */
/* ims_voice_flag_sync                                                                         */
/* ====================================================================================== */
#define RADIO "/pps/services/cellular/radioctrl/status_public"
#define IMS "/pps/services/ims/status_public"
#define RADIO_TEXT(n) "@status_public\nnetwork_technology::lte\nnetwork_service:n:" n "\nother::x\n"
/* LTE = 2097152; LTE|VOICE = 35651584; 0x20040A = 2098186; 0x220040A = 35390474 */
#define SVC_LTE "2097152"
#define SVC_LTE_VOICE "35651584"
#define SVC_GSM "8194"
#define SVC_GSM_VOICE "33562626"
#define APPEND_SET "append " RADIO " [n]network_service:n:" SVC_LTE_VOICE "\n"
#define APPEND_CLEAR "append " RADIO " [n]network_service:n:" SVC_LTE "\n"
#define LOG_ON "log [BBE] IMS_VOICE_FLAG: ON"
#define LOG_OFF "log [BBE] IMS_VOICE_FLAG: OFF"

static void ready(const char *service, int ims_connected, int lte_ok)
{
    static char radio[300];
    snprintf(radio, sizeof(radio), "@status_public\nnetwork_technology::lte\nnetwork_service:n:%s\nother::x\n", service);
    script_object(RADIO, radio);
    script_object(IMS, ims_connected ? HEAD OK_STATUS OK_RAN OK_CFG : HEAD "status::disconnected\n" OK_RAN OK_CFG);
    g_radio_state.lte_ok = lte_ok;
    g_force_ims_voice = 1;
}

static void t_sync_forced_off(void)
{
    ready(SVC_LTE, 1, 1);
    g_force_ims_voice = 0;
    ims_voice_flag_sync(1);
    EXPECT_NO_EVENTS();
}

static void t_sync_radio_unreadable(void)
{
    g_force_ims_voice = 1;
    ims_voice_flag_sync(1);
    EXPECT_NO_EVENTS();
}

static void t_sync_no_key(void)
{
    script_object(RADIO, "@status_public\nnetwork_technology::lte\n");
    g_force_ims_voice = 1;
    ims_voice_flag_sync(1);
    EXPECT_NO_EVENTS();
}

static void t_sync_sets(void)
{
    ready(SVC_LTE, 1, 1);
    ims_voice_flag_sync(1);
    EXPECT_EVENTS(APPEND_SET, LOG_ON);
}

static void t_sync_already_set(void)
{
    ready(SVC_LTE_VOICE, 1, 1);
    ims_voice_flag_sync(1);
    EXPECT_EVENTS(LOG_ON);
}

static void t_sync_ims_down_clears(void)
{
    ready(SVC_LTE_VOICE, 0, 1);
    ims_voice_flag_sync(1);
    EXPECT_EVENTS(APPEND_CLEAR, LOG_OFF);
}

static void t_sync_ims_down_nothing_to_clear(void)
{
    ready(SVC_LTE, 0, 1);
    ims_voice_flag_sync(1);
    EXPECT_EVENTS(LOG_OFF);
}

static void t_sync_not_allowed_clears(void)
{
    ready(SVC_LTE_VOICE, 1, 1);
    ims_voice_flag_sync(0);
    EXPECT_EVENTS(APPEND_CLEAR, LOG_OFF);
}

static void t_sync_not_allowed_no_set(void)
{
    ready(SVC_LTE, 1, 1);
    ims_voice_flag_sync(0);
    EXPECT_EVENTS(LOG_OFF);
}

static void t_sync_lte_not_ok_clears(void)
{
    ready(SVC_LTE_VOICE, 1, 0);
    ims_voice_flag_sync(1);
    EXPECT_EVENTS(APPEND_CLEAR, LOG_OFF);
}

static void t_sync_lte_not_ok_no_set(void)
{
    ready(SVC_LTE, 1, 0);
    ims_voice_flag_sync(1);
    EXPECT_EVENTS(LOG_OFF);
}

static void t_sync_no_lte_bit_never_sets(void)
{
    ready(SVC_GSM, 1, 1);
    ims_voice_flag_sync(1);
    EXPECT_EVENTS(LOG_OFF);
}

static void t_sync_no_lte_bit_clears(void)
{
    ready(SVC_GSM_VOICE, 1, 1);
    ims_voice_flag_sync(1);
    EXPECT_EVENTS("append " RADIO " [n]network_service:n:" SVC_GSM "\n", LOG_OFF);
}

static void t_sync_allowed_any_nonzero(void)
{
    ready(SVC_LTE, 1, 5);
    ims_voice_flag_sync(7);
    EXPECT_EVENTS(APPEND_SET, LOG_ON);
}

static void t_sync_not_a_number(void)
{
    script_object(RADIO, "network_service:n:abc\n");
    script_object(IMS, HEAD OK_STATUS OK_RAN OK_CFG);
    g_radio_state.lte_ok = 1;
    g_force_ims_voice = 1;
    ims_voice_flag_sync(1);
    EXPECT_EVENTS(LOG_OFF);
}

static void t_sync_logs_on_change_only(void)
{
    ready(SVC_LTE, 1, 1);
    ims_voice_flag_sync(1);
    EXPECT_EVENTS(APPEND_SET, LOG_ON);
    ready(SVC_LTE_VOICE, 1, 1);
    ims_voice_flag_sync(1); /* still on: no log */
    ims_voice_flag_sync(1);
    EXPECT_NO_EVENTS();
    ready(SVC_LTE_VOICE, 0, 1);
    ims_voice_flag_sync(1);
    EXPECT_EVENTS(APPEND_CLEAR, LOG_OFF);
    ready(SVC_LTE, 0, 1);
    ims_voice_flag_sync(1); /* still off: no log */
    EXPECT_NO_EVENTS();
    ready(SVC_LTE, 1, 1);
    ims_voice_flag_sync(1);
    EXPECT_EVENTS(APPEND_SET, LOG_ON);
}

static void t_sync_forced_off_keeps_logged_state(void)
{
    ready(SVC_LTE_VOICE, 1, 1);
    ims_voice_flag_sync(1);
    EXPECT_EVENTS(LOG_ON);
    g_force_ims_voice = 0;
    ims_voice_flag_sync(1);
    EXPECT_NO_EVENTS();
    g_force_ims_voice = 1;
    ims_voice_flag_sync(1); /* the state did not change meanwhile: no second log */
    EXPECT_NO_EVENTS();
}

static void t_sync_first_call_logs_off(void)
{
    ready(SVC_LTE, 0, 0);
    ims_voice_flag_sync(0);
    EXPECT_EVENTS(LOG_OFF);
}

static void t_sync_default_is_off(void)
{
    CHECK_INT("g_force_ims_voice", g_force_ims_voice, 0);
}

int main(void)
{
    RUN(t_self_test);
    RUN(t_voice_flag_self_test);
    RUN(t_parse_table);
    RUN(t_connected_unreadable);
    RUN(t_connected_yes);
    RUN(t_connected_no);
    RUN(t_connected_other_object_ignored);
    RUN(t_icon_table);
    RUN(t_berry_on_on);
    RUN(t_berry_off_off);
    RUN(t_berry_on_off);
    RUN(t_berry_off_on);
    RUN(t_berry_unknown_state);
    RUN(t_berry_no_icon_off);
    RUN(t_berry_no_icon_on);
    RUN(t_berry_empty_icon);
    RUN(t_wifi_icon_rule);
    RUN(t_wifi_icon_written_on_change_only);
    RUN(t_wifi_icon_no_object);
    RUN(t_pid_held);
    RUN(t_pid_read_lock_counts);
    RUN(t_pid_free);
    RUN(t_pid_no_lock_file);
    RUN(t_pid_getlk_fails);
    RUN(t_next_table);
    RUN(t_sync_forced_off);
    RUN(t_sync_radio_unreadable);
    RUN(t_sync_no_key);
    RUN(t_sync_sets);
    RUN(t_sync_already_set);
    RUN(t_sync_ims_down_clears);
    RUN(t_sync_ims_down_nothing_to_clear);
    RUN(t_sync_not_allowed_clears);
    RUN(t_sync_not_allowed_no_set);
    RUN(t_sync_lte_not_ok_clears);
    RUN(t_sync_lte_not_ok_no_set);
    RUN(t_sync_no_lte_bit_never_sets);
    RUN(t_sync_no_lte_bit_clears);
    RUN(t_sync_allowed_any_nonzero);
    RUN(t_sync_not_a_number);
    RUN(t_sync_logs_on_change_only);
    RUN(t_sync_forced_off_keeps_logged_state);
    RUN(t_sync_first_call_logs_off);
    RUN(t_sync_default_is_off);
    printf("%d of %d scenarios failed\n", g_failed, g_run);
    if (!g_failed)
        printf("ims_status: all ok\n");
    return g_failed ? 1 : 0;
}
