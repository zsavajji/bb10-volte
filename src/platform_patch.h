#ifndef PLATFORM_PATCH_H
#define PLATFORM_PATCH_H

#include <stddef.h>

#define PATH_BUF (512 + 16)

/* Use tag of a site that is always applied. Other tags are the caller's own bit numbers in wanted. */
#define PATCH_ALWAYS 0

typedef struct
{
    size_t off;
    size_t len; /* bytes at off, at most 16 */
    unsigned char from[16];
    unsigned char to[16];
    int use;
} patch_t;

/* Applies the sites whose use is PATCH_ALWAYS or has its bit set in wanted, and puts the stock
   bytes back at the others. 1 if bytes changed, 0 if not, -1 and no change on an unknown build. */
int platform_patch_apply(const patch_t *t, size_t count, unsigned char *buf, size_t len, unsigned wanted);

/* The whole file in memory, or NULL unless it is exactly size bytes. */
unsigned char *platform_patch_read(const char *path, size_t size);

/* Writes <dst>.tmp, then renames it over dst, so dst is never half written. */
int platform_patch_write(const char *dst, const unsigned char *buf, size_t len);

/* Writes dst as the patched src (exactly size bytes) and trusts it: runtime-written files can't be
   loaded or run untrusted, and trust holds for an inode until reboot, so this runs before each use.
   0 and a log line under tag when src is another build or a step fails. */
int platform_patch_trusted_copy(const char *src, size_t size, const patch_t *t, size_t n, const char *dst, const char *tag);

#endif /* PLATFORM_PATCH_H */
