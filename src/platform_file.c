#include "platform_file.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <limits.h>
#include <sys/stat.h>

/* Low-level POSIX I/O utilities using O_CLOEXEC */

int read_file(const char *path, char *buf, size_t max_len)
{
    if (!path || !buf || max_len == 0)
        return -1;

    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return -1;

    ssize_t r = read(fd, buf, max_len - 1);
    close(fd);

    if (r <= 0)
        return -1;

    buf[r] = '\0';
    return (int)r;
}

int write_file(const char *path, const char *content, mode_t mode)
{
    if (!path || !content)
        return -1;

    mode_t open_mode = (mode != 0) ? mode : 0644;
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, open_mode);
    if (fd < 0)
        return -1;

    size_t len = strlen(content);
    ssize_t written = 0;

    while ((size_t)written < len)
    {
        ssize_t res = write(fd, content + written, len - written);
        if (res < 0)
        {
            if (errno == EINTR)
                continue;
            close(fd);
            return -1;
        }
        written += res;
    }

    close(fd);
    return 0;
}

/* For folders other apps can write (shared documents): never write through a name they may have
   planted. The temp name is created fresh (O_EXCL fails on any symlink or hard link left there)
   and rename() replaces whatever the final name was, not what it points to. */
int write_file_replace(const char *path, const char *content, mode_t mode)
{
    char tmp[PATH_MAX];
    size_t len, written = 0;
    int fd;

    if (!path || !content || snprintf(tmp, sizeof(tmp), "%s.tmp", path) >= (int)sizeof(tmp))
        return -1;
    unlink(tmp);
    fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, mode ? mode : 0644);
    if (fd < 0)
        return -1;
    len = strlen(content);
    while (written < len)
    {
        ssize_t res = write(fd, content + written, len - written);
        if (res < 0 && errno == EINTR)
            continue;
        if (res < 0)
        {
            close(fd);
            unlink(tmp);
            return -1;
        }
        written += (size_t)res;
    }
    close(fd);
    if (rename(tmp, path) != 0)
    {
        unlink(tmp);
        return -1;
    }
    return 0;
}

int append_file(const char *path, const char *content)
{
    if (!path || !content)
        return -1;

    int fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (fd < 0)
        return -1;

    size_t len = strlen(content);
    ssize_t written = 0;

    while ((size_t)written < len)
    {
        ssize_t res = write(fd, content + written, len - written);
        if (res < 0)
        {
            if (errno == EINTR)
                continue;
            close(fd);
            return -1;
        }
        written += res;
    }

    close(fd);
    return 0;
}

int mkdir_p(const char *path, mode_t mode)
{
    if (!path || *path == '\0')
        return -1;

    char tmp[PATH_MAX];
    int len = snprintf(tmp, sizeof(tmp), "%s", path);
    if (len < 0 || (size_t)len >= sizeof(tmp))
        return -1;

    /* Strip trailing slashes */
    while (len > 1 && tmp[len - 1] == '/')
    {
        tmp[len - 1] = '\0';
        len--;
    }

    for (char *p = tmp + 1; *p; p++)
    {
        if (*p == '/')
        {
            *p = '\0';
            if (mkdir(tmp, mode) != 0 && errno != EEXIST)
                return -1;
            *p = '/';
        }
    }

    if (mkdir(tmp, mode) != 0 && errno != EEXIST)
        return -1;

    return 0;
}

int drop_lines_with(char *text, const char *needle)
{
    char *out = text, *line = text;
    int dropped = 0;
    while (*line)
    {
        char *end = strchr(line, '\n');
        size_t len = end ? (size_t)(end - line + 1) : strlen(line);
        char saved = line[len];
        line[len] = '\0';
        int drop = strstr(line, needle) != NULL;
        line[len] = saved;
        if (drop)
            dropped++;
        else
        {
            memmove(out, line, len);
            out += len;
        }
        line += len;
    }
    *out = '\0';
    return dropped;
}
