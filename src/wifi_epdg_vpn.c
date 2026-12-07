#include "wifi_epdg_vpn.h"
#include "wifi_calling.h"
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
/* uid 49 (vpn), gid 0 and the supplementary groups of the stock vpn_pps (pidin, Passport 10.3.3). */
#define VPN_ID "49:0,49,25,385,1000,1200,1002,1202,1006,1206,1007,1207,1008,1208"

/*
 * Runs `on` as the vpn user with its output, and the program's, appended to vpn-start.log. That is
 * the only trace of a program that dies before it logs. stdin is /dev/null in case the daemon
 * was started with none.
 * ponytail: the file only grows until the next reboot clears RUN_PATH; cap it if iked turns out chatty.
 */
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

/* Reaps `on`, and after a failed start logs how it ended. `on -d` prints nothing when it fails:
   status 1 was its refusal to switch users at boot (daemon_main.c, real group), and it exits
   with 10 after a good detached start. */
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

/* The end of vpn-start.log, for the daemon log: what the failed start printed. */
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

/*
 * Starts vpn_pps with this adapter list as uid 49 (vpn), gid 0, as the phone runs it: authman only
 * lets uid 49 register vpn_pps's CSM service, and as root it exits at once with
 * "csm_service_initialize 89" (2.51-9). gid 0 because the binary is rwxr-x--- root:nto, so `-u vpn`
 * (gid 49) can't even exec it (2.51-11). The abilities its launcher grants are unknown, so every
 * non-root ability is allowed. Not inherited: after its adapters load, vpn_pps denies and locks
 * PROT_EXEC (23) and ability 53, and with `inherit` the epdg adapter's iked inherited the deny,
 * couldn't load its libraries, and spawn failed with EPERM ("IKED failed to launch 1", 2.51-13).
 * Returns 1 if it is still running 3 s later.
 * ponytail: broader abilities than stock; copy the launcher's grants if this outlives the test.
 */
static int start_vpn_pps(const char *adapters)
{
    /* The epdg one runs our copy with the EAP-AKA answer fix (ims_patch.c); the stock adapter list
       keeps the system binary. */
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

    /* The phone's `on` has no -U (that one in ims_service_start() is ims_rrm's own option): -u
       uid:gid,groups. The groups are the stock vpn_pps's (pidin, Passport 10.3.3): without them
       certmgr_Init fails with EACCES; with them vpn_pps starts and loads epdg (2026-12-06). */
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

/*
 * Wi-Fi calling needs vpn_pps's epdg adapter. vpn_pps loads its adapters once, at start, from -a;
 * the phone starts it as `vpn_pps -p`, and the built-in list leaves epdg out, so the rove
 * manager's ePDG profile got "unknown adapter type". It is restarted with epdg added, once: the pid
 * file names the vpn_pps started here. ims_rrm must be stopped, since its IPsec sessions live in
 * vpn_pps; user VPNs drop for the restart. The phone is never left without vpn_pps: if the epdg one
 * doesn't stay up, the stock list comes back, and data/vpn-pps-epdg-failed stops further epdg
 * attempts until the next install (it counts only if newer than the daemon binary), but still lets
 * a missing vpn_pps be started again.
 */
static void vpn_pps_add_epdg(void)
{
    char pid_path[512], failed_path[600], bin_path[600], buf[16] = "";
    snprintf(pid_path, sizeof(pid_path), "%s/vpn_pps.pid", RUN_PATH);
    snprintf(failed_path, sizeof(failed_path), "%s/vpn-pps-epdg-failed", g_data_path);
    snprintf(bin_path, sizeof(bin_path), "%s/ims_manager", g_init_path);
    struct stat marker, bin;
    int failed = stat(failed_path, &marker) == 0 && (stat(bin_path, &bin) != 0 || marker.st_mtime >= bin.st_mtime);

    int old = find_pid_by_name("vpn_pps", 0);
    if (old > 0 && (failed || (read_file(pid_path, buf, sizeof(buf)) > 0 && atoi(buf) == old)))
        return;
    if (old <= 0 && failed)
    {
        log_msg(start_vpn_pps(VPN_PPS_ADAPTERS) ? "[BBE] VPN_PPS: was down, stock adapters back"
                                                : "[BBE] VPN_PPS: down, a reboot restores it");
        return;
    }

    /* The stock epdg adapter crashes vpn_pps at the first ePDG login (ims_patch.c), so no epdg
       without the patched copy. */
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
    /* Its status object is critical: it goes when the old vpn_pps is fully gone. */
    for (int i = 0; i < 50 && access(VPN_PPS_STATUS, F_OK) == 0; i++)
        usleep(100000);

    if (start_vpn_pps(VPN_PPS_ADAPTERS " epdg"))
    {
        char pid_buf[16];
        snprintf(pid_buf, sizeof(pid_buf), "%d", find_pid_by_name("vpn_pps", 0));
        write_file(pid_path, pid_buf, 0644);
        log_msg("[BBE] VPN_PPS: restarted with epdg");
        return;
    }

    write_file(failed_path, "", 0644);
    log_msg(start_vpn_pps(VPN_PPS_ADAPTERS) ? "[BBE] VPN_PPS: epdg failed, stock adapters back"
                                            : "[BBE] VPN_PPS: down, a reboot restores it");
}

/*
 * With Wi-Fi calling off. The rove manager's ePDG profile is saved in vpn_pps.conf, and a vpn_pps
 * without the epdg adapter (the stock one at every boot) exits at start on it: "Adapter type 0 not
 * implemented", profile_mgr_initialize 22 (2026-12-06). It rewrites the file without the profile
 * as it exits, but nothing starts it again, so the phone is left with no VPNs and no IMS IPsec.
 * So: stop our epdg vpn_pps, drop the RoveMgr profiles, and start the stock vpn_pps if none runs.
 * The file is rewritten in place to keep its owner (vpn) and mode.
 */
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

    /* Only after Wi-Fi calling was used here: the patched adapter copy stays once written. The
       stock vpn_pps may already have dropped the profile while dying at boot. */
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
    }
    /* Read again: vpn_pps saves its profiles as it exits. A file that fills the buffer may hold
       more (the user's own VPN profiles), so it is never rewritten from a partial read. */
    int len = read_file(VPN_PPS_CONF, conf, sizeof(conf));
    if (len > 0 && len < (int)sizeof(conf) - 1 && drop_lines_with(conf, "\"owner\":\"RoveMgr\"") > 0)
    {
        int fd = open(VPN_PPS_CONF, O_WRONLY | O_TRUNC | O_CLOEXEC);
        size_t n = strlen(conf);
        int ok = fd >= 0 && write(fd, conf, n) == (ssize_t)n;
        if (fd >= 0)
            close(fd);
        log_msg(ok ? "[BBE] VPN_PPS: ePDG profile removed" : "[BBE] VPN_PPS: could not remove the ePDG profile");
    }
    if (find_pid_by_name("vpn_pps", 0) <= 0)
        log_msg(start_vpn_pps(VPN_PPS_ADAPTERS) ? "[BBE] VPN_PPS: stock adapters back"
                                                : "[BBE] VPN_PPS: down, a reboot restores it");
}

/*
 * vpn_pps's epdg adapter starts iked itself (`iked -F -v3`) only when none runs, and from vpn_pps
 * that spawn fails with EPERM ("IKED failed to launch 1", 2.51-13/14), most likely because of the
 * ability vpn_pps denies and locks after init (53, a BB10 one). Started here as the same user, it
 * runs, and the adapter attaches to it ("IKED exists", adapter LOADED, 2026-12-06).
 * ponytail: started once; if iked dies, the adapter can't start another until the next ims_service_start().
 */
static void start_iked(void)
{
    if (find_pid_by_name("iked", 0) > 0)
        return;
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    spawnattr_unblock_stop_signals(&attr);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSID);
    char *args[] = {"on", "-d", "-u", VPN_ID, "-A", "nonroot,allow", "/usr/sbin/iked", "-F", "-v3", NULL};
    pid_t pid;
    int status = spawn_as_vpn("iked", args, &attr, &pid);
    posix_spawnattr_destroy(&attr);
    if (status != 0)
    {
        log_msg("[BBE] IKED: start failed: %s", strerror(status));
        return;
    }
    sleep(2);
    int started = find_pid_by_name("iked", 0) > 0;
    reap_on("IKED", pid, started);
    if (started)
    {
        log_msg("[BBE] IKED: started");
        return;
    }
    log_msg("[BBE] IKED: exited at start");
    log_vpn_start_output("IKED");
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
