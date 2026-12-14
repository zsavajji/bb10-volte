#include "app_debug_report.h"
#include "app_status.h"
#include "platform_zip.h"
#include "platform_proc.h"
#include "platform_paths.h"
#include "platform_file.h"

#include <stdio.h>
#include <time.h>

#define DEBUG_OUT "/var/tmp/volte-debug-bundle"

void app_debug_report_run(void)
{
    char zip[512];
    char name[64];
    char cmd[1024];
    char date[16]; /* with the time: same-day bundles get different names, so an older one is not sent by mistake */
    time_t now = time(NULL);
    struct tm tm_buf;
    struct tm *tm = localtime_r(&now, &tm_buf);
    int rc;

    if (tm)
        strftime(date, sizeof(date), "%Y%m%d-%H%M", tm);
    else
        snprintf(date, sizeof(date), "00000000-0000");
    snprintf(name, sizeof(name), "volte-debug-%s.zip", date);
    snprintf(zip, sizeof(zip), "%s/%s", DOCS_DIR, name);

    app_status_set_debug("running", "");
    app_status_write("applying", "Collecting debug log...");

    char *rm_argv[] = {"rm", "-rf", DEBUG_OUT, NULL};
    run_cmd_spawn(rm_argv, NULL);
    mkdir_p(DEBUG_OUT, 0755);

    snprintf(cmd, sizeof(cmd),
             "PATH=/proc/boot:/bin:/usr/bin:/sbin:/usr/sbin; export PATH; "
             "cat \"%s/volte-debug.sh\" | sh -s \"%s\"", g_data_path, DEBUG_OUT);
    char *sh_argv[] = {"/bin/sh", "-c", cmd, NULL};
    rc = run_cmd_spawn(sh_argv, NULL);
    if (rc == 0)
        rc = zip_directory(DEBUG_OUT, zip);

    if (rc == 0)
    {
        app_status_set_debug("done", name);
        char msg[160];
        snprintf(msg, sizeof(msg), "Debug log saved: %s", name);
        app_status_write("idle", msg);
        run_cmd_spawn(rm_argv, NULL);
    }
    else
    {
        app_status_set_debug("error", "");
        app_status_write("error", "Debug log failed");
    }
}
