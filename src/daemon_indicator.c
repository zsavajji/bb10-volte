#include "daemon_indicator.h"
#include "daemon_idle.h"
#include "ims_snapshot.h"
#include "ims_status.h"
#include "platform_paths.h"
#include "platform_lifecycle.h"
#include "platform_pps_decoder.h"
#include "platform_log.h"
#include "platform_file.h"
#include "platform_pps.h"
#include "wifi_calling.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <pthread.h>
#include <poll.h>
#include <sys/pps.h>

#define BERRY_LOCK RUN_PATH "/volte-berry.lock"

static pthread_t g_berry_thread;
volatile sig_atomic_t g_daemon_indicator_running = 0;

int daemon_indicator_icon_state(char *buf)
{
    pps_decoder_t d;
    int state = -1;

    if (pps_decode_init(&d, buf) &&
        pps_decoder_push_object(&d, "dat") == PPS_DECODER_OK &&
        pps_decoder_push_object(&d, "bb_service") == PPS_DECODER_OK)
    {
        if (pps_same_val(&d, "state", "on"))
            state = 1;
        else if (pps_same_val(&d, "state", "off"))
            state = 0;
    }
    pps_decoder_cleanup(&d);
    return state;
}

int daemon_indicator_check(void)
{
    char icon_buf[4096];
    int desired = ims_status_registered();
    int actual = (read_file(PPS_ICON, icon_buf, sizeof(icon_buf)) > 0) ? daemon_indicator_icon_state(icon_buf) : -1;
    printf("[BBE] VoLTE_connected=%d berry_state=%d\n", desired, actual);
    return (desired == actual) ? 0 : 1;
}

static int set_icon(int on)
{
    static const char yes[] = "[n]dat:json:{\"bb_service\":{\"state\":\"on\"}}\n";
    static const char no[] = "[n]dat:json:{\"bb_service\":{\"state\":\"off\"}}\n";
    const char *s = on ? yes : no;
    size_t n = strlen(s);

    int fd = open(PPS_ICON, O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;

    ssize_t result = write(fd, s, n);
    close(fd);
    return result == (ssize_t)n ? 0 : -1;
}

/* The stock wireless_manager shows the Wi-Fi calling icon whenever the feature is allowed, Wi-Fi or not, so it stayed
   white on LTE. White: registered over Wi-Fi. Grey: offered, but not registered over Wi-Fi. Hidden: switched off, or
   the network has no gateway. */
static const char *wifi_icon_wanted(int registered)
{
    if (!g_wifi_calling)
        return "off";
    return registered && pps_attr_contains(PPS_IMS, "default_ran", "WIFI") ? "available" : "unavailable";
}

static void set_wifi_icon(const char *state)
{
    char text[128], now[512];

    snprintf(text, sizeof(text), "dat:json:{\"wifi_calling\":{\"state\":\"%s\"}}\n", state);
    if (read_file(PPS_WIFI_ICON, now, sizeof(now)) > 0 && !strstr(now, text))
        append_file(PPS_WIFI_ICON, text);
}

void daemon_indicator_hide_wifi_calling(void)
{
    set_wifi_icon("off");
}

/* Sets the indicator back to the state BBM/RCP had before the daemon. */
static void restore_bbio(void)
{
    char buf[16384];
    pps_decoder_t d;
    int on = 0;

    if (read_file(PPS_BBIO, buf, sizeof(buf)) > 0)
    {
        if (pps_decode_init(&d, buf))
        {
            on = pps_same_val(&d, "rcp_status", "0x03 connected");
            if (!on && pps_same_val(&d, "rcp_status", "0x04 reconnecting"))
            {
                char icon[4096];
                on = read_file(PPS_ICON, icon, sizeof(icon)) > 0 && daemon_indicator_icon_state(icon) == 1;
            }
        }
        pps_decoder_cleanup(&d);
    }

    if (set_icon(on) != 0)
        log_msg("[BBE] failed to restore BBM indicator");
}

static void *berry_monitor_thread(void *arg)
{
    (void)arg;
    char delta_buf[4096], icon_buf[4096];
    int desired, actual, previous = -1, lockfd, warned = 0;
    struct flock lock;

    lockfd = open(BERRY_LOCK, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (lockfd < 0)
    {
        log_msg("[BBE] indicator lock error");
        g_daemon_indicator_running = 0;
        return NULL;
    }

    memset(&lock, 0, sizeof(lock));
    lock.l_type = F_WRLCK;
    lock.l_whence = SEEK_SET;

    if (fcntl(lockfd, F_SETLK, &lock) < 0)
    {
        log_msg("[BBE] indicator monitor already running in background (lock busy)");
        close(lockfd);
        g_daemon_indicator_running = 0;
        return NULL;
    }

    log_msg("[BBE] VoLTE berry monitor thread started (PPS ?delta mode)");

    while (g_daemon_indicator_running)
    {
        /* Non-blocking: poll() must bound how long daemon_indicator_stop() waits. */
        int pps_fd = open(PPS_IMS "?delta", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (pps_fd < 0)
        {
            if (!warned)
            {
                log_msg("[BBE] waiting for PPS_IMS to become available...");
                warned = 1;
            }
            sleep(1);
            continue;
        }

        warned = 0;
        struct pollfd pfds[1 + DAEMON_IDLE_FDS];
        pfds[0].fd = pps_fd;
        pfds[0].events = POLLIN;

        while (g_daemon_indicator_running)
        {
            ssize_t r = read(pps_fd, delta_buf, sizeof(delta_buf) - 1);
            if (r < 0 && errno != EAGAIN && errno != EINTR)
            {
                log_msg("[BBE] PPS read error (IMS restarted?), reconnecting fd...");
                break;
            }

            desired = ims_status_registered();
            actual = (read_file(PPS_ICON, icon_buf, sizeof(icon_buf)) > 0) ? daemon_indicator_icon_state(icon_buf) : -1;

            if (actual != desired)
            {
                if (set_icon(desired) != 0)
                {
                    log_msg("[BBE] could not update Navigator indicator; retrying");
                    sleep(1);
                    continue;
                }
            }

            set_wifi_icon(wifi_icon_wanted(desired));

            if (previous != desired)
            {
                log_msg("[BBE] %s", desired ? "IMS VoLTE connected: berry on" : "IMS VoLTE disconnected: berry off");
                previous = desired;
                ims_snapshot_registered(desired);
            }

            /* The timeout is for an icon that something else changed. */
            int idle_fds = daemon_idle_open(&pfds[1]);
            int poll_ret = poll(pfds, 1 + idle_fds, idle_fds ? DAEMON_IDLE_MS : 5000);
            int poll_errno = errno;
            daemon_idle_close(&pfds[1], idle_fds);
            if (poll_ret < 0)
            {
                if (poll_errno == EINTR)
                    continue;
                log_msg("[BBE] PPS poll error, reconnecting fd...");
                break;
            }

            if (pfds[0].revents & (POLLHUP | POLLERR | POLLNVAL))
            {
                log_msg("[BBE] PPS connection hung up or invalidated, reconnecting fd...");
                break;
            }
        }

        close(pps_fd);
    }

    restore_bbio();
    daemon_indicator_hide_wifi_calling();
    log_msg("[BBE] berry monitor stopped; indicator returned to BBM/RCP state");
    close(lockfd);
    return NULL;
}

/* Do not call from the daemon: closing this fd would drop its own lock. */
int daemon_indicator_pid(void)
{
    int fd = open(BERRY_LOCK, O_RDWR | O_CLOEXEC);
    if (fd < 0)
        return 0;

    struct flock lock;
    memset(&lock, 0, sizeof(lock));
    lock.l_type = F_WRLCK;
    lock.l_whence = SEEK_SET;

    int pid = (fcntl(fd, F_GETLK, &lock) == 0 && lock.l_type != F_UNLCK) ? (int)lock.l_pid : 0;
    close(fd);
    return pid;
}

void daemon_indicator_start(void)
{
    if (!g_daemon_indicator_running)
    {
        mkdir_p(RUN_PATH, 0755);
        /* Set before the thread exists: main exits as soon as it reads 0. */
        g_daemon_indicator_running = 1;
        if (lifecycle_start_worker(&g_berry_thread, berry_monitor_thread) != 0)
        {
            g_daemon_indicator_running = 0;
            LOG_VERBOSE("Failed to start berry monitor thread");
        }
    }
}

void daemon_indicator_stop(void)
{
    if (g_daemon_indicator_running)
    {
        g_daemon_indicator_running = 0;
        lifecycle_wake_workers();
        pthread_join(g_berry_thread, NULL);
    }
}
