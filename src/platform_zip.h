#ifndef PLATFORM_ZIP_H
#define PLATFORM_ZIP_H

#include <stddef.h>

/* Writes every regular file in dir into a deflated .zip at zip_path: the phone has no reliable
 * zip binary. Returns 0 on success, -1 on any error. zip_path is replaced atomically. */
int zip_directory(const char *dir, const char *zip_path);

#endif /* PLATFORM_ZIP_H */
