#include "platform_patch.h"
#include "platform_log.h"
#include "platform_proc.h"
#include "platform_file.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* A site may already hold its patched bytes (another addon may have copied our file).
   Any other bytes mean another build: nothing is changed. */
int platform_patch_apply(const patch_t *t, size_t count, unsigned char *buf, size_t len, unsigned wanted)
{
    int changed = 0;
    size_t i;

    for (i = 0; i < count; i++)
    {
        if (t[i].off + t[i].len > len ||
            (memcmp(buf + t[i].off, t[i].from, t[i].len) != 0 && memcmp(buf + t[i].off, t[i].to, t[i].len) != 0))
            return -1;
    }

    for (i = 0; i < count; i++)
    {
        int want_to = t[i].use == PATCH_ALWAYS || ((wanted >> t[i].use) & 1u);
        const unsigned char *target = want_to ? t[i].to : t[i].from;
        const unsigned char *other = want_to ? t[i].from : t[i].to;

        if (memcmp(buf + t[i].off, target, t[i].len) != 0 && memcmp(buf + t[i].off, other, t[i].len) == 0)
        {
            memcpy(buf + t[i].off, target, t[i].len);
            changed = 1;
        }
    }

    return changed;
}

/* The whole file in memory, or NULL unless it is exactly size bytes. */
unsigned char *platform_patch_read(const char *path, size_t size)
{
    unsigned char *buf = malloc(size + 1);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    size_t len = 0;
    ssize_t n = 0;

    if (!buf || fd < 0)
    {
        free(buf);
        if (fd >= 0)
            close(fd);
        return NULL;
    }

    /* One byte more than expected, so a longer file shows up as a size mismatch. */
    while (len <= size)
    {
        n = read(fd, buf + len, size + 1 - len);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        len += n;
    }
    close(fd);

    if (n < 0 || len != size)
    {
        free(buf);
        return NULL;
    }
    return buf;
}

/* Writes <dst>.tmp, then renames it over dst, so dst is never half written. */
int platform_patch_write(const char *dst, const unsigned char *buf, size_t len)
{
    char tmp[PATH_BUF];
    int ok;
    int fd;

    if (snprintf(tmp, sizeof(tmp), "%s.tmp", dst) >= (int)sizeof(tmp))
        return -1;

    fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0755);
    if (fd < 0)
        return -1;

    ok = write_all(fd, buf, len) == 0;
    ok = (close(fd) == 0 && ok && rename(tmp, dst) == 0);
    if (!ok)
        unlink(tmp);
    return ok ? 0 : -1;
}

/* Trusts a file written at runtime, so it can be executed or loaded. Trust is per inode until reboot. 0 on success. */
int platform_patch_trust(const char *path)
{
    char trust[PATH_BUF + 1];
    char *argv[] = {"/proc/boot/pathtrust", trust, NULL};

    snprintf(trust, sizeof(trust), "!%s", path);
    return run_cmd_spawn(argv, NULL);
}

/* Writes dst as src patched with wanted (as in platform_patch_apply) and trusts it. Runtime-written files cannot run
   untrusted, and trust is per inode until reboot, so this runs before each use. Returns 1 when dst is in place, 0 after
   logging the failure under tag. */
int platform_patch_trusted_copy(const char *src, size_t size, const patch_t *t, size_t n, unsigned wanted, const char *dst,
                                const char *tag)
{
    unsigned char *buf = platform_patch_read(src, size);
    int rc = buf ? platform_patch_apply(t, n, buf, size, wanted) : -1;

    if (rc < 0 || platform_patch_write(dst, buf, size) != 0)
    {
        free(buf);
        log_msg("[BBE] %s: %s", tag, rc < 0 ? "unknown build" : "write failed");
        return 0;
    }
    free(buf);

    if (platform_patch_trust(dst) != 0)
    {
        log_msg("[BBE] %s: trust failed", tag);
        return 0;
    }
    return 1;
}
