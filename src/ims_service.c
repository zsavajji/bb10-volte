#include "ims_service.h"
#include "ims_patch.h"
#include "carrier_publish.h"
#include "platform_paths.h"
#include "carrier_ims_config.h"
#include "carrier_lookup.h"
#include "app_requests.h"
#include "sim_identity.h"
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

char g_ims_xml_path[256] = {0};
int g_wifi_calling = 0;

/* --- Provider & IMS control --- */

void provider_enable(void)
{
    char module_path[512];
    char log_file[512];

    snprintf(module_path, sizeof(module_path), "%s/devnp-volte-swcrypto.so", g_init_path);
    snprintf(log_file, sizeof(log_file), "%s/provider.log", RUN_PATH);

    char *args[] = {
        "mount",
        "-T", "io-pkt",
        "-o", "enable",
        module_path,
        NULL};

    if (run_cmd_spawn(args, log_file) != 0)
        bbe_exit_fail("PROVIDER_FAILED", 1);
}

void stop_ims(void)
{
    int stopped = slay_by_name_graceful("ims_rrm", 15000);

    if (stopped < 0)
        bbe_exit_fail("IMS_STOP_FAILED", 1);
    if (stopped > 0)
        sleep(2);
}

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
    const char *bin = strstr(adapters, " epdg") ? vpn_pps_binary() : VPN_PPS_BIN;
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    sigset_t sigdefault;
    sigemptyset(&sigdefault);
    sigaddset(&sigdefault, SIGTERM);
    sigaddset(&sigdefault, SIGINT);
    posix_spawnattr_setsigdefault(&attr, &sigdefault);
    spawnattr_unblock_stop_signals(&attr);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSID);

    /* The phone's `on` has no -U (that one in start_ims() is ims_rrm's own option): -u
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
    if (!epdg_adapter_link())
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
 * ponytail: started once; if iked dies, the adapter can't start another until the next start_ims().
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

void start_ims(void)
{
    if (g_wifi_calling)
    {
        vpn_pps_add_epdg();
        start_iked();
    }
    else
        vpn_pps_drop_epdg();

    char log_file[512];
    snprintf(log_file, sizeof(log_file), "%s/ims-start.log", RUN_PATH);

    int fd = open(log_file, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);

    if (fd >= 0)
    {
        posix_spawn_file_actions_adddup2(&actions, fd, STDOUT_FILENO);
        posix_spawn_file_actions_adddup2(&actions, fd, STDERR_FILENO);
        posix_spawn_file_actions_addclose(&actions, fd);
    }

    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);

    sigset_t sigdefault;
    sigemptyset(&sigdefault);
    sigaddset(&sigdefault, SIGTERM);
    sigaddset(&sigdefault, SIGINT);

    posix_spawnattr_setsigdefault(&attr, &sigdefault);
    /* The monitor thread starts most ims_rrm processes, and it blocks the stop signals. */
    spawnattr_unblock_stop_signals(&attr);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSID);

    char *args[] = {
        "on", "-d", (char *)ims_rrm_binary(),
        "-U", "453:31,80,387,427,521,1001",
        NULL};

    /* `on` execs ims_rrm, so it is our child. Reap one that crashed or was killed. */
    static pid_t last_pid = 0;
    if (last_pid > 0)
        waitpid(last_pid, NULL, WNOHANG);

    pid_t pid;
    int status = posix_spawnp(&pid, "on", &actions, &attr, args, NULL);

    if (status != 0)
    {
        LOG_VERBOSE("Failed to spawn ims_rrm process, error: %d", status);
    }
    else
    {
        last_pid = pid;
        LOG_VERBOSE("Spawned ims_rrm successfully with PID %d", pid);
    }

    posix_spawnattr_destroy(&attr);
    posix_spawn_file_actions_destroy(&actions);
    if (fd >= 0)
    {
        close(fd);
    }
}

void apply_volte_provisioning(void)
{
    if (g_ims_xml_path[0] == '\0')
    {
        if (ims_resolve_config_path(g_sim.mcc, g_sim.mnc, g_sim.gid1, g_ims_xml_path, sizeof(g_ims_xml_path)) != 0)
        {
            snprintf(g_ims_xml_path, sizeof(g_ims_xml_path), "/var/ims/carrier/imsconfig_0%s.xml", g_sim.mnc);
        }
    }

    /* Not fatal: the registration and incoming checks decide the outcome. */
    if (ims_enable_volte_provisioning(g_ims_xml_path) != 0)
    {
        log_msg("[BBE] PROVISIONING_FAILED: %s", g_ims_xml_path);
        return;
    }

    LOG_VERBOSE("VoLTE provisioning applied via XML: %s", g_ims_xml_path);
}

void write_dca_configs(void)
{
    mkdir_p("/var/dca/sources/ims/services/carrier_config/ims", 0755);

    int carrier_id = ims_get_carrier_id(g_sim.mcc, g_sim.mnc, g_sim.gid1);

    /* The phone's SDP answer copies these lists. Answering a network offer of
       0,2,4,7 (AMR-WB 0,1,2) with only 7 (AMR-WB 2), the stock values, left
       incoming calls with no audio from the phone, and the network ended them
       after about 30 seconds. A carrier may ship data/ir92-<id> to replace it. */
    const char *ir92_default = "@ir92\nUsePreconditions:b:true\nSMS_Format::3GPP\namr_modeset_list::0,2,4,7\namrwb_modeset_list::0,1,2\n";
    char ir92_cfg[512];
    if (carrier_id <= 0 ||
        ims_load_ir92_config(g_data_path, carrier_id, ir92_default, ir92_cfg, sizeof(ir92_cfg)) != 0)
        snprintf(ir92_cfg, sizeof(ir92_cfg), "%s", ir92_default);
    write_file(IR92_PATH, ir92_cfg, 0644);

    /* The dial form follows the settings app's mode. IntUrlFmt/NatUrlFmt 0 dials
       tel:<number> (ImsApiPhone, getter at 0x8dff0); 1 dials sip:<number>@<home domain>;
       user=phone. The home domain is the IMSI one unless sip-learned writes
       Home_network_domain_name, which the home-domain patch in ims_patch.c lets win.
       EE and Telekom DE answered the IMSI-domain form with 503 "(1:223)". */
    const char *mode = volte_settings_mode();
    const char *domain = volte_settings_domain();

    char dial_cfg[192];
    if (strcmp(mode, "sip-learned") == 0 && domain[0])
    {
        snprintf(dial_cfg, sizeof(dial_cfg),
                 "Home_network_domain_name::%s\nIntUrlFmt:n:1\nNatUrlFmt:n:1\n", domain);
        LOG_VERBOSE("DIAL_MODE: sip-learned, domain %s", domain);
    }
    else if (strcmp(mode, "sip-imsi") == 0)
    {
        snprintf(dial_cfg, sizeof(dial_cfg), "IntUrlFmt:n:1\nNatUrlFmt:n:1\n");
        LOG_VERBOSE("DIAL_MODE: sip-imsi");
    }
    else
    {
        snprintf(dial_cfg, sizeof(dial_cfg), "IntUrlFmt:n:0\nNatUrlFmt:n:0\n");
        LOG_VERBOSE("DIAL_MODE: tel");
    }

    /* A network with no 2G or 3G (data/no-cs-<id>) has nothing to redial on: the CS attempt
       takes the phone off LTE and drops the IMS registration, and the call fails anyway. The
       keys are written with their off values, since a key left out may keep its old value in
       PPS. ims_rrm's startCsfbTimer() starts no timer for a value of 0 or less. */
    int no_cs = carrier_flag_set("no-cs");

    /* Wi-Fi calling, experimental. A data/epdg-<id> file is the @epdg object that ims_rrm's rove
       manager reads: Enabled:b:true lets it move IMS onto the carrier's ePDG tunnel over Wi-Fi, and
       RoveIn_Restriction::none is needed with it, since a missing key means ir94_only (video
       profiles only). IMS must also list WIFI as a network. The tunnel's settings are the
       <EPDGConfiguration> of the ims service in the carrier profile. The carrier file says the
       carrier has a gateway; the data/wifi-calling switch (off by default, flipped in the app)
       says the user wants it. */
    char epdg_path[600], epdg_cfg[512] = "";
    snprintf(epdg_path, sizeof(epdg_path), "%s/epdg-%d", g_data_path, carrier_id);
    char wifi_switch[600];
    snprintf(wifi_switch, sizeof(wifi_switch), "%s/wifi-calling", g_data_path);
    int wifi = carrier_id > 0 && read_file(epdg_path, epdg_cfg, sizeof(epdg_cfg)) > 0 &&
               strncmp(epdg_cfg, "@epdg\n", 6) == 0 && access(wifi_switch, F_OK) == 0;
    /* Wi-Fi first, as stock Verizon lists it: the order sets the rove priorities (LTE 0, WIFI 1
       with "LTE","WIFI"), and with Wi-Fi ranked below LTE ims_rrm ignores the ePDG interface for
       the ims service ("Ignoring RAN up switch", 2.51-28, tunnel and P-CSCF already up). */
    const char *networks = wifi ? "\"WIFI\",\"LTE\"" : "\"LTE\"";
    g_wifi_calling = wifi;

    char ims_cfg[2048];
    snprintf(ims_cfg, sizeof(ims_cfg),
             "@ims\n"
             "IMS_services:json:[{\"service\":\"voice\",\"feature_tag\":\"urn:urn-7:3gpp-service.ims.icsi.mmtel\",\"network\":[%s]}]\n"
             "Mobility_Management_IMS_Voice_Termination:n:1\n"
             "IMS_profilesV2:json:[%s]\n"
             "supported_networks:json:[%s]\n"
             "PCSCF_discoveryV2:json:[\"PCO\"]\n"
             "SDK_Config::3GPP\n"
             "IMS_always_on:b:true\n"
             /* ponytail: HD Voice on for every network; add per-carrier
                handling if one rejects AMR-WB. */
             "AudioConfig:json:{\"HDvoice\":true}\n"
             /* Values from the stock config of a carrier that ships them (BlackBerry's own
                PPS DB). They let ims_rrm hand a VoLTE call the network refuses (SilentRedial)
                or doesn't answer in time (SIP_Timer_CSFB) back to the phone service to redial
                over CS (3G or 2G). Which error codes trigger the redial is not verified yet. */
             "SilentRedial:b:%s\n"
             "SIP_Timer_CSFB:n:%d\n"
             "%s",
             networks, wifi ? "\"IR92\",\"WFC\"" : "\"IR92\"", networks, no_cs ? "false" : "true",
             no_cs ? 0 : 6, dial_cfg);

    /* Written with its off value once it exists, since a key left out may keep its old value in PPS. */
    const char *epdg_dca = "/var/dca/sources/ims/services/carrier_config/epdg/epdg";
    if (wifi)
    {
        mkdir_p("/var/dca/sources/ims/services/carrier_config/epdg", 0755);
        log_msg("[BBE] WIFI_CALLING: on");
    }
    if (wifi || access(epdg_dca, F_OK) == 0)
        write_file(epdg_dca, wifi ? epdg_cfg : "@epdg\nEnabled:b:false\n", 0644);

    /* ims_rrm publishes WiFiCalling_enabled, which the rove manager needs before it brings up the
       Wi-Fi side, only with the WFC profile (bit 0x10000000, ImsProfile 0x10000004) or a WFC block
       "swooped" from the ims object; the user setting alone never turned it on (FUN_0009c444,
       file 0x8c444). With WFC in IMS_profilesV2 it read 1 on the Passport (2026-12-06), as on stock
       T-Mobile (450). The profile also makes ims_rrm read the ims/wfc object, whose SIP_TLS and SRTP
       default to on (FUN_0011d772): T-Mobile's Wi-Fi calling, SIP over TLS without an ePDG. Over
       an ePDG tunnel SIP and RTP stay plain, so both are written off. */
    const char *wfc_dca = "/var/dca/sources/ims/services/carrier_config/ims/wfc";
    if (wifi)
        write_file(wfc_dca, "@wfc\nSIP_TLS:b:false\nSRTP:b:false\n", 0644);
    else
        unlink(wfc_dca);

    /* REGISTER is about 1900 bytes. Some network routes drop it as fragmented UDP, so
       large messages go over TCP. A data/sip-udp file keeps everything on UDP, to test
       networks whose own requests don't arrive over TCP (Mobily, IPv6).
       ponytail: a manual switch; make it per network if UDP proves out. */
    char flag[512];
    char cfg[1024];
    snprintf(flag, sizeof(flag), "%s/sip-udp", g_data_path);
    int udp = access(flag, F_OK) == 0;
    /* An explicit limit, since a key left out may keep its old value in PPS. */
    snprintf(cfg, sizeof(cfg), "%sUDP_max_size:n:%d\n", ims_cfg, udp ? 10000 : 1300);
    if (udp)
        log_msg("[BBE] SIP_TRANSPORT: UDP");
    write_file("/var/dca/sources/ims/services/carrier_config/ims/ims", cfg, 0644);

    /* ims_rrm sends an SMS over IMS only when sms_over_ip_indication is true: without it its SMS
       domain stays CS, it refuses the send (ImsApiSms.cpp "domain 1") and the SMS goes out over
       the CS network, which a network with no 2G or 3G core doesn't have. Stock sets the key for
       the carriers that do SMS over IMS. A data/sms-over-ims file turns it on; incoming SMS over
       IMS needs nothing. Written both ways, since a key left out may keep its old value in PPS. */
    snprintf(flag, sizeof(flag), "%s/sms-over-ims", g_data_path);
    int sms_over_ims = access(flag, F_OK) == 0;
    if (sms_over_ims)
        log_msg("[BBE] SMS_OVER_IMS: on");

    const char *sources[] = {"ims", "ims_defaults", "omadm", "test"};
    char cellular_cfg[256];
    snprintf(cellular_cfg, sizeof(cellular_cfg),
             "@cellular_protocol_configuration\n"
             "voice_domain_preference_EUTRAN:n:3\n"
             "ue_usage_setting::voice_centric\n"
             "wcdma_to_lte_ps_ho_support:b:false\n"
             "sms_over_ip_indication:b:%s\n",
             sms_over_ims ? "true" : "false");

    char path[512];
    for (size_t i = 0; i < sizeof(sources) / sizeof(sources[0]); i++)
    {
        snprintf(path, sizeof(path), "/var/dca/sources/%s/services/carrier_config/radio_common", sources[i]);
        mkdir_p(path, 0755);

        snprintf(path, sizeof(path), "/var/dca/sources/%s/services/carrier_config/radio_common/cellular_protocol_configuration", sources[i]);
        write_file(path, cellular_cfg, 0644);
    }

    mkdir_p("/var/dca/sources/test/services/carrier_config/radio_qct", 0755);
    write_file("/var/dca/sources/test/services/carrier_config/radio_qct/ims", "@ims\nIMS_platform::common\n", 0644);
}

/* Writing /var/dca/sources does nothing until dca copies it into /pps, where ims_rrm reads it. */
int push_dca_configs(void)
{
    char log_file[512];
    snprintf(log_file, sizeof(log_file), "%s/dca-enable.log", RUN_PATH);
    char *dca_args[] = {"dca", "-s", "-a", "/pps", NULL};
    return run_cmd_spawn(dca_args, log_file);
}
