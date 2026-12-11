#include "wifi_calling.h"
#include "wifi_epdg_gateway.h"
#include "switches.h"
#include "sim_identity.h"
#include "platform_paths.h"
#include "platform_log.h"
#include "platform_file.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <stdbool.h>

int g_wifi_calling = 0;

bool wifi_calling_offered(void)
{
    epdg_ip_t ips[EPDG_GW_MAX];
    return wifi_epdg_gateway_load(g_sim.mcc, g_sim.mnc, ips) > 0;
}

bool wifi_calling_decide(bool lookup)
{
    /* A gateway found in DNS for the SIM's network says Wi-Fi calling can work; the data/wifi-calling switch
       says the user wants it. The lookup runs before the profile is applied so it gets fresh addresses. */
    bool gateway = lookup ? wifi_epdg_gateway_refresh(g_sim.mcc, g_sim.mnc) > 0 : wifi_calling_offered();
    g_wifi_calling = gateway && switch_on(SWITCH_WIFI_CALLING, 0);
    if (lookup && g_wifi_calling)
        log_msg("[BBE] WIFI_CALLING: on");
    return g_wifi_calling;
}

void wifi_calling_write_dca(void)
{
    /* The @epdg object is for ims_rrm's rove manager: Enabled:b:true moves IMS onto the ePDG tunnel over
       Wi-Fi, and RoveIn_Restriction::none is needed with it (a missing key means video profiles only). */
    const char *epdg_cfg = "@epdg\nEnabled:b:true\nRoveIn_Restriction::none\n";
    int wifi = g_wifi_calling;

    /* Written with its off value once it exists: a key left out may keep its old value in PPS. */
    const char *epdg_dca = "/var/dca/sources/ims/services/carrier_config/epdg/epdg";
    if (wifi)
        mkdir_p("/var/dca/sources/ims/services/carrier_config/epdg", 0755);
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
}
