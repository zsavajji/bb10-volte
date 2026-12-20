/* Fakes shared by the tests of the IMS start and DCA code: an in-memory file system, the libc
   calls and the neighbour modules. Every effect is recorded as one event line. */
#ifndef IMS_CONTROL_FAKE_H
#define IMS_CONTROL_FAKE_H

#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <signal.h>
#include <spawn.h>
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
void log_msg(const char *fmt, ...);
void bbe_exit_fail(const char *err_msg, int code);
static void ev_verbose(const char *fmt, ...);
#define LOG_VERBOSE(...) ev_verbose(__VA_ARGS__)

#include "../src/platform_file.h"

/* ---- Event log: every effect on the outside world, in order ---- */
#define MAX_EV 700
static char g_ev[MAX_EV][512];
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
    char text[400];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    ev("verbose %s", text);
}

static void dump_events(const char *title, const char *const *list, int n)
{
    fprintf(stderr, "  %s:\n", title);
    for (int i = 0; i < n; i++)
        fprintf(stderr, "    %2d: [%s]\n", i, list[i]);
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
        return;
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

static void check_str_at(const char *file, int line, const char *what, const char *got, const char *want)
{
    if (got == want || (got && want && strcmp(got, want) == 0))
        return;
    fprintf(stderr, "FAIL %s:%d: %s\n  expected: [%s]\n  got:      [%s]\n", file, line, what,
            want ? want : "(absent)", got ? got : "(absent)");
    _exit(1);
}
#define CHECK_STR(what, got, want) check_str_at(__FILE__, __LINE__, what, got, want)

static void check_int_at(const char *file, int line, const char *what, long got, long want)
{
    if (got == want)
        return;
    fprintf(stderr, "FAIL %s:%d: %s: expected %ld, got %ld\n", file, line, what, want, got);
    _exit(1);
}
#define CHECK_INT(what, got, want) check_int_at(__FILE__, __LINE__, what, (long)(got), (long)(want))

/* ---- Fake file system: path -> bytes and mtime ---- */
typedef struct
{
    char *path;
    char *data;
    size_t len;
    time_t mtime;
} fsent;
static fsent g_fs[64];
static int g_nfs;

static fsent *fs_find(const char *path)
{
    for (int i = 0; i < g_nfs; i++)
        if (g_fs[i].path && strcmp(g_fs[i].path, path) == 0)
            return &g_fs[i];
    return NULL;
}

static fsent *fs_slot(const char *path)
{
    fsent *e = fs_find(path);
    if (e)
        return e;
    for (int i = 0; i < g_nfs; i++)
        if (!g_fs[i].path)
        {
            e = &g_fs[i];
            break;
        }
    if (!e)
        e = &g_fs[g_nfs++];
    e->path = strdup(path);
    e->data = strdup("");
    e->len = 0;
    e->mtime = 1000000;
    return e;
}

static void fs_set_bytes(fsent *e, const char *data, size_t len)
{
    free(e->data);
    e->data = malloc(len + 1);
    memcpy(e->data, data, len);
    e->data[len] = '\0';
    e->len = len;
}

static void fs_put_mt(const char *path, const char *content, time_t mtime)
{
    fsent *e = fs_slot(path);
    fs_set_bytes(e, content, strlen(content));
    e->mtime = mtime;
}
static void fs_put(const char *path, const char *content) { fs_put_mt(path, content, 100); }

static void fs_remove(const char *path)
{
    fsent *e = fs_find(path);
    if (e)
    {
        free(e->path);
        free(e->data);
        e->path = NULL;
        e->data = NULL;
    }
}

/* NULL when the file does not exist. */
static const char *fs_get(const char *path)
{
    fsent *e = fs_find(path);
    return e ? e->data : NULL;
}

/* ---- platform_file.h as the daemon sees it: in memory, every effect recorded ---- */
int read_file(const char *path, char *buf, size_t max_len)
{
    fsent *e = fs_find(path);
    if (!e || max_len == 0)
        return -1;
    size_t n = e->len < max_len - 1 ? e->len : max_len - 1;
    if (n == 0) /* like the real one: an empty file reads as a failure */
        return -1;
    memcpy(buf, e->data, n);
    buf[n] = '\0';
    return (int)n;
}

int write_file(const char *path, const char *content, mode_t mode)
{
    ev("write %s %04o", path, (unsigned)mode);
    fs_set_bytes(fs_slot(path), content, strlen(content));
    return 0;
}

static int g_replace_fail; /* write_file_replace() fails, the file is left as it was */
int write_file_replace(const char *path, const char *content, mode_t mode)
{
    ev("replace %s %04o", path, (unsigned)mode);
    if (g_replace_fail)
        return -1;
    fs_set_bytes(fs_slot(path), content, strlen(content));
    return 0;
}

int append_file(const char *path, const char *content)
{
    ev("append %s %s", path, content);
    fsent *e = fs_slot(path);
    size_t add = strlen(content);
    char *all = malloc(e->len + add + 1);
    memcpy(all, e->data, e->len);
    memcpy(all + e->len, content, add + 1);
    fs_set_bytes(e, all, e->len + add);
    free(all);
    return 0;
}

int mkdir_p(const char *path, mode_t mode)
{
    ev("mkdir %s %04o", path, (unsigned)mode);
    return 0;
}

/* The real drop_lines_with(): platform_file.c with its file-touching functions renamed away. */
#define read_file real_read_file
#define write_file real_write_file
#define write_file_replace real_write_file_replace
#define append_file real_append_file
#define mkdir_p real_mkdir_p
#include "../src/platform_file.c"
#undef read_file
#undef write_file
#undef write_file_replace
#undef append_file
#undef mkdir_p

/* ims_service_start() clears the P-CSCF routes first; ims_routes.c has its own test. */
void ims_routes_clear(void) { ev("ims_routes_clear"); }
void ims_snapshot_before_stop(void) {}
/* ... and the stale IPsec SAs; ims_ipsec.c has its own test. */
int ims_ipsec_clear(void)
{
    ev("ims_ipsec_clear");
    return 0;
}

/* ---- The libc calls ims_service.c makes ---- */
static jmp_buf g_exit_jmp;
static int g_status_gone_after = -1; /* usleep calls until /pps/services/vpn/status vanishes */
static const char *g_open_fail; /* path whose open() fails */
static int g_write_fail; /* write() fails */
static int g_wait_exits; /* 0: waitpid says "still running"; 1: the child has exited with g_wait_status */
static int g_wait_status;
static int g_spawn_n;
static int g_spawn_err[16]; /* error per spawn, by order, 1-based */
static const char *g_spawn_out[16]; /* what the spawned program printed, by order */
static char g_fd1_path[256];

static const char *flagnames(int f)
{
    static char b[64];
    b[0] = '\0';
    switch (f & O_ACCMODE)
    {
    case O_RDONLY: strcat(b, "rdonly"); break;
    case O_WRONLY: strcat(b, "wronly"); break;
    default: strcat(b, "rdwr"); break;
    }
    if (f & O_CREAT)
        strcat(b, "|creat");
    if (f & O_APPEND)
        strcat(b, "|append");
    if (f & O_TRUNC)
        strcat(b, "|trunc");
    if (f & O_CLOEXEC)
        strcat(b, "|cloexec");
    return b;
}

static int fake_access(const char *path, int mode)
{
    (void)mode;
    return fs_find(path) ? 0 : -1;
}

static int fake_unlink(const char *path)
{
    ev("unlink %s", path);
    if (!fs_find(path))
        return -1;
    fs_remove(path);
    return 0;
}

static int fake_stat(const char *path, struct stat *st)
{
    fsent *e = fs_find(path);
    if (!e)
    {
        errno = ENOENT;
        return -1;
    }
    memset(st, 0, sizeof(*st));
    st->st_mtime = e->mtime;
    st->st_mode = S_IFREG | 0640;
    st->st_uid = 49;
    return 0;
}

static int g_chown_fail;
static int fake_chown(const char *path, uid_t uid, gid_t gid)
{
    ev("chown %s %d %d", path, (int)uid, (int)gid);
    return g_chown_fail ? -1 : 0;
}

static int g_open_fd_path_set;
static char g_open_fd_path[256];
static int fake_open(const char *path, int flags, ...)
{
    mode_t mode = 0;
    if (flags & O_CREAT)
    {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, int);
        va_end(ap);
        ev("open %s %s %04o", path, flagnames(flags), (unsigned)mode);
    }
    else
        ev("open %s %s", path, flagnames(flags));
    if (g_open_fail && strcmp(path, g_open_fail) == 0)
        return -1;
    fsent *e = fs_find(path);
    if (!e && (flags & O_CREAT))
        e = fs_slot(path);
    if (!e)
        return -1;
    if (flags & O_TRUNC)
        fs_set_bytes(e, "", 0);
    snprintf(g_open_fd_path, sizeof(g_open_fd_path), "%s", path);
    g_open_fd_path_set = 1;
    return 50;
}

static ssize_t fake_write(int fd, const void *buf, size_t n)
{
    ev("fdwrite %d %zu", fd, n);
    if (g_write_fail || fd != 50 || !g_open_fd_path_set)
        return -1;
    fsent *e = fs_find(g_open_fd_path);
    char *all = malloc(e->len + n + 1);
    memcpy(all, e->data, e->len);
    memcpy(all + e->len, buf, n);
    fs_set_bytes(e, all, e->len + n);
    free(all);
    return (ssize_t)n;
}

static int fake_close(int fd)
{
    ev("close %d", fd);
    return 0;
}

static unsigned fake_sleep(unsigned s)
{
    ev("sleep %u", s);
    return 0;
}

static int fake_usleep(useconds_t us)
{
    ev("usleep %u", (unsigned)us);
    if (g_status_gone_after > 0 && --g_status_gone_after == 0)
        fs_remove("/pps/services/vpn/status");
    return 0;
}

static pid_t fake_waitpid(pid_t pid, int *status, int options)
{
    if (options == WNOHANG)
        ev("waitpid %d %s WNOHANG", (int)pid, status ? "status" : "NULL");
    else
        ev("waitpid %d %s opts=%d", (int)pid, status ? "status" : "NULL", options);
    if (!g_wait_exits)
        return 0;
    if (status)
        *status = g_wait_status;
    return pid;
}

static int fake_fa_addopen(int fd, const char *path, int flags, mode_t mode)
{
    ev("fa addopen %d %s %s %04o", fd, path, flagnames(flags), (unsigned)mode);
    if (fd == 1)
        snprintf(g_fd1_path, sizeof(g_fd1_path), "%s", path);
    return 0;
}
static int fake_fa_adddup2(int fd, int newfd)
{
    ev("fa adddup2 %d %d", fd, newfd);
    return 0;
}
static int fake_fa_addclose(int fd)
{
    ev("fa addclose %d", fd);
    return 0;
}

static int fake_setflags(short flags)
{
    char b[96] = "";
    int rest = flags;
    if (flags & POSIX_SPAWN_SETSIGDEF)
        strcat(b, "SETSIGDEF|"), rest &= ~POSIX_SPAWN_SETSIGDEF;
    if (flags & POSIX_SPAWN_SETSIGMASK)
        strcat(b, "SETSIGMASK|"), rest &= ~POSIX_SPAWN_SETSIGMASK;
    if (flags & POSIX_SPAWN_SETSID)
        strcat(b, "SETSID|"), rest &= ~POSIX_SPAWN_SETSID;
    if (rest)
        strcat(b, "OTHER|");
    b[strlen(b) ? strlen(b) - 1 : 0] = '\0';
    ev("attr flags %s", b);
    return 0;
}

static int fake_setsigdefault(const sigset_t *set)
{
    static const struct { int sig; const char *name; } names[] = {
        {SIGHUP, "HUP"}, {SIGINT, "INT"}, {SIGQUIT, "QUIT"}, {SIGPIPE, "PIPE"}, {SIGTERM, "TERM"},
        {SIGUSR1, "USR1"}, {SIGUSR2, "USR2"}, {SIGCHLD, "CHLD"}};
    char b[96] = "";
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++)
        if (sigismember(set, names[i].sig))
            strcat(strcat(b, b[0] ? " " : ""), names[i].name);
    ev("attr sigdefault %s", b);
    return 0;
}

static int fake_spawnp(pid_t *pid, const char *file, const void *actions, const void *attr, char *const argv[],
                       char *const envp[])
{
    (void)actions;
    (void)attr;
    char line[480];
    int off = snprintf(line, sizeof(line), "spawnp %s ", file);
    for (int i = 0; argv[i]; i++)
        off += snprintf(line + off, sizeof(line) - off, "[%s]", argv[i]);
    ev("%s env=%s", line, envp ? "inherit" : "none");
    int idx = ++g_spawn_n;
    if (idx < 16 && g_spawn_err[idx])
        return g_spawn_err[idx];
    *pid = 1000 + idx;
    if (idx < 16 && g_spawn_out[idx] && g_fd1_path[0]) /* the program's own output, into its stdout file */
    {
        fsent *e = fs_slot(g_fd1_path);
        char *all = malloc(e->len + strlen(g_spawn_out[idx]) + 1);
        memcpy(all, e->data, e->len);
        strcpy(all + e->len, g_spawn_out[idx]);
        fs_set_bytes(e, all, strlen(all));
        free(all);
    }
    return 0;
}

#define access(p, m) fake_access(p, m)
#define unlink(p) fake_unlink(p)
#define stat(p, st) fake_stat(p, st)
#define chown(p, u, g) fake_chown(p, u, g)
#define open(p, ...) fake_open(p, __VA_ARGS__)
#define write(fd, buf, n) fake_write(fd, buf, n)
#define close(fd) fake_close(fd)
#define sleep(s) fake_sleep(s)
#define usleep(us) fake_usleep(us)
#define waitpid(pid, st, opt) fake_waitpid(pid, st, opt)
#define posix_spawnp(pid, file, act, attr, argv, envp) fake_spawnp(pid, file, act, attr, argv, envp)
#define posix_spawn_file_actions_addopen(a, fd, path, flags, mode) fake_fa_addopen(fd, path, flags, mode)
#define posix_spawn_file_actions_adddup2(a, fd, nfd) fake_fa_adddup2(fd, nfd)
#define posix_spawn_file_actions_addclose(a, fd) fake_fa_addclose(fd)
#define posix_spawnattr_setflags(a, flags) fake_setflags(flags)
#define posix_spawnattr_setsigdefault(a, set) fake_setsigdefault(set)

#include "../src/ims_service.c"
void ims_tunnel_close(void) {} /* test_ims_tunnel.c */
void ims_tunnel_restore_wifi(void) {}
#include "../src/dial_format.c"
#include "../src/ims_dca.c"
#include "../src/wifi_calling.c"
#include "../src/wifi_epdg_vpn.c"
#include "../src/switches.c"

/* The ePDG gateway module resolves DNS: replaced by a count the scenario sets. A lookup is an event and adds
   g_fake_epdg_found gateways to the cache. */
int g_fake_epdg_gw, g_fake_epdg_found;

int wifi_epdg_gateway_load(const char *mcc, const char *mnc, epdg_ip_t ips[EPDG_GW_MAX])
{
    (void)mcc;
    (void)mnc;
    for (int i = 0; i < g_fake_epdg_gw && i < EPDG_GW_MAX; i++)
        snprintf(ips[i], sizeof(epdg_ip_t), "192.0.2.%d", i + 1);
    return g_fake_epdg_gw;
}

static int g_gw_imei, g_gw_ipv4;
int wifi_epdg_gateway_imei(const char *mcc, const char *mnc)
{
    (void)mcc, (void)mnc;
    return g_gw_imei;
}
int wifi_epdg_gateway_ipv4(const char *mcc, const char *mnc)
{
    (void)mcc, (void)mnc;
    return g_gw_ipv4;
}
int wifi_epdg_gateway_refresh(const char *mcc, const char *mnc)
{
    ev("epdg_lookup %s %s", mcc, mnc);
    g_fake_epdg_gw += g_fake_epdg_found;
    return g_fake_epdg_gw;
}

#undef access
#undef unlink
#undef stat
#undef chown
#undef open
#undef write
#undef close
#undef sleep
#undef usleep
#undef waitpid
#undef posix_spawnp
#undef posix_spawn_file_actions_addopen
#undef posix_spawn_file_actions_adddup2
#undef posix_spawn_file_actions_addclose
#undef posix_spawnattr_setflags
#undef posix_spawnattr_setsigdefault

/* ---- The neighbour modules ---- */
sim_identity_t g_sim = {"262", "01", "ba", 0};
char g_data_path[512] = "/data";
char g_init_path[512] = "/init";

static int g_carrier_id = 70;
static int g_ir92_ret; /* carrier_load_ir92 result */
static const char *g_ir92_out; /* what it hands back; NULL: the default it was given */
static int g_resolve_ret;
static const char *g_resolve_path = "/var/ims/carrier/imsconfig_70.xml";
static int g_prov_ret;
static dial_format_t g_mode = DIAL_TEL;
static const char *g_domain = "";
static int g_run_ret;
static int g_run_ret_later = -1; /* when >= 0: what every call after the first returns */
static int g_run_calls;
static int g_slay_ret = 1;
static int g_link_ok = 1;

static struct { char name[16]; int seq[16]; int n, pos; } g_ps[4];
static int g_nps;

/* find_pid_by_name(name) answers seq[0], seq[1], ... one per call; the last one stays. */
static void pids(const char *name, int n, ...)
{
    va_list ap;
    va_start(ap, n);
    snprintf(g_ps[g_nps].name, sizeof(g_ps[0].name), "%s", name);
    g_ps[g_nps].n = n;
    for (int i = 0; i < n; i++)
        g_ps[g_nps].seq[i] = va_arg(ap, int);
    va_end(ap);
    g_nps++;
}

int find_pid_by_name(const char *name, int strict)
{
    ev("find %s %d", name, strict);
    for (int i = 0; i < g_nps; i++)
        if (strcmp(g_ps[i].name, name) == 0)
            return g_ps[i].seq[g_ps[i].pos < g_ps[i].n ? g_ps[i].pos++ : g_ps[i].n - 1];
    return 0;
}

int slay_by_name_graceful(const char *name, int timeout_ms)
{
    ev("slay %s %d", name, timeout_ms);
    return g_slay_ret;
}

static const char *g_capture_text = "     pid tid name\n4243523   1 /sbin/io-pkt-v6-hc\n            libc.so.3          @ 177b000\n";
int run_cmd_capture(const char *cmd, char *out, size_t max_len)
{
    ev("capture %s", cmd);
    if (!g_capture_text)
        return -1;
    snprintf(out, max_len, "%s", g_capture_text);
    return (int)strlen(out);
}

int run_cmd_spawn(char *const argv[], const char *log_path)
{
    char line[300] = "";
    for (int i = 0; argv[i]; i++)
        snprintf(line + strlen(line), sizeof(line) - strlen(line), "[%s]", argv[i]);
    ev("run %s log=%s", line, log_path ? log_path : "(null)");
    return g_run_calls++ > 0 && g_run_ret_later >= 0 ? g_run_ret_later : g_run_ret;
}

void spawnattr_unblock_stop_signals(posix_spawnattr_t *attr)
{
    (void)attr;
    ev("unblock_stop_signals");
}

const char *ims_patch_rrm_binary(void)
{
    ev("ims_patch_rrm_binary");
    return "/radio/bin/ims_rrm";
}

const char *wifi_patches_vpn_pps_binary(void)
{
    ev("wifi_patches_vpn_pps_binary");
    return "/init/vpn_pps_patched";
}

const char *wifi_patches_iked_binary(void)
{
    return "/init/iked_patched";
}

int wifi_patches_link_epdg_adapter(void)
{
    ev("wifi_patches_link_epdg_adapter");
    return g_link_ok;
}

int carrier_lookup_id(const char *mcc, const char *mnc, const char *gid1)
{
    return g_carrier_id;
}

static char g_ir92_data_dir[512];
static int g_ir92_carrier_id;
int carrier_load_ir92(const char *data_dir, int carrier_id, const char *default_cfg, char *out, size_t max_len)
{
    snprintf(g_ir92_data_dir, sizeof(g_ir92_data_dir), "%s", data_dir);
    g_ir92_carrier_id = carrier_id;
    if (g_ir92_ret != 0)
        return g_ir92_ret;
    snprintf(out, max_len, "%s", g_ir92_out ? g_ir92_out : default_cfg);
    return 0;
}

int carrier_ims_config_path(const char *mcc, const char *mnc, const char *gid1, char *out_path, size_t max_len)
{
    if (g_resolve_ret == 0)
        snprintf(out_path, max_len, "%s", g_resolve_path);
    return g_resolve_ret;
}

int carrier_ims_config_allow_provisioning(const char *xml_path)
{
    ev("provision %s", xml_path);
    return g_prov_ret;
}

dial_format_t dial_state_format(void) { return g_mode; }
const char *dial_state_home_domain(void) { return g_domain; }

void log_msg(const char *fmt, ...)
{
    char text[500];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    ev("log %s", text);
}

void bbe_exit_fail(const char *err_msg, int code)
{
    ev("exit %s %d", err_msg, code);
    longjmp(g_exit_jmp, 1);
}

/* platform_lifecycle.c: whether the monitor runs, and the restart in place. */
volatile int g_lte_monitor_running;
void lifecycle_request_restart(void)
{
    ev("restart requested");
}

/* Runs fn; 1 if it ended in bbe_exit_fail(). */
static int guarded(void (*fn)(void))
{
    if (setjmp(g_exit_jmp) == 0)
    {
        fn();
        return 0;
    }
    return 1;
}

/* "ab" x n */
static const char *repeat(const char *s, int n)
{
    static char bufs[4][70000];
    static int k;
    char *b = bufs[k++ & 3];
    b[0] = '\0';
    for (int i = 0; i < n; i++)
        strcat(b, s);
    return b;
}

/* Every scenario runs in its own process: the statics of ims_service.c start fresh each time. */
static int g_failed, g_run;
static void run(const char *name, void (*fn)(void))
{
    fflush(stdout);
    fflush(stderr);
    pid_t p = fork();
    if (p == 0)
    {
        fn();
        _exit(0);
    }
    int st = 0;
    waitpid(p, &st, 0);
    g_run++;
    if (st != 0)
    {
        printf("FAIL %s\n", name);
        g_failed++;
    }
}
#define RUN(fn) run(#fn, fn)

#endif /* IMS_CONTROL_FAKE_H */
