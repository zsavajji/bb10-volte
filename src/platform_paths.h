#ifndef PLATFORM_PATHS_H
#define PLATFORM_PATHS_H

#define RUN_PATH "/var/tmp/bb10-volte"

extern char g_init_path[512];
extern char g_data_path[512];

void init_addon_paths(void);

#endif /* PLATFORM_PATHS_H */
