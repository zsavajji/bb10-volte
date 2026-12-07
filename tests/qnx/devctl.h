/* Stand-in for QNX's <devctl.h> and the QNX-only spawn flags. Each test defines devctl(). */
#ifndef FAKE_DEVCTL_H
#define FAKE_DEVCTL_H

#include <stddef.h>
#include <stdint.h>
#include <spawn.h>

#ifndef EOK
#define EOK 0
#endif

#define POSIX_SPAWN_NEWAPP 0x100000
#define POSIX_SPAWN_NOZOMBIE 0x200000

extern char **environ;

int devctl(int fd, int dcmd, void *dev_data_ptr, size_t nbytes, int *dev_info_ptr);
int posix_spawnattr_setxflags(posix_spawnattr_t *attr, uint32_t flags);

#endif
