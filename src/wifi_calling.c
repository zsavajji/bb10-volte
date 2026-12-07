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
    /* Wi-Fi calling, experimental. A data/epdg-<id> file is the @epdg object that ims_rrm's rove
       manager reads: Enabled:b:true lets it move IMS onto the carrier's ePDG tunnel over Wi-Fi, and
       RoveIn_Restriction::none is needed with it, since a missing key means ir94_only (video
       profiles only). IMS must also list WIFI as a network. The tunnel's settings are the
       <EPDGConfiguration> of the ims service in the carrier profile. The carrier file says the
       carrier has a gateway; the data/wifi-calling switch (off by default, flipped in the app)
       says the user wants it. */
    char epdg_path[600], epdg_cfg[512] = "";
    snprintf(epdg_path, sizeof(epdg_path), "%s/epdg-%d", g_data_path, carrier_id);
    int wifi = carrier_id > 0 && read_file(epdg_path, epdg_cfg, sizeof(epdg_cfg)) > 0 &&
               strncmp(epdg_cfg, "@epdg\n", 6) == 0 && switch_on(SWITCH_WIFI_CALLING, 0);
    g_wifi_calling = wifi;

    /* Written with its off value once it exists, since a key left out may keep its old value in PPS. */
    const char *epdg_dca = "/var/dca/sources/ims/services/carrier_config/epdg/epdg";
    if (wifi)
    {
        mkdir_p("/var/dca/sources/ims/services/carrier_config/epdg", 0755);
        log_msg("[BBE] WIFI_CALLING: on");
    }
    if (wifi || access(epdg_dca, F_OK) == 0)
        write_file(epdg_dca, wifi ? epdg_cfg : "@epdg\nEnabled:b:false\n", 0644);

    /* ims_rrm publishes WiFiCalling_enabled, which the rove manager needs before it brings up the
       Wi-Fi side, only with the WFC profile (bit 0x10000000, ImsProfile 0x10000004) or a WFC block
       "swooped" from the ims object; the user setting alone never turned it on (FUN_0009c444,
       file 0x8c444). With WFC in IMS_profilesV2 it read 1 on the Passport (2026-12-06), as on stock
       T-Mobile (450). The profile also makes ims_rrm read the ims/wfc object, whose SIP_TLS and SRTP
       default to on (FUN_0011d772): T-Mobile's Wi-Fi calling, SIP over TLS without an ePDG. Over
       an ePDG tunnel SIP and RTP stay plain, so both are written off. */
    const char *wfc_dca = "/var/dca/sources/ims/services/carrier_config/ims/wfc";
    if (wifi)
        write_file(wfc_dca, "@wfc\nSIP_TLS:b:false\nSRTP:b:false\n", 0644);
    else
        unlink(wfc_dca);

    return wifi;
}
