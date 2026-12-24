/* The monitor and the indicator each woke every 5 s around the clock. The Classic's screen is off 97% of the time
   (2026-12-22), and then nobody sees the icon or uses the settings app. */
#include "daemon_idle.h"
#include "ims_status.h"
#include "platform_lifecycle.h"

#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifndef PPS_SCREEN
#define PPS_SCREEN "/pps/services/backlight/display0/state"
#endif

/* Opens an object and reads what it holds now, so that poll() only reports later changes. text gets the first read. */
static int open_drained(const char *path, char *text, size_t size)
{
    char rest[1024];
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return -1;
    ssize_t n = read(fd, text, size - 1);
    text[n > 0 ? n : 0] = '\0';
    for (int i = 0; n > 0 && i < 32; i++)
        n = read(fd, rest, sizeof(rest));
    return fd;
}

int daemon_idle_open(struct pollfd *fds)
{
    static const char key[] = "CurrentBrightness:n:";
    char text[1024], ims[1024];

    fds[0].fd = open_drained(PPS_SCREEN "?delta", text, sizeof(text));
    if (fds[0].fd < 0)
        return 0;
    const char *level = strstr(text, key);
    if (!level || strtod(level + strlen(key), NULL) > 0)
    {
        close(fds[0].fd);
        return 0;
    }
    fds[1].fd = open_drained(PPS_IMS "?delta", ims, sizeof(ims));
    fds[2].fd = lifecycle_wake_fd();
    for (int i = 0; i < DAEMON_IDLE_FDS; i++)
    {
        fds[i].events = POLLIN;
        fds[i].revents = 0;
    }
    if (fds[1].fd < 0 || fds[2].fd < 0)
    {
        daemon_idle_close(fds, DAEMON_IDLE_FDS);
        return 0;
    }
    return DAEMON_IDLE_FDS;
}

void daemon_idle_close(struct pollfd *fds, int count)
{
    /* The last one is the shared wake pipe. */
    for (int i = 0; i < count - 1; i++)
        if (fds[i].fd >= 0)
            close(fds[i].fd);
}
