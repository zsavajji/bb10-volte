#include "wifi_calling.h"
#include "switches.h"
#include "platform_paths.h"
#include "platform_log.h"
#include "platform_file.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <stdbool.h>

int g_wifi_calling = 0;

bool wifi_calling_offered(int carrier_id)
{
    char path[512];

    snprintf(path, sizeof(path), "%s/epdg-%d", g_data_path, carrier_id);
    return carrier_id > 0 && access(path, F_OK) == 0;
}

bool wifi_calling_write_dca(int carrier_id)
{
    /* The data/epdg-<id> file is the @epdg object for ims_rrm's rove manager: Enabled:b:true moves IMS onto
       the ePDG tunnel over Wi-Fi, and RoveIn_Restriction::none is needed with it (a missing key means video
       profiles only). The carrier file says a gateway exists; the data/wifi-calling switch says the user wants it. */
    char epdg_path[600], epdg_cfg[512] = "";
    snprintf(epdg_path, sizeof(epdg_path), "%s/epdg-%d", g_data_path, carrier_id);
    int wifi = carrier_id > 0 && read_file(epdg_path, epdg_cfg, sizeof(epdg_cfg)) > 0 &&
               strncmp(epdg_cfg, "@epdg\n", 6) == 0 && switch_on(SWITCH_WIFI_CALLING, 0);
    g_wifi_calling = wifi;

    /* Written with its off value once it exists: a key left out may keep its old value in PPS. */
    const char *epdg_dca = "/var/dca/sources/ims/services/carrier_config/epdg/epdg";
    if (wifi)
    {
        mkdir_p("/var/dca/sources/ims/services/carrier_config/epdg", 0755);
        log_msg("[BBE] WIFI_CALLING: on");
    }
    if (wifi || access(epdg_dca, F_OK) == 0)
        write_file(epdg_dca, wifi ? epdg_cfg : "@epdg\nEnabled:b:false\n", 0644);

    /* The rove manager needs WiFiCalling_enabled, which ims_rrm publishes only with the WFC profile. That
       profile makes it read the ims/wfc object, whose SIP_TLS and SRTP default to on; over an ePDG tunnel
       SIP and RTP stay plain, so both are written off. */
    const char *wfc_dca = "/var/dca/sources/ims/services/carrier_config/ims/wfc";
    if (wifi)
        write_file(wfc_dca, "@wfc\nSIP_TLS:b:false\nSRTP:b:false\n", 0644);
    else
        unlink(wfc_dca);

    return wifi;
}
