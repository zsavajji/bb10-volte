#ifndef PLATFORM_PATHS_H
#define PLATFORM_PATHS_H

#include <sys/types.h>
#include <sys/stat.h>
#include <stdbool.h>
#include <stddef.h>
#include <pthread.h>

#include "platform_log.h"
#include "platform_file.h"
#include "platform_proc.h"

#define RUN_PATH "/var/tmp/bb10-volte"

extern char g_init_path[512];
extern char g_data_path[512];

/* General utility functions */
void init_addon_paths(void);
int start_worker(pthread_t *thread, void *(*fn)(void *));

#endif /* PLATFORM_PATHS_H */
