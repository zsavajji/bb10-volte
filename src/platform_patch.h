#ifndef PLATFORM_PATCH_H
#define PLATFORM_PATCH_H

#include <stddef.h>

#define PATH_BUF (512 + 16)

/* Use value that marks a site as always applied. Other values are bit numbers tested in wanted. */
#define PATCH_ALWAYS 0

typedef struct
{
    size_t off;
    size_t len; /* bytes at off, at most 16 */
    unsigned char from[16];
    unsigned char to[16];
    int use;
} patch_t;

/* Applies sites whose use is PATCH_ALWAYS or whose bit is set in wanted, and restores stock bytes at the
   rest. Returns 1 if bytes changed, 0 if not, -1 with no change on an unknown build. */
int platform_patch_apply(const patch_t *t, size_t count, unsigned char *buf, size_t len, unsigned wanted);

/* The whole file in memory, or NULL unless it is exactly size bytes. */
unsigned char *platform_patch_read(const char *path, size_t size);

/* Writes <dst>.tmp, then renames it over dst, so dst is never half written. */
int platform_patch_write(const char *dst, const unsigned char *buf, size_t len);

/* Trusts a file written at runtime, so it can be executed or loaded. Trust is per inode until reboot. 0 on success. */
int platform_patch_trust(const char *path);

/* Writes dst as src patched with wanted (as in platform_patch_apply) and trusts it. Runtime-written files cannot run
   untrusted, and trust is per inode until reboot, so this runs before each use. Returns 1 when dst is in place, 0 after
   logging the failure under tag. */
int platform_patch_trusted_copy(const char *src, size_t size, const patch_t *t, size_t n, unsigned wanted, const char *dst,
                                const char *tag);

#endif /* PLATFORM_PATCH_H */
