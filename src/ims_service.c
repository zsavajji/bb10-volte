#include "ims_service.h"
#include "wifi_epdg_vpn.h"
#include "ims_ipsec.h"
#include "ims_routes.h"
#include "ims_snapshot.h"
#include "ims_tunnel.h"
#include "ims_patch.h"
#include "platform_paths.h"
#include "platform_lifecycle.h"
#include "carrier_ims_config.h"
#include "sim_identity.h"
#include "platform_proc.h"
#include "platform_log.h"

#include <stdio.h>
#include <unistd.h>
#include <signal.h>
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>

char g_ims_xml_path[256] = {0};

void ims_service_enable_crypto_provider(void)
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

void ims_service_stop(void)
{
    ims_snapshot_before_stop();
    ims_tunnel_close();
    int stopped = slay_by_name_graceful("ims_rrm", 15000);
    /* Nothing asks for a tunnel until the next ims_rrm runs, so Wi-Fi can be back before it, as at a boot. */
    ims_tunnel_restore_wifi();

    if (stopped < 0)
    {
        /* Only reading /proc or malloc can fail here. During the start that ends the enable, as any failed
           step does. Once the monitor runs nothing would start the daemon again, so it starts over in a
           fresh process, whose own stop decides. */
        if (!g_lte_monitor_running)
            bbe_exit_fail("IMS_STOP_FAILED", 1);
        log_msg("[BBE] ERROR: IMS_STOP_FAILED, starting over");
        lifecycle_request_restart();
        return;
    }
    if (stopped > 0)
        sleep(2);
}

void ims_service_start(void)
{
    wifi_epdg_vpn_prepare();
    /* The kernel holds 32 IPsec SAs and a registration needs 4. A vpn_pps restart (just above) and some
       re-registrations leave theirs behind, and once the table is full ims_rrm registers with half its SAs:
       calls then stop arriving over IMS. Nothing uses a transport-mode SA while ims_rrm is stopped. */
    if (find_pid_by_name("ims_rrm", 0) <= 0)
        ims_ipsec_clear();
    /* Before the log below is truncated: it lists the routes the last ims_rrm asked for. */
    ims_routes_clear();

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
    /* The monitor thread blocks the stop signals and starts most ims_rrm processes. */
    spawnattr_unblock_stop_signals(&attr);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSID);

    char *args[] = {
        "on", "-d", (char *)ims_patch_rrm_binary(),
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

void ims_service_allow_provisioning(void)
{
    if (g_ims_xml_path[0] == '\0')
    {
        if (carrier_ims_config_path(g_sim.mcc, g_sim.mnc, g_sim.gid1, g_ims_xml_path, sizeof(g_ims_xml_path)) != 0)
        {
            snprintf(g_ims_xml_path, sizeof(g_ims_xml_path), "/var/ims/carrier/imsconfig_0%s.xml", g_sim.mnc);
        }
    }

    /* Not fatal: the registration and incoming checks decide the outcome. */
    if (carrier_ims_config_allow_provisioning(g_ims_xml_path) != 0)
    {
        log_msg("[BBE] PROVISIONING_FAILED: %s", g_ims_xml_path);
        return;
    }

    LOG_VERBOSE("VoLTE provisioning applied via XML: %s", g_ims_xml_path);
}
