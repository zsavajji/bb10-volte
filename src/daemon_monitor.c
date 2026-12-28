#include "daemon_monitor.h"
#include "platform_paths.h"
#include "daemon_idle.h"
#include "daemon_indicator.h"
#include "daemon_handover_flag.h"
#include "daemon_ims_unload.h"
#include "ims_status.h"
#include "platform_clock.h"
#include "platform_lifecycle.h"
#include "carrier_publish.h"
#include "ims_stats.h"
#include "ims_service.h"
#include "ims_registration.h"
#include "ims_watchdog.h"
#include "ims_routes.h"
#include "ims_snapshot.h"
#include "wifi_epdg_login.h"
#include "data_dns.h"
#include "data_reattach.h"
#include "radio_gps.h"
#include "radio_state.h"
#include "wifi_calling.h"
#include "platform_pps.h"
#include "sim_identity.h"
#include "ims_voice_flag.h"
#include "switches.h"
#include "app_requests.h"
#include "dial_state.h"
#include "platform_log.h"
#include "platform_proc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>

enum
{
    FD_RADIO = 0,
    FD_UICC,
    FD_DATA,
    FD_PHONE,
    FD_NET,
    FD_COUNT
};

#define CARRIER_DB_RETRY_SEC 300 /* between automatic downloads while the carrier list is missing */

#define QUIET_SEC 60 /* without any event before the passes slow down: routes, DNS and retries follow a change */

static pthread_t g_lte_thread;

/* Whether the periodic checks can wait DAEMON_IDLE_MS. Not with Wi-Fi calling: a tunnel comes and goes without a PPS
   change here. Not in a call or while a text is being sent: ims_watchdog.c has to catch a stuck one in time. Not while
   ims_rrm is dead: the health check needs two passes to start it again. */
static int can_idle(time_t quiet_since)
{
    return monotonic_sec() - quiet_since >= QUIET_SEC && !g_wifi_calling && !dial_call_active() && !ims_watchdog_sms_pending() &&
           (!radio_state_ready(&g_radio_state) || dial_state_voice_off() || find_pid_by_name("ims_rrm", 0) > 0);
}

static void *detailed_pps_monitor_thread(void *arg)
{
    (void)arg;
    struct pollfd pfds[FD_COUNT + DAEMON_IDLE_FDS];
    const char *paths[FD_COUNT] = {PPS_RADIO_PATH, PPS_UICC_PATH, PPS_DATA_PATH,
                                   "/pps/services/phone/public/status?delta", NET_STATUS_PATH};
    int fd_count = g_wifi_calling ? FD_COUNT : FD_NET;

    for (int i = 0; i < fd_count; i++)
    {
        pfds[i].fd = open(paths[i], O_RDONLY | O_NONBLOCK);
        pfds[i].events = POLLIN | POLLPRI;
        /* The loop runs without it (poll() skips fd -1) and opens it again each pass. */
        if (pfds[i].fd < 0)
            log_msg("[BBE] PPS_OPEN_FAILED: %s", paths[i]);
    }
    int poll_failed = 0;
    time_t quiet_since = monotonic_sec();

    g_radio_state = radio_state_read();
    int was_ready = radio_state_ready(&g_radio_state) && ims_status_registered();

    /* No drop will be recorded for this outage, so time recovery from here. */
    if (!was_ready)
        clock_gettime(CLOCK_MONOTONIC, &g_stats.drop_time);

    LOG_VERBOSE("Detailed PPS monitor started. Initial state -> LTE:%d, SIM:%d, Data:%d, Wi-Fi:%d",
                g_radio_state.lte_ok, g_radio_state.sim_ok, g_radio_state.data_ok, g_radio_state.wifi_ok);

    g_force_ims_voice = switch_on(SWITCH_FORCE_IMS_VOICE, 0);

    int last_ready = was_ready;

    while (g_lte_monitor_running)
    {
        if (g_reset_stats_requested)
        {
            g_reset_stats_requested = 0;
            ims_stats_reset();
            ims_stats_export_to_file();
        }

        /* Right after a reboot an object may not be published yet: keep trying, a retry costs one open(). */
        for (int i = 0; i < fd_count; i++)
        {
            if (pfds[i].fd >= 0)
                continue;
            pfds[i].fd = open(paths[i], O_RDONLY | O_NONBLOCK);
            if (pfds[i].fd >= 0)
                log_msg("[BBE] PPS_OPENED: %s", paths[i]);
        }

        daemon_ims_unload_check(); /* first: after a SIM removal the rest of a pass can take seconds */
        ims_routes_add_missing();
        ims_snapshot_poll();
        app_requests_poll();
        if (g_restart_requested)
            break;

        /* The list is fetched once at start. If that failed (data off, no APN yet), nothing else asks
           again, and without it the SIM gets no profile and IMS never registers. A reinstall deletes the list, and
           Wi-Fi with mobile data off is a common setup, so Wi-Fi as the default interface counts too. */
        /* ponytail: the download blocks this thread for up to ~20 s offline, every 5 minutes; move it to its own thread if that matters. */
        static time_t last_db_try = 0;
        time_t now = time(NULL);
        if (!carrier_publish_list_present() && radio_state_ready(&g_radio_state) &&
            (pps_attr_contains(PPS_DATA_PATH, "data_service_mode", "ON") ||
             pps_attr_contains(NET_STATUS_PATH, "default_interface", "bcm")) &&
            (last_db_try == 0 || now - last_db_try >= CARRIER_DB_RETRY_SEC))
        {
            last_db_try = now;
            if (carrier_publish_refresh_list(0) > 0)
            {
                log_msg("[BBE] CARRIER_DB_RETRY: downloaded, restarting");
                lifecycle_request_restart();
                break;
            }
        }

        ims_voice_flag_sync(1);
        ims_registration_check_health(&was_ready);
        wifi_epdg_login_check(ims_routes_tunnel_up());
        daemon_handover_flag_check();
        ims_watchdog_check();
        ims_watchdog_check_sms();
        data_dns_check();
        data_reattach_check();
        radio_gps_check();

        /* PPS changes wake this at once; the timeout only drives the periodic checks.
           Poll each second only while waiting for IMS, so STATS_OK times recovery. The
           timeout also bounds how long stop_lte_monitor() waits, except for the long one, which it ends. */
        int timeout_ms = (!was_ready && radio_state_ready(&g_radio_state) && !dial_state_voice_off())
                             ? 1000 : 5000;
        if (was_ready != last_ready)
        {
            last_ready = was_ready;
            quiet_since = monotonic_sec();
        }
        int idle_fds = can_idle(quiet_since) ? daemon_idle_open(&pfds[fd_count]) : 0;
        if (idle_fds)
            timeout_ms = DAEMON_IDLE_MS;
        int poll_res = poll(pfds, fd_count + idle_fds, timeout_ms);
        int poll_errno = errno;
        daemon_idle_close(&pfds[fd_count], idle_fds);

        if (poll_res < 0)
        {
            /* The thread keeps running: the periodic checks matter more than the PPS wake-ups. */
            if (poll_errno != EINTR)
            {
                if (!poll_failed)
                    log_msg("[BBE] POLL_FAILED: %s", strerror(poll_errno));
                poll_failed = 1;
                sleep(1);
            }
            continue;
        }
        poll_failed = 0;
        if (poll_res == 0)
            continue;
        quiet_since = monotonic_sec();

        for (int i = 0; i < fd_count; i++)
        {
            if (pfds[i].fd < 0)
                continue;
            if (pfds[i].revents & (POLLIN | POLLPRI))
            {
                char buf[1024];
                ssize_t bytes = read(pfds[i].fd, buf, sizeof(buf) - 1);
                if (i == FD_PHONE)
                {
                    buf[bytes > 0 ? bytes : 0] = '\0';
                    ims_snapshot_phone(buf);
                    app_requests_phone_changed();
                }
            }
            /* Closed here, opened again on the next pass. */
            if (pfds[i].revents & (POLLHUP | POLLERR | POLLNVAL))
            {
                close(pfds[i].fd);
                pfds[i].fd = -1;
            }
        }

        radio_state_t new_state = radio_state_read();

        /* Another carrier's SIM needs the whole startup path: its XML, the reload and a new ims_rrm. */
        if (new_state.sim_ok && sim_identity_changed())
        {
            lifecycle_request_restart();
            break;
        }

        if (new_state.lte_ok != g_radio_state.lte_ok ||
            new_state.wifi_ok != g_radio_state.wifi_ok ||
            new_state.sim_ok != g_radio_state.sim_ok ||
            new_state.data_ok != g_radio_state.data_ok)
        {
            radio_state_log_transition(g_radio_state, new_state);

            int is_ready = radio_state_ready(&new_state);

            if (was_ready && !is_ready)
            {
                ims_stats_on_drop();
                /* A network drop leaves ims_rrm running: it registers again by itself, and
                   ims_registration_check_health() restarts it if needed. Stopping it drops its IPsec keys
                   first, so its FIN goes out in cleartext and unanswered, and that socket blocks the next
                   REGISTER from the same address for up to about 2 minutes. */
                if (!new_state.sim_ok || !new_state.data_ok)
                    ims_service_stop();
                was_ready = 0;
            }
            else if (!was_ready && is_ready && find_pid_by_name("ims_rrm", 0) <= 0 &&
                     !dial_state_voice_off())
            {
                log_msg("[BBE] RESTORED: STARTING_RECONNECT");

                if (ims_registration_reconnect())
                {
                    ims_stats_on_success();
                    was_ready = 1;
                }
                else
                {
                    ims_stats_on_failure();
                    was_ready = 0;
                }
            }

            g_radio_state = new_state;
        }
    }

    ims_voice_flag_sync(0);

    for (int i = 0; i < fd_count; i++)
    {
        if (pfds[i].fd >= 0)
            close(pfds[i].fd);
    }

    return NULL;
}

void daemon_monitor_start(void)
{
    if (!g_lte_monitor_running)
    {
        g_lte_monitor_running = 1;
        lifecycle_start_worker(&g_lte_thread, detailed_pps_monitor_thread);
    }
}

static void stop_lte_monitor(void)
{
    if (g_lte_monitor_running)
    {
        g_lte_monitor_running = 0;
        lifecycle_wake_workers();
        pthread_join(g_lte_thread, NULL);
    }
}

/* Main thread only: joins the worker threads. */
void daemon_monitor_exit_if_stopped(void)
{
    if (g_stop_requested)
    {
        daemon_log_stop_sender();
        stop_lte_monitor();
        daemon_indicator_stop();
        exit(0);
    }
}

/* with_berry: the berry thread ending (a second daemon holds its lock) also ends the daemon.
   The VoLTE-off start runs without it. */
int daemon_monitor_run_until_stopped(int with_berry)
{
    /* A stop signal interrupts sleep(), since only this thread takes it. */
    /* ponytail: a signal landing between the check and sleep() waits out the 60 s; use sigsuspend() with the signal blocked if that matters. */
    while ((g_daemon_indicator_running || !with_berry) && !g_stop_requested && !g_restart_requested)
    {
        sleep(60);
    }

    if (g_stop_requested)
        daemon_log_stop_sender();
    stop_lte_monitor();
    daemon_indicator_stop();

    if (g_restart_requested && !g_stop_requested)
    {
        /* Same process and pid. The startup path then rebuilds and reloads the XML and restarts ims_rrm,
           as a reboot would. */
        char self[600];
        snprintf(self, sizeof(self), "%s/ims_manager", g_init_path);
        char *args[] = {self, "-a", "enable", "-r", NULL};
        log_msg("[BBE] RESTARTING: startup path again (new SIM, new carrier list or settings app)");
        execv(self, args);
        log_msg("[BBE] RESTART_FAILED: %d", errno);
    }
    return 0;
}
