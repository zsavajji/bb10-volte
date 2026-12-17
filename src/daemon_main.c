#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <signal.h>
#include <errno.h>
#include <getopt.h>
#include <fcntl.h>
#include <devctl.h>
#include <spawn.h>
#include <sys/procfs.h>

#include "platform_paths.h"
#include "daemon_indicator.h"
#include "ims_status.h"
#include "platform_lifecycle.h"
#include "carrier_publish.h"
#include "ims_stats.h"
#include "modem_log.h"
#include "daemon_self_test.h"
#include "daemon_ready.h"
#include "daemon_startup.h"
#include "daemon_handover_flag.h"
#include "platform_log.h"
#include "platform_file.h"
#include "platform_proc.h"
#include "radio_power.h"

static void sigusr1_handler(int sig)
{
    (void)sig;
    g_reset_stats_requested = 1;
}

static void sighup_handler(int sig)
{
    (void)sig;
    g_restart_requested = 1;
}

static volatile sig_atomic_t g_stop_signal = 0;
static volatile sig_atomic_t g_stop_sender = 0;
static char g_stop_sender_exe[256];

/* The sender may be a short-lived kill or script, so its name is read here, not when logging. */
static void signal_handler(int sig, siginfo_t *info, void *context)
{
    (void)context;

    if (!g_stop_requested)
    {
        int saved_errno = errno;

        g_stop_signal = sig;
        g_stop_sender = info->si_pid;
        exe_name_signal_safe(info->si_pid, g_stop_sender_exe, sizeof(g_stop_sender_exe));
        errno = saved_errno;
    }
    g_stop_requested = 1;
}

void daemon_log_stop_sender(void)
{
    log_msg("[BBE] STOP_SIGNAL: sig=%d from pid=%d exe=%s", (int)g_stop_signal, (int)g_stop_sender, g_stop_sender_exe);
}

static void print_usage(const char *prog_name)
{
    printf("Usage: %s [options]\n", prog_name);
    printf("Options:\n");
    printf("  -a, --action <check|probe|enable|provision>\n");
    printf("                                      Action to perform (default: check)\n");
    printf("  -r, --refresh                       Force refresh settings during enable\n");
    printf("  -v, --verbose                       Enable verbose logging output\n");
    printf("      --self-test                     Run built-in PPS decoder unit tests\n");
    printf("      --berry-check                   Check current IMS and Berry indicator status\n");
    printf("      --stats                         Print connection statistics\n");
    printf("      --reset-stats                   Reset statistics counters\n");
    printf("  -h, --help                          Show this help message\n");
}

/* A running daemon owns the counters and would overwrite a reset done here. */
static void reset_stats_cli(void)
{
    int daemon_pid = daemon_indicator_pid();
    if (daemon_pid > 0 && kill(daemon_pid, SIGUSR1) == 0)
    {
        printf("[BBE] Statistics reset requested from daemon PID %d.\n", daemon_pid);
        return;
    }

    ims_stats_reset();
    ims_stats_export_to_file();
    printf("[BBE] Statistics reset successfully.\n");
}

/* The system ends every process carrying an app's id when that app exits, and a daemon started
   from an app's installer inherits it. Appid 1 (boot) or our own pid is fine; anything else,
   start over as a new application. Only for the daemon: a one-shot command must keep its caller. */
static void become_own_app(char *argv[])
{
    debug_process_t info;
    int pfd = open("/proc/self/as", O_RDONLY);
    int got = pfd >= 0 && devctl(pfd, DCMD_PROC_INFO, &info, sizeof info, NULL) == EOK;
    if (pfd >= 0)
        close(pfd);
    if (!got || info.appid == 1 || info.appid == (unsigned)getpid())
        return;

    posix_spawnattr_t attr;
    pid_t child;
    if (posix_spawnattr_init(&attr) != 0)
        return;
    int rc = posix_spawnattr_setxflags(&attr, POSIX_SPAWN_NEWAPP | POSIX_SPAWN_SETSID | POSIX_SPAWN_NOZOMBIE);
    if (rc == 0)
        rc = posix_spawn(&child, argv[0], NULL, &attr, argv, environ);
    posix_spawnattr_destroy(&attr);
    if (rc == 0)
        _exit(0);
    log_msg("[BBE] NEWAPP_FAILED: %s", strerror(rc));
}

int main(int argc, char *argv[])
{
    /* Close inherited descriptors: the system ends every process holding them when the starting app
       exits, and ims_rrm would inherit them too. Only stdin, stdout and stderr stay open. */
    for (long fd = 3, max = sysconf(_SC_OPEN_MAX); fd < max; fd++)
        close((int)fd);

    init_slog2_logging("bb10_volte");

    const char *action = "check";
    int force_refresh = 0;

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = signal_handler;
    sa.sa_flags = SA_SIGINFO;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);

    struct sigaction sa_usr1;
    memset(&sa_usr1, 0, sizeof(sa_usr1));
    sa_usr1.sa_handler = sigusr1_handler;
    sigemptyset(&sa_usr1.sa_mask);
    sigaction(SIGUSR1, &sa_usr1, NULL);

    struct sigaction sa_hup;
    memset(&sa_hup, 0, sizeof(sa_hup));
    sa_hup.sa_handler = sighup_handler;
    sigemptyset(&sa_hup.sa_mask);
    sigaction(SIGHUP, &sa_hup, NULL);

    static struct option long_options[] = {
        {"action", required_argument, 0, 'a'},
        {"refresh", no_argument, 0, 'r'},
        {"verbose", no_argument, 0, 'v'},
        {"help", no_argument, 0, 'h'},
        {"self-test", no_argument, 0, 1001},
        {"berry-check", no_argument, 0, 1002},
        {"stats", no_argument, 0, 1003},
        {"reset-stats", no_argument, 0, 1004},
        {"modem-log", no_argument, 0, 1005},
        {"handover-flag-clear", required_argument, 0, 1006},
        {0, 0, 0, 0}};

    int opt;
    int option_index = 0;

    if (argc > 1 && argv[1][0] != '-')
    {
        action = argv[1];
        if (argc > 2 && (strcasecmp(argv[2], "refresh") == 0))
        {
            force_refresh = 1;
        }
    }
    else
    {
        while ((opt = getopt_long(argc, argv, "a:rvh", long_options, &option_index)) != -1)
        {
            switch (opt)
            {
            case 'a':
                action = optarg;
                break;
            case 'r':
                force_refresh = 1;
                break;
            case 'v':
                g_verbose = 1;
                break;
            case 1001:
                return daemon_self_test_ims_status() || daemon_self_test_voice_flag_and_routes();
            case 1002:
                return daemon_indicator_check();
            case 1003:
                ims_stats_print_cli();
                return 0;
            case 1004:
                reset_stats_cli();
                return 0;
            case 1005:
                return modem_log_print_files(argv + optind, argc - optind);
            case 1006:
                return daemon_handover_flag_send(optarg, 0);
            case 'h':
                print_usage(argv[0]);
                return 0;
            default:
                print_usage(argv[0]);
                bbe_exit_fail("INVALID_ARGUMENTS", 1);
            }
        }
    }

    LOG_VERBOSE("Starting application with action='%s', refresh=%d", action, force_refresh);

    init_addon_paths();
    LOG_VERBOSE("Paths initialized: init_path='%s', data_path='%s'", g_init_path, g_data_path);

    setenv("LD_LIBRARY_PATH", "/base/usr/lib:/base/lib:/proc/boot:/base/lib/dll:/base/usr/lib/qt4/lib:/radio/lib:/radio/lib/dll:/radio/usr/lib", 1);
    mkdir_p(RUN_PATH, 0755);

    /* The boot hook starts the daemon with a real group that differs from its effective group. With
       that mix, `on -u` refuses to run vpn_pps and iked as the vpn user, so the real group follows the
       effective one. */
    gid_t real_gid = getgid(), effective_gid = getegid();
    if (real_gid != effective_gid)
        log_msg("[BBE] REAL_GID: %d to %d %s", (int)real_gid, (int)effective_gid,
                setregid(effective_gid, effective_gid) == 0 ? "ok" : "failed");

    if (strcasecmp(action, "check") == 0 || strcasecmp(action, "probe") == 0)
    {
        log_msg("[BBE] COMPATIBLE");
        if (strcasecmp(action, "check") == 0)
        {
            daemon_ready_check();
            log_msg("[BBE] SIM_LTE_OK");
        }
        log_msg("[BBE] %s", ims_status_registered() ? "CONNECTED" : "NOT_CONNECTED");
        log_msg("[BBE] %s", daemon_indicator_pid() > 0 ? "BERRY_RUNNING" : "BERRY_STOPPED");
        log_msg("[BBE] %s", ims_status_incoming_ready() ? "INCOMING_READY" : "INCOMING_NOT_READY");
        return 0;
    }

    if (strcasecmp(action, "provision") == 0)
    {
        return carrier_publish_refresh_list(1) >= 0 ? 0 : 1;
    }

    if (strcasecmp(action, "enable") != 0)
    {
        bbe_exit_fail("ACTION_INVALID", 1);
    }
    become_own_app(argv);
    radio_power_restore();
    return daemon_startup_run(force_refresh);
}
