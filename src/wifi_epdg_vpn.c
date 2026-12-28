#include "wifi_epdg_vpn.h"
#include "sim_identity.h"
#include "switches.h"
#include "wifi_calling.h"
#include "wifi_epdg_gateway.h"
#include "wifi_patches.h"
#include "platform_paths.h"
#include "platform_log.h"
#include "platform_file.h"
#include "platform_proc.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <fcntl.h>
#include <spawn.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/wait.h>

extern char **environ;

#define VPN_PPS_BIN "/base/usr/sbin/vpn_pps"
#define VPN_PPS_STATUS "/pps/services/vpn/status"
#define VPN_PPS_ADAPTERS "iked ims anyconnect p2e niap"
/* uid 49 (vpn), gid 0 and the supplementary groups of the stock vpn_pps. */
#define VPN_ID "49:0,49,25,385,1000,1200,1002,1202,1006,1206,1007,1207,1008,1208"

/* Runs `on` as the vpn user, appending its output to vpn-start.log: the only trace of a program that
   dies before it logs. stdin is /dev/null in case the daemon was started with none. */
/* ponytail: the log only grows until a reboot clears RUN_PATH; cap it if iked turns out chatty. */
static int spawn_as_vpn(const char *what, char *const args[], posix_spawnattr_t *attr, pid_t *pid)
{
    char log_path[512], header[128];
    snprintf(log_path, sizeof(log_path), "%s/vpn-start.log", RUN_PATH);
    snprintf(header, sizeof(header), "--- %s\n", what);
    append_file(log_path, header);

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&actions, 1, log_path, O_WRONLY | O_CREAT | O_APPEND, 0644);
    posix_spawn_file_actions_adddup2(&actions, 1, 2);
    int status = posix_spawnp(pid, "on", &actions, attr, args, environ);
    posix_spawn_file_actions_destroy(&actions);
    return status;
}

/* Reaps `on` and, after a failed start, logs how it ended. `on -d` prints nothing on failure and
   exits with 10 after a good detached start. */
static void reap_on(const char *who, pid_t pid, int started)
{
    int status = 0;
    if (waitpid(pid, &status, WNOHANG) != pid || started)
        return;
    if (WIFEXITED(status))
        log_msg("[BBE] %s: exited with status %d", who, WEXITSTATUS(status));
    else if (WIFSIGNALED(status))
        log_msg("[BBE] %s: killed by signal %d", who, WTERMSIG(status));
}

/* The tail of vpn-start.log, for the daemon log: what a failed start printed. */
static void log_vpn_start_output(const char *who)
{
    static char text[4096]; /* also runs on the reconnect thread */
    char log_path[512];
    snprintf(log_path, sizeof(log_path), "%s/vpn-start.log", RUN_PATH);
    int len = read_file(log_path, text, sizeof(text));
    if (len <= 0)
        return;
    const char *tail = len > 300 ? text + len - 300 : text;
    log_msg("[BBE] %s: start output: %s", who, tail);
}

/* Starts vpn_pps with this adapter list as uid 49 (vpn), gid 0, as the phone runs it. authman lets
   only uid 49 register vpn_pps's CSM service, and the binary is root:nto rwxr-x---, so gid 0 is needed
   to exec it. All non-root abilities are allowed but not inherited: vpn_pps denies PROT_EXEC and ability
   53 after loading its adapters, and iked would inherit that and fail to spawn.
   Returns 1 if it is still running 3 s later. */
/* ponytail: broader abilities than stock; copy the launcher's grants if this outlives the test. */
static int start_vpn_pps(const char *adapters)
{
    /* The epdg list runs our patched copy; the stock list keeps the system binary. */
    const char *bin = strstr(adapters, " epdg") ? wifi_patches_vpn_pps_binary() : VPN_PPS_BIN;
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    sigset_t sigdefault;
    sigemptyset(&sigdefault);
    sigaddset(&sigdefault, SIGTERM);
    sigaddset(&sigdefault, SIGINT);
    posix_spawnattr_setsigdefault(&attr, &sigdefault);
    spawnattr_unblock_stop_signals(&attr);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSID);

    /* -u takes uid:gid,groups. Without the stock groups, certmgr_Init fails with EACCES. */
    char *args[] = {"on", "-d", "-u", VPN_ID, "-A", "nonroot,allow",
                    (char *)bin, "-p", "-a", (char *)adapters, NULL};
    pid_t pid;
    int status = spawn_as_vpn(adapters, args, &attr, &pid);
    posix_spawnattr_destroy(&attr);
    if (status != 0)
    {
        log_msg("[BBE] VPN_PPS: start failed: %s", strerror(status));
        return 0;
    }

    sleep(3);
    int started = find_pid_by_name("vpn_pps", 0) > 0;
    reap_on("VPN_PPS", pid, started);
    if (!started)
        log_vpn_start_output("VPN_PPS");
    return started;
}

/* The network settings that live in the running programs: the IMEI or IMEISV in iked's copy, IPv4 in the adapter's.
   IMEISV is bit 2, so the values written by earlier builds keep their meaning. */
static int login_settings(void)
{
    int imei = wifi_epdg_gateway_imei(g_sim.mcc, g_sim.mnc);
    return (imei != 0) | wifi_epdg_gateway_ipv4(g_sim.mcc, g_sim.mnc) << 1 | (imei == 2) << 2;
}

/* vpn_pps loads its adapters once, at start, so adding epdg means restarting it, once: the pid file
   names the vpn_pps started here and the login settings it was started with: a SIM of a network with other
   settings restarts it, and iked with it. ims_rrm must be stopped first, since its IPsec sessions live in
   vpn_pps. If the epdg one does not stay up, the stock list comes back and vpn-pps-epdg-failed
   stops further attempts until a reboot (RUN_PATH is emptied by one) or the next install; a missing vpn_pps can still
   be started. The marker was in data/ up to 3.1.3-8: a phone switched off during the start kept it, and Wi-Fi calling
   stayed off after the reboot. */
static void vpn_pps_add_epdg(void)
{
    char pid_path[512], failed_path[600], bin_path[600], buf[24] = "";
    snprintf(pid_path, sizeof(pid_path), "%s/vpn_pps.pid", RUN_PATH);
    snprintf(failed_path, sizeof(failed_path), "%s/vpn-pps-epdg-failed", RUN_PATH);
    snprintf(bin_path, sizeof(bin_path), "%s/ims_manager", g_init_path);
    struct stat marker, bin;
    int failed = stat(failed_path, &marker) == 0 && stat(bin_path, &bin) == 0 && marker.st_mtime >= bin.st_mtime;

    /* One started before this install still runs the older adapter patches: restart it once. */
    struct stat pid_st;
    int stale = stat(pid_path, &pid_st) == 0 && stat(bin_path, &bin) == 0 && pid_st.st_mtime < bin.st_mtime;

    int old = find_pid_by_name("vpn_pps", 0);
    if (old > 0 && failed)
        return;
    int settings = login_settings();
    if (old > 0 && !stale && read_file(pid_path, buf, sizeof(buf)) > 0)
    {
        int pid = 0, started_with = 0;
        sscanf(buf, "%d %d", &pid, &started_with);
        if (pid == old && started_with == settings)
            return;
        if (pid == old)
            log_msg("[BBE] VPN_PPS: other login settings for %s%s", g_sim.mcc, g_sim.mnc);
    }
    if (old <= 0 && failed)
    {
        log_msg(start_vpn_pps(VPN_PPS_ADAPTERS) ? "[BBE] VPN_PPS: was down, stock adapters back"
                                                : "[BBE] VPN_PPS: down, a reboot restores it");
        return;
    }

    /* The stock epdg adapter crashes vpn_pps at the first login, so epdg needs the patched copy. */
    if (!wifi_patches_link_epdg_adapter())
    {
        if (old <= 0)
            log_msg(start_vpn_pps(VPN_PPS_ADAPTERS) ? "[BBE] VPN_PPS: was down, stock adapters back"
                                                    : "[BBE] VPN_PPS: down, a reboot restores it");
        return;
    }

    if (old > 0 && slay_by_name_graceful("vpn_pps", 5000) < 0)
    {
        log_msg("[BBE] VPN_PPS: stop failed");
        return;
    }
    /* An iked left from the old vpn_pps keeps its event socket: the new one's epdg adapter then
       fails to load and IKE_AUTH is never sent. start_iked() starts a fresh one. */
    if (slay_by_name_graceful("iked", 5000) > 0)
        log_msg("[BBE] IKED: stopped");
    /* The status object goes when the old vpn_pps is fully gone. */
    for (int i = 0; i < 50 && access(VPN_PPS_STATUS, F_OK) == 0; i++)
        usleep(100000);

    if (start_vpn_pps(VPN_PPS_ADAPTERS " epdg"))
    {
        char pid_buf[24];
        snprintf(pid_buf, sizeof(pid_buf), "%d %d", find_pid_by_name("vpn_pps", 0), settings);
        write_file(pid_path, pid_buf, 0644);
        unlink(failed_path); /* an older build's failure no longer applies */
        log_msg("[BBE] VPN_PPS: restarted with epdg");
        return;
    }

    write_file(failed_path, "", 0644);
    log_msg(start_vpn_pps(VPN_PPS_ADAPTERS) ? "[BBE] VPN_PPS: epdg failed, stock adapters back"
                                            : "[BBE] VPN_PPS: down, a reboot restores it");
}

/* With Wi-Fi calling off, a vpn_pps without the epdg adapter exits at start on the saved ePDG profile
   and nothing restarts it. So: stop our epdg vpn_pps, drop the RoveMgr profiles, and start the stock
   one if none runs. The file is replaced whole, then given back its owner; a failed write leaves it as it was. */
#define VPN_PPS_CONF "/var/etc/netsecure/vpn_pps.conf"

static void vpn_pps_drop_epdg(void)
{
    static char conf[65536]; /* also runs on the reconnect thread */
    char pid_path[512], adapter[600], buf[16] = "";
    snprintf(pid_path, sizeof(pid_path), "%s/vpn_pps.pid", RUN_PATH);
    snprintf(adapter, sizeof(adapter), "%s/libvpn_adapter_epdg_g.so", g_init_path);
    int old = find_pid_by_name("vpn_pps", 0);
    int ours = old > 0 && read_file(pid_path, buf, sizeof(buf)) > 0 && atoi(buf) == old;
    int profile = read_file(VPN_PPS_CONF, conf, sizeof(conf)) > 0 && strstr(conf, "\"owner\":\"RoveMgr\"");

    /* Only after Wi-Fi calling was used here; the stock vpn_pps may already have dropped the profile. */
    if (!ours && !profile && (old > 0 || access(adapter, F_OK) != 0))
        return;

    if (ours)
    {
        if (slay_by_name_graceful("vpn_pps", 5000) < 0)
        {
            log_msg("[BBE] VPN_PPS: stop failed");
            return;
        }
        for (int i = 0; i < 50 && access(VPN_PPS_STATUS, F_OK) == 0; i++)
            usleep(100000);
        unlink(pid_path);
        /* start_iked() started it for our vpn_pps; the stock one starts its own when a VPN needs it. */
        if (slay_by_name_graceful("iked", 5000) > 0)
            log_msg("[BBE] IKED: stopped");
    }
    /* Read again, since vpn_pps saves its profiles as it exits. A file that fills the buffer may hold the
       user's own VPN profiles, so it is never rewritten from a partial read. */
    int len = read_file(VPN_PPS_CONF, conf, sizeof(conf));
    if (len > 0 && len < (int)sizeof(conf) - 1 && drop_lines_with(conf, "\"owner\":\"RoveMgr\"") > 0)
    {
        struct stat st;
        if (stat(VPN_PPS_CONF, &st) == 0)
        {
            int ok = write_file_replace(VPN_PPS_CONF, conf, st.st_mode & 07777) == 0 &&
                     chown(VPN_PPS_CONF, st.st_uid, st.st_gid) == 0;
            log_msg(ok ? "[BBE] VPN_PPS: ePDG profile removed" : "[BBE] VPN_PPS: could not remove the ePDG profile");
        }
    }
    if (find_pid_by_name("vpn_pps", 0) <= 0)
        log_msg(start_vpn_pps(VPN_PPS_ADAPTERS) ? "[BBE] VPN_PPS: stock adapters back"
                                                : "[BBE] VPN_PPS: down, a reboot restores it");
}

/* Spawns iked once. Returns 1 if it is running 2 s later. */
static int spawn_iked(void)
{
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    spawnattr_unblock_stop_signals(&attr);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSID);
    char *args[] = {"on", "-d", "-u", VPN_ID, "-A", "nonroot,allow", (char *)wifi_patches_iked_binary(), "-F", "-v3", NULL};
    pid_t pid;
    int status = spawn_as_vpn("iked", args, &attr, &pid);
    posix_spawnattr_destroy(&attr);
    if (status != 0)
    {
        log_msg("[BBE] IKED: start failed: %s", strerror(status));
        return 0;
    }
    sleep(2);
    int started = find_pid_by_name("iked", 0) > 0;
    reap_on("IKED", pid, started);
    if (started)
    {
        log_msg("[BBE] IKED: started");
        return 1;
    }
    log_msg("[BBE] IKED: exited at start");
    log_vpn_start_output("IKED");
    return 0;
}

/* iked is started here because vpn_pps cannot spawn it (EPERM, probably the ability it denies after
   init); the adapter attaches to the running one. Right after an install the new iked was once gone
   within 2 s with no output (Vodafone UA, 2026-12-13: Wi-Fi calling dead until a reboot), so a failed
   start gets one more try a few seconds later. */
/* ponytail: two tries; if iked dies later the adapter cannot start another until the next ims_service_start(). */
#define IKED_RETRY_SEC 5
static void start_iked(void)
{
    if (find_pid_by_name("iked", 0) > 0)
        return;
    if (spawn_iked())
        return;
    sleep(IKED_RETRY_SEC);
    log_msg("[BBE] IKED: second try");
    spawn_iked();
}

/* io-pkt drops the P-CSCF's SIP IPsec replies inside a NAT-T tunnel (see devnp-volte-natt.c); this module's input
   hook fixes that. It is mounted once per io-pkt, at the first daemon start after a boot, before any tunnel: a
   second mount, by a daemon started over a running tunnel after an install had replaced the file, ended with io-pkt
   panicking "blown stack handling 0x106" (seen on Vodafone UA: Wi-Fi, USB and mobile data gone until a reboot). A changed
   module therefore only takes effect after a reboot. When io-pkt's map cannot be read, no mount: never risk it.
   The module also keeps the stock crypto driver from overrunning io-pkt's stack. By default it moves IPsec crypto to
   swcr; with data/crypto-iv it leaves the driver in place and replaces only its IV source, and falls back to the
   move when the driver is not the build it knows. A second, read-only mount says which of the two happened. */
void wifi_epdg_vpn_natt_fix(void)
{
    /* The whole map is over 50 KB: keep only io-pkt's own lines (so a readable map is never empty) and ours. */
    static char map[8192];
    int n = run_cmd_capture("pidin -p io-pkt-v6-hc mem 2>/dev/null | grep -e io-pkt -e volte-natt", map, sizeof(map));
    if (n <= 0)
    {
        log_msg("[BBE] NATT_FIX: io-pkt map unreadable, not loaded");
        return;
    }
    /* Any revision of the module: an older one stays loaded until a reboot, and pidin cuts the name's start. */
    if (strstr(map, "volte-natt"))
    {
        log_msg("[BBE] NATT_FIX: already loaded");
        return;
    }

    char module[600], log_file[512];
    snprintf(module, sizeof(module), "%s/devnp-volte-natt3.so", g_init_path);
    snprintf(log_file, sizeof(log_file), "%s/natt.log", RUN_PATH);
    int own_iv = switch_on(SWITCH_CRYPTO_IV, 0);
    char *args[] = {"mount", "-T", "io-pkt", "-o", own_iv ? "natt-iv" : "natt", module, NULL};
    if (run_cmd_spawn(args, log_file) != 0)
    {
        log_msg("[BBE] NATT_FIX: failed");
        return;
    }
    if (!own_iv)
    {
        log_msg("[BBE] NATT_FIX: on");
        return;
    }
    char *status[] = {"mount", "-T", "io-pkt", "-o", "iv-status", module, NULL};
    log_msg(run_cmd_spawn(status, NULL) == 0 ? "[BBE] NATT_FIX: on, stock crypto with own IVs"
                                             : "[BBE] NATT_FIX: on, crypto moved to swcr (driver not recognised)");
}

void wifi_epdg_vpn_prepare(void)
{
    if (g_wifi_calling)
    {
        vpn_pps_add_epdg();
        start_iked();
    }
    else
        vpn_pps_drop_epdg();
}
