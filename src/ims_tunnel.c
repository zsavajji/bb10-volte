#include "ims_tunnel.h"
#include "ims_routes.h"
#include "platform_paths.h"
#include "platform_file.h"
#include "platform_log.h"

#include <stdio.h>
#include <unistd.h>

#define WIFI_CONTROL_PATH "/pps/services/wifi/control"
#define TUNNEL_CLOSE_SEC 10

/* ims_rrm hosts the rove manager. Killed with the tunnel up, it never tells the modem that Wi-Fi access ended, and
   every LTE ims PDN can then be refused with ESM #54 until a reboot (Koodo, Spark). With Wi-Fi turned off the rove
   manager ends the access itself: seen 0.6 to 0.9 s later, always before the ipsec interface went (4 of 4). */

static int g_wifi_off; /* in case the marker file could not be written */

static const char *marker_path(void)
{
    static char path[600];
    snprintf(path, sizeof(path), "%s/wifi-off", g_data_path); /* not in /var/tmp: a reboot keeps Wi-Fi off */
    return path;
}

static void wifi_power(const char *state)
{
    char cmd[64];
    snprintf(cmd, sizeof(cmd), "msg::wifi_power\nid::volte\ndat::%s\n", state);
    append_file(WIFI_CONTROL_PATH, cmd);
}

void ims_tunnel_close(void)
{
    if (!ims_routes_tunnel_up())
        return;

    g_wifi_off = 1;
    write_file(marker_path(), "", 0644);
    wifi_power("off");

    int left = TUNNEL_CLOSE_SEC * 10;
    for (; left > 0 && ims_routes_tunnel_up(); left--)
        usleep(100000);
    if (left > 0)
        sleep(1); /* for the modem to take the message in */
    log_msg(left > 0 ? "[BBE] WIFI_TUNNEL: closed, Wi-Fi is off for a moment"
                     : "[BBE] WIFI_TUNNEL: still up after %d s, going on", TUNNEL_CLOSE_SEC);
}

void ims_tunnel_restore_wifi(void)
{
    if (!g_wifi_off && access(marker_path(), F_OK) != 0)
        return;
    wifi_power("on");
    g_wifi_off = 0;
    unlink(marker_path());
    log_msg("[BBE] WIFI_TUNNEL: Wi-Fi back on");
}
