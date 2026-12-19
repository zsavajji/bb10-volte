/* Shared harness for the characterization tests of src/app_requests.c:
   tests/test_app_requests.c and tests/test_dial_selection.c.

   app_requests.c is #included into the test, so every libc call it makes that touches the
   outside world is redefined to a fake first, and every neighbour module it calls is replaced
   by a stub that writes into one trace. A test then compares the trace (calls, log lines, data
   files written, every status file write) and the in-memory file system with string literals.

   One scenario per fork()ed child: app_requests.c keeps its state in statics, and a fresh
   copy of the process is the only way to start from zero without naming them.

   Single translation unit: include once, after the standard headers, in a test's .c file. */
#ifndef VOLTE_SETTINGS_FAKE_H
#define VOLTE_SETTINGS_FAKE_H

#include <fnmatch.h>
#include <glob.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* The real header needs QNX's slog2. */
#define PLATFORM_LOG_H
#define LOG_VERBOSE(...) ((void)0)
void log_msg(const char *fmt, ...);

static int fake_glob(const char *pattern, int flags, void *errfunc, glob_t *g);
static void fake_globfree(glob_t *g);
static int fake_lstat(const char *path, struct stat *st);
static int fake_access(const char *path, int mode);
static int fake_unlink(const char *path);
static unsigned int fake_sleep(unsigned int seconds);
static time_t fake_time(time_t *t);
static FILE *fake_fopen(const char *path, const char *mode);
#define glob(p, f, e, g) fake_glob(p, f, e, g)
#define globfree(g) fake_globfree(g)
#define lstat(p, st) fake_lstat(p, st)
#define access(p, m) fake_access(p, m)
#define unlink(p) fake_unlink(p)
#define sleep(s) fake_sleep(s)
#define time(t) fake_time(t)
#define fopen(p, m) fake_fopen(p, m) /* read only; (fopen)(...) still opens a real file */

#include "../src/dial_state.c"
#include "../src/app_status.c"
#include "../src/app_dial.c"
#include "../src/app_debug_report.c"
#include "../src/app_requests.c"
#include "../src/wifi_calling.c"
#include "../src/switches.c"
/* The real list_file_find(), reading through fake_fopen(): platform_file.c with the functions faked below renamed away. */
#define read_file real_read_file
#define write_file real_write_file
#define write_file_replace real_write_file_replace
#define mkdir_p real_mkdir_p
#include "../src/platform_file.c"
#undef read_file
#undef write_file
#undef write_file_replace
#undef mkdir_p

/* The ePDG gateway module resolves DNS: replaced by a count the scenario sets. */
int g_fake_epdg_gw;

int wifi_epdg_gateway_load(const char *mcc, const char *mnc, epdg_ip_t ips[EPDG_GW_MAX])
{
    (void)mcc;
    (void)mnc;
    for (int i = 0; i < g_fake_epdg_gw && i < EPDG_GW_MAX; i++)
        snprintf(ips[i], sizeof(epdg_ip_t), "192.0.2.%d", i + 1);
    return g_fake_epdg_gw;
}

int wifi_epdg_gateway_refresh(const char *mcc, const char *mnc)
{
    (void)mcc;
    (void)mnc;
    return g_fake_epdg_gw;
}

#undef glob
#undef globfree
#undef lstat
#undef access
#undef unlink
#undef sleep
#undef time

/* ---- paths, written out here on purpose: a move of the constants must not move the test ---- */

#define T_DOCS "/accounts/1000/shared/documents"
#define T_STATUS T_DOCS "/volte-domain.status"
#define T_OLD_REQUEST T_DOCS "/volte-domain.request"
#define T_REQUEST "/accounts/1000/appdata/com.zsavajji.voltedomain.gen1/data/volte-domain.request"
#define T_PHONE "/pps/services/phone/public/status"
#define T_DATA "/data"
#define T_XML "/base/etc/carrier/config/42.xml"
#define T_BUNDLE "/var/tmp/volte-debug-bundle"

/* ---- globals the daemon defines elsewhere ---- */

sim_identity_t g_sim;
char g_data_path[512];
volatile int g_lte_monitor_running;
int g_force_ims_voice;
int g_ims_patch_home_domain;
int g_ims_patch_rtcp_bw;
int g_ims_patch_pani;
char g_ims_ua[IMS_UA_MAX + 1];

/* ---- the trace ---- */

static char g_trace[32768];
static size_t g_trace_len;

static void tr(const char *fmt, ...)
{
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(g_trace + g_trace_len, sizeof(g_trace) - g_trace_len, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= sizeof(g_trace) - g_trace_len - 2)
    {
        fprintf(stderr, "trace overflow\n");
        exit(2);
    }
    g_trace_len += (size_t)n;
    g_trace[g_trace_len++] = '\n';
    g_trace[g_trace_len] = '\0';
}

static void trace_clear(void)
{
    g_trace_len = 0;
    g_trace[0] = '\0';
}

/* A file's text on one trace line, newlines written as \n. */
static void tr_file(const char *op, const char *path, const char *content)
{
    char esc[2048];
    size_t i, o = 0;

    for (i = 0; content[i] && o < sizeof(esc) - 3; i++)
    {
        if (content[i] == '\n')
        {
            esc[o++] = '\\';
            esc[o++] = 'n';
        }
        else
            esc[o++] = content[i];
    }
    esc[o] = '\0';
    tr("%s(%s,%s)", op, path, esc);
}

/* ---- checks ---- */

#define CHECK(c)                                                                         \
    do                                                                                   \
    {                                                                                    \
        if (!(c))                                                                        \
        {                                                                                \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c);        \
            exit(1);                                                                     \
        }                                                                                \
    } while (0)

static void check_str(const char *file, int line, const char *what, const char *actual,
                      const char *expected)
{
    if (!actual)
        actual = "(null)";
    if (!expected)
        expected = "(null)";
    if (strcmp(actual, expected) != 0)
    {
        fprintf(stderr, "%s:%d: %s differs\n--- expected\n%s\n--- actual\n%s\n--- end\n", file, line,
                what, expected, actual);
        exit(1);
    }
}

#define CHECK_STR(actual, expected) check_str(__FILE__, __LINE__, #actual, (actual), (expected))
#define CHECK_TRACE(expected) check_str(__FILE__, __LINE__, "trace", g_trace, (expected))

/* ---- in-memory file system ---- */

#define FS_MAX 64
typedef struct
{
    char path[320];
    char *data;
    time_t mtime;
    int link;
} fs_ent_t;

static fs_ent_t g_fs[FS_MAX];
static int g_fs_n;
static time_t g_mtime_counter = 1000;

static fs_ent_t *fs_find(const char *path)
{
    int i;

    for (i = 0; i < g_fs_n; i++)
    {
        if (strcmp(g_fs[i].path, path) == 0)
            return &g_fs[i];
    }
    return NULL;
}

static void fs_put_ex(const char *path, const char *content, time_t mtime, int link)
{
    fs_ent_t *e = fs_find(path);

    if (!e)
    {
        if (g_fs_n >= FS_MAX)
        {
            fprintf(stderr, "fake fs full\n");
            exit(2);
        }
        e = &g_fs[g_fs_n++];
        snprintf(e->path, sizeof(e->path), "%s", path);
        e->data = NULL;
    }
    free(e->data);
    e->data = strdup(content);
    e->mtime = mtime;
    e->link = link;
}

static void fs_put(const char *path, const char *content)
{
    fs_put_ex(path, content, ++g_mtime_counter, 0);
}

static const char *fs_get(const char *path)
{
    fs_ent_t *e = fs_find(path);
    return e ? e->data : NULL;
}

static int fs_del(const char *path)
{
    fs_ent_t *e = fs_find(path);

    if (!e)
        return -1;
    free(e->data);
    *e = g_fs[--g_fs_n];
    return 0;
}

#define CHECK_FILE(path, expected) check_str(__FILE__, __LINE__, path, fs_get(path), (expected))

/* ---- libc fakes ---- */

static time_t g_now;
static int g_capture_n;
static char g_capture_cmd[128];

static int fake_glob(const char *pattern, int flags, void *errfunc, glob_t *g)
{
    int i, n = 0;

    (void)flags;
    (void)errfunc;
    /* The request file's place is part of the contract with the app. */
    if (strcmp(pattern, "/accounts/1000/appdata/com.zsavajji.voltedomain.*/data/volte-domain.request") !=
        0)
    {
        fprintf(stderr, "unexpected glob pattern %s\n", pattern);
        exit(2);
    }
    memset(g, 0, sizeof(*g));
    g->gl_pathv = calloc((size_t)g_fs_n + 1, sizeof(char *));
    for (i = 0; i < g_fs_n; i++)
    {
        if (fnmatch(pattern, g_fs[i].path, FNM_PATHNAME) == 0)
            g->gl_pathv[n++] = strdup(g_fs[i].path);
    }
    g->gl_pathc = (size_t)n;
    if (n == 0)
    {
        free(g->gl_pathv);
        g->gl_pathv = NULL;
        return 1;
    }
    return 0;
}

static void fake_globfree(glob_t *g)
{
    size_t i;

    for (i = 0; i < g->gl_pathc; i++)
        free(g->gl_pathv[i]);
    free(g->gl_pathv);
    g->gl_pathv = NULL;
    g->gl_pathc = 0;
}

static int fake_lstat(const char *path, struct stat *st)
{
    fs_ent_t *e = fs_find(path);

    if (!e)
        return -1;
    memset(st, 0, sizeof(*st));
    st->st_mode = (mode_t)((e->link ? S_IFLNK : S_IFREG) | 0644);
    st->st_mtime = e->mtime;
    return 0;
}

static int fake_access(const char *path, int mode)
{
    (void)mode;
    return fs_find(path) ? 0 : -1;
}

/* A file of the in-memory file system as a real stream, for reading. */
static FILE *fake_fopen(const char *path, const char *mode)
{
    const char *d = fs_get(path);
    FILE *f;

    (void)mode;
    if (!d || !(f = tmpfile()))
        return NULL;
    fputs(d, f);
    rewind(f);
    return f;
}

static int g_unlink_fail;

static int fake_unlink(const char *path)
{
    tr("unlink(%s)", path);
    if (g_unlink_fail)
        return -1;
    return fs_del(path);
}

static unsigned int fake_sleep(unsigned int seconds)
{
    tr("sleep(%u)", seconds);
    return 0;
}

static time_t fake_time(time_t *t)
{
    if (t)
        *t = g_now;
    return g_now;
}

/* ---- scripted neighbours ---- */

static const char *g_write_fail; /* a write_file to a path containing this fails */
static const char *g_slog;       /* what `slog2info -b ims_rrm` prints */
static int g_db_present, g_data_on, g_ims_conn, g_rrm_pid;
static int g_fake_carrier;
static int g_push_rc, g_reconnect_ok, g_refresh_rc, g_dns_set_rc, g_zip_rc;
static int g_spawn_rc[8]; /* result of the nth run_cmd_spawn, default 0 */
static int g_spawn_n;
static void (*g_reconnect_hook)(void); /* runs inside ims_registration_reconnect(), like a poll_busy() */
static void (*g_spawn_hook)(int n);     /* runs inside run_cmd_spawn() with the call's index */
static const char *g_dns_mode, *g_dns_servers, *g_dns_active;

void log_msg(const char *fmt, ...)
{
    char line[512];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    tr("log %s", line);
}

int read_file(const char *path, char *buf, size_t max_len)
{
    const char *d = fs_get(path);
    size_t n;

    if (!path || !buf || max_len == 0 || !d || !*d)
        return -1;
    n = strlen(d);
    if (n > max_len - 1)
        n = max_len - 1;
    memcpy(buf, d, n);
    buf[n] = '\0';
    return (int)n;
}

int write_file(const char *path, const char *content, mode_t mode)
{
    (void)mode;
    if (g_write_fail && strstr(path, g_write_fail))
    {
        tr_file("write_file FAILED", path, content);
        return -1;
    }
    fs_put(path, content);
    tr_file("write_file", path, content);
    return 0;
}

/* The value of key= in a status or request text. */
static const char *kv(const char *text, const char *key)
{
    static char out[4][512];
    static int slot;
    char pat[64];
    const char *p;
    size_t n;

    slot = (slot + 1) % 4;
    out[slot][0] = '\0';
    if (!text)
        return out[slot];
    snprintf(pat, sizeof(pat), "%s=", key);
    for (p = text; p && *p;)
    {
        if (strncmp(p, pat, strlen(pat)) == 0)
        {
            p += strlen(pat);
            n = strcspn(p, "\n");
            if (n >= sizeof(out[slot]))
                n = sizeof(out[slot]) - 1;
            memcpy(out[slot], p, n);
            out[slot][n] = '\0';
            return out[slot];
        }
        p = strchr(p, '\n');
        if (p)
            p++;
    }
    return out[slot];
}

static int g_status_writes;

int write_file_replace(const char *path, const char *content, mode_t mode)
{
    (void)mode;
    if (g_write_fail && strstr(path, g_write_fail))
    {
        tr_file("write_file_replace FAILED", path, content);
        return -1;
    }
    fs_put(path, content);
    if (strcmp(path, T_STATUS) == 0)
    {
        char state[64], message[256];

        g_status_writes++;
        snprintf(state, sizeof(state), "%s", kv(content, "state"));
        snprintf(message, sizeof(message), "%s", kv(content, "message"));
        tr("status[%s] <%s>", state, message);
    }
    else
        tr_file("write_file_replace", path, content);
    return 0;
}

int mkdir_p(const char *path, mode_t mode)
{
    tr("mkdir_p(%s,%o)", path, (unsigned)mode);
    return 0;
}

int run_cmd_spawn(char *const argv[], const char *log_path)
{
    char line[1024];
    size_t used = 0;
    int i, rc;

    (void)log_path;
    for (i = 0; argv[i]; i++)
        used += (size_t)snprintf(line + used, sizeof(line) - used, "%s%s", i ? " " : "", argv[i]);
    tr("run_cmd_spawn(%s)", line);
    rc = g_spawn_n < 8 ? g_spawn_rc[g_spawn_n] : 0;
    if (g_spawn_hook)
        g_spawn_hook(g_spawn_n);
    g_spawn_n++;
    return rc;
}

int run_cmd_capture(const char *cmd, char *out, size_t max_len)
{
    size_t n;

    g_capture_n++;
    snprintf(g_capture_cmd, sizeof(g_capture_cmd), "%s", cmd);
    if (!g_slog || !*g_slog)
        return 0;
    n = strlen(g_slog);
    if (n > max_len - 1)
        n = max_len - 1;
    memcpy(out, g_slog, n);
    out[n] = '\0';
    return (int)n;
}

int find_pid_by_name(const char *name, int strict)
{
    (void)name;
    (void)strict;
    return g_rrm_pid;
}

int zip_directory(const char *dir, const char *zip_path)
{
    tr("zip_directory(%s,%s)", dir, zip_path);
    return g_zip_rc;
}

int ims_status_registered(void) { return g_ims_conn; }

int pps_attr_contains(const char *pps_path, const char *attr_name, const char *expected_val)
{
    /* The only caller here asks whether mobile data is ON. */
    if (strcmp(pps_path, "/pps/services/cds/cnice/status_persistent") != 0 ||
        strcmp(attr_name, "data_service_mode") != 0 || strcmp(expected_val, "ON") != 0)
    {
        fprintf(stderr, "unexpected pps query %s %s %s\n", pps_path, attr_name, expected_val);
        exit(2);
    }
    return g_data_on;
}

int carrier_publish_list_present(void) { return g_db_present; }

int carrier_publish_refresh_list(int force)
{
    tr("carrier_publish_refresh_list(%d)", force);
    return g_refresh_rc;
}

int carrier_lookup_id(const char *mcc, const char *mnc, const char *gid1)
{
    (void)mcc;
    (void)mnc;
    (void)gid1;
    return g_fake_carrier;
}

/* The real one reads <dir>/home-domains: "<carrier id> <domain>" lines. */
int carrier_home_domain(const char *data_dir, int carrier_id, char *out, size_t max_len)
{
    char path[512], text[1024], *line, *save = NULL;

    snprintf(path, sizeof(path), "%s/home-domains", data_dir);
    if (read_file(path, text, sizeof(text)) < 0)
        return -1;
    for (line = strtok_r(text, "\n", &save); line; line = strtok_r(NULL, "\n", &save))
    {
        char dom[128];
        int id;

        if (sscanf(line, "%d %127s", &id, dom) == 2 && id == carrier_id && strlen(dom) < max_len)
        {
            snprintf(out, max_len, "%s", dom);
            return 0;
        }
    }
    return -1;
}

void ims_dca_write(void)
{
    tr("ims_dca_write(mode=%s,domain=%s)", dial_format_name(dial_state_format()),
       dial_state_home_domain());
}

int ims_dca_push(void)
{
    tr("ims_dca_push");
    return g_push_rc;
}

void ims_service_stop(void) { tr("ims_service_stop"); }

static int g_tunnel_up;
int ims_routes_tunnel_up(void) { return g_tunnel_up; }

void ims_registration_reset_radio_budget(void) { tr("ims_registration_reset_radio_budget"); }

int ims_registration_reconnect(void)
{
    tr("ims_registration_reconnect");
    if (g_reconnect_hook)
        g_reconnect_hook();
    return g_reconnect_ok;
}

void lifecycle_request_restart(void) { tr("lifecycle_request_restart"); }

void data_dns_status(char *mode, size_t mode_n, char *servers, size_t servers_n, char *active,
                       size_t active_n)
{
    snprintf(mode, mode_n, "%s", g_dns_mode);
    snprintf(servers, servers_n, "%s", g_dns_servers);
    snprintf(active, active_n, "%s", g_dns_active);
}

int data_dns_set(const char *spec)
{
    tr("data_dns_set(%s)", spec);
    return g_dns_set_rc;
}

/* ---- scenario setup ---- */

/* Carrier 42 on 262/01 with everything healthy, nothing stored, no request, no call. */
static void env_default(void)
{
    snprintf(g_sim.mcc, sizeof(g_sim.mcc), "262");
    snprintf(g_sim.mnc, sizeof(g_sim.mnc), "01");
    g_sim.gid1[0] = '\0';
    snprintf(g_data_path, sizeof(g_data_path), T_DATA);
    g_sim.id = 0;
    g_fake_carrier = 42;
    g_db_present = 1;
    g_data_on = 1;
    g_ims_conn = 1;
    g_rrm_pid = 123;
    g_push_rc = 0;
    g_reconnect_ok = 1;
    g_tunnel_up = 0;
    g_refresh_rc = 0;
    g_dns_set_rc = 0;
    g_zip_rc = 0;
    g_lte_monitor_running = 1;
    g_dns_mode = "custom";
    g_dns_servers = "1.1.1.1,9.9.9.9";
    g_dns_active = "100.64.0.1";
    g_slog = "";
    g_now = 1700000000; /* 2023-11-14 22:13:20 UTC */
    setenv("TZ", "UTC", 1);
    tzset();
    fs_put(T_XML,
           "<CarrierConfiguration>\n"
           "<ServiceConfiguration><Name>internet</Name><RadioAccessTechnology><APN>web.example</APN>"
           "</RadioAccessTechnology></ServiceConfiguration>\n"
           "<ServiceConfiguration><Name>ims</Name><RadioAccessTechnology><APN>ims.example</APN>"
           "</RadioAccessTechnology></ServiceConfiguration>\n"
           "</CarrierConfiguration>\n");
}

/* init as the daemon does it, then forget what init did. */
static void boot(void)
{
    app_requests_init();
    trace_clear();
}

/* ---- requests and phone state ---- */

static int g_req_n = 100;

/* A request as the app writes it: a fresh id plus the given lines. */
static void put_request(const char *body)
{
    char text[512];

    snprintf(text, sizeof(text), "request=%d\n%s", ++g_req_n, body);
    fs_put(T_REQUEST, text);
}

static void do_request(const char *body)
{
    put_request(body);
    app_requests_poll();
}

static void do_busy(const char *body)
{
    put_request(body);
    app_requests_poll_busy();
}

static void set_call(int active)
{
    fs_put(T_PHONE, active ? "state::Active\nphone_active:b:true\n" : "phone_active:b:false\n");
}

static const char *status_text(void)
{
    return fs_get(T_STATUS);
}

static const char *st(const char *key)
{
    return kv(status_text(), key);
}

#define CHECK_ST(key, expected) check_str(__FILE__, __LINE__, "status " key, st(key), (expected))

/* ims_rrm's log of one outgoing call, in the lines dial_sip_log.c reads. kind: 't' tel,
   'i' IMSI domain, 'l' the operator's domain. outcome: 0 still ringing, 1 answered, else the SIP
   code it ended with. n makes the call (its hash) unique. */
static void slog_call(char *out, size_t size, char kind, int n, int outcome)
{
    char ruri[160], tail[512];

    if (kind == 't')
        snprintf(ruri, sizeof(ruri), "tel:+4910000%04d", n);
    else if (kind == 'i')
        snprintf(ruri, sizeof(ruri), "sip:+4910000%04d@ims.mnc001.mcc262.3gppnetwork.org", n);
    else
        snprintf(ruri, sizeof(ruri), "sip:+4910000%04d@ims.telekom.de;user=phone", n);

    if (outcome == 0)
        tail[0] = '\0';
    else if (outcome == 1)
        snprintf(tail, sizeof(tail),
                 "onDialogStateChange() 0 => 0\n"
                 "onDialogStateChange() 0 => 2\n"
                 "onDialogStateChange() 2 => 4\n"
                 "onDialogEnded(): call-id x, reason 3, code 16\n");
    else if (outcome == 503)
        snprintf(tail, sizeof(tail),
                 "Reason: SIP;cause=503;text=\"Service Unavailable (1:223)\"\n"
                 "onDialogStateChange() 0 => 4\n"
                 "onDialogEnded(): call-id x, reason 5, code 503\n");
    else
        snprintf(tail, sizeof(tail),
                 "onDialogStateChange() 0 => 4\n"
                 "onDialogEnded(): call-id x, reason 5, code %d\n", outcome);
    snprintf(out, size, "10:00:%02d createOutDialog(): R-URI: %s\n%s", n % 60, ruri, tail);
}

/* ---- scenario runner ---- */

static int g_scenarios, g_failures;

static void run_scenario(const char *name, void (*fn)(void))
{
    pid_t pid;
    int status = 0;

    g_scenarios++;
    fflush(stdout);
    fflush(stderr);
    pid = fork();
    if (pid == 0)
    {
        fn();
        _exit(0);
    }
    if (pid < 0 || waitpid(pid, &status, 0) < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0)
    {
        printf("FAIL %s\n", name);
        g_failures++;
    }
}

/* The same scenario for each row of a table: the row is in g_row. */
static int g_row;

static void run_rows(const char *name, void (*fn)(void), int rows)
{
    char label[96];
    int i;

    for (i = 0; i < rows; i++)
    {
        g_row = i;
        snprintf(label, sizeof(label), "%s[%d]", name, i);
        run_scenario(label, fn);
    }
}

#define RUN(fn) run_scenario(#fn, fn)
#define RUN_ROWS(fn, rows) run_rows(#fn, fn, rows)

static int finish(const char *name)
{
    if (g_failures)
    {
        printf("%s: %d of %d scenarios FAILED\n", name, g_failures, g_scenarios);
        return 1;
    }
    printf("%s: OK (%d scenarios)\n", name, g_scenarios);
    return 0;
}

#endif /* VOLTE_SETTINGS_FAKE_H */
