#include "platform_file.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <limits.h>
#include <sys/stat.h>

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

int write_all(int fd, const void *buf, size_t len)
{
    const char *p = buf;

    while (len > 0)
    {
        ssize_t n = write(fd, p, len);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return -1;
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

int write_file(const char *path, const char *content, mode_t mode)
{
    if (!path || !content)
        return -1;

    mode_t open_mode = (mode != 0) ? mode : 0644;
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, open_mode);
    if (fd < 0)
        return -1;

    int rc = write_all(fd, content, strlen(content));
    close(fd);
    return rc;
}

/* For folders other apps can write: the temp file is created fresh (O_EXCL), and rename() replaces
   the name itself, never a link it points to. */
int write_file_replace(const char *path, const char *content, mode_t mode)
{
    char tmp[PATH_MAX];
    int fd;

    if (!path || !content || snprintf(tmp, sizeof(tmp), "%s.tmp", path) >= (int)sizeof(tmp))
        return -1;
    unlink(tmp);
    fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, mode ? mode : 0644);
    if (fd < 0)
        return -1;
    if (write_all(fd, content, strlen(content)) != 0)
    {
        close(fd);
        unlink(tmp);
        return -1;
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

    int rc = write_all(fd, content, strlen(content));
    close(fd);
    return rc;
}

int mkdir_p(const char *path, mode_t mode)
{
    if (!path || *path == '\0')
        return -1;

    char tmp[PATH_MAX];
    int len = snprintf(tmp, sizeof(tmp), "%s", path);
    if (len < 0 || (size_t)len >= sizeof(tmp))
        return -1;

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

int list_file_find(const char *path, const char *key, char *out, size_t len)
{
    char line[256];
    int found = 0;
    FILE *f;

    if (!key || !*key || len == 0 || !(f = fopen(path, "r")))
        return 0;
    while (found != 1 && fgets(line, sizeof(line), f))
    {
        size_t n = strlen(line);
        char *text;

        if (n > 0 && line[n - 1] != '\n' && !feof(f))
        {
            /* Longer than the buffer: skipped, and its tail is not a line of its own. */
            while (fgets(line, sizeof(line), f) && !strchr(line, '\n'))
                ;
            continue;
        }
        if (n > 0 && line[n - 1] == '\n')
            line[--n] = '\0';
        if (n > 0 && line[n - 1] == '\r')
            line[--n] = '\0';
        text = strchr(line, ' ');
        if (line[0] == '#' || !text)
            continue;
        *text++ = '\0';
        if (strlen(text) >= len || (strcmp(line, key) != 0 && (found || strcmp(line, "*") != 0)))
            continue;
        memcpy(out, text, strlen(text) + 1);
        found = strcmp(line, key) == 0 ? 1 : 2;
    }
    fclose(f);
    return found;
}
