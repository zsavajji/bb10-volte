#include "ims_dca.h"
#include "wifi_calling.h"
#include "carrier_ims_config.h"
#include "carrier_lookup.h"
#include "dial_state.h"
#include "sim_identity.h"
#include "switches.h"
#include "platform_paths.h"
#include "platform_proc.h"
#include "platform_log.h"
#include "platform_file.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <stdbool.h>

void ims_dca_write(void)
{
    mkdir_p("/var/dca/sources/ims/services/carrier_config/ims", 0755);

    int carrier_id = carrier_lookup_id(g_sim.mcc, g_sim.mnc, g_sim.gid1);

    /* The phone's SDP answer copies these lists. Answering a network offer of
       0,2,4,7 (AMR-WB 0,1,2) with only 7 (AMR-WB 2), the stock values, left
       incoming calls with no audio from the phone, and the network ended them
       after about 30 seconds. A carrier may ship data/ir92-<id> to replace it. */
    const char *ir92_default = "@ir92\nUsePreconditions:b:true\nSMS_Format::3GPP\namr_modeset_list::0,2,4,7\namrwb_modeset_list::0,1,2\n";
    char ir92_cfg[512];
    if (carrier_id <= 0 ||
        carrier_load_ir92(g_data_path, carrier_id, ir92_default, ir92_cfg, sizeof(ir92_cfg)) != 0)
        snprintf(ir92_cfg, sizeof(ir92_cfg), "%s", ir92_default);
    write_file(IR92_PATH, ir92_cfg, 0644);

    /* The dial form follows the settings app's mode. IntUrlFmt/NatUrlFmt 0 dials
       tel:<number> (ImsApiPhone, getter at 0x8dff0); 1 dials sip:<number>@<home domain>;
       user=phone. The home domain is the IMSI one unless sip-learned writes
       Home_network_domain_name, which the home-domain patch in ims_patch.c lets win.
       EE and Telekom DE answered the IMSI-domain form with 503 "(1:223)". */
    dial_format_t mode = dial_state_format();
    const char *domain = dial_state_home_domain();

    char dial_cfg[192];
    switch (mode)
    {
    case DIAL_SIP_LEARNED:
        if (domain[0])
        {
            snprintf(dial_cfg, sizeof(dial_cfg),
                     "Home_network_domain_name::%s\nIntUrlFmt:n:1\nNatUrlFmt:n:1\n", domain);
            LOG_VERBOSE("DIAL_MODE: %s, domain %s", dial_format_name(mode), domain);
            break;
        }
        /* No domain yet: the tel: form, as for DIAL_TEL. */
        /* fall through */
    case DIAL_TEL:
        snprintf(dial_cfg, sizeof(dial_cfg), "IntUrlFmt:n:0\nNatUrlFmt:n:0\n");
        LOG_VERBOSE("DIAL_MODE: %s", dial_format_name(DIAL_TEL));
        break;
    case DIAL_SIP_IMSI:
        snprintf(dial_cfg, sizeof(dial_cfg), "IntUrlFmt:n:1\nNatUrlFmt:n:1\n");
        LOG_VERBOSE("DIAL_MODE: %s", dial_format_name(mode));
        break;
    }

    /* A network with no 2G or 3G (data/no-cs-<id>) has nothing to redial on: the CS attempt
       takes the phone off LTE and drops the IMS registration, and the call fails anyway. The
       keys are written with their off values, since a key left out may keep its old value in
       PPS. ims_rrm's startCsfbTimer() starts no timer for a value of 0 or less. */
    int no_cs = switch_on(SWITCH_NO_CS, carrier_id);

    bool wifi = wifi_calling_write_dca(carrier_id);
    /* Wi-Fi first, as stock Verizon lists it: the order sets the rove priorities (LTE 0, WIFI 1
       with "LTE","WIFI"), and with Wi-Fi ranked below LTE ims_rrm ignores the ePDG interface for
       the ims service ("Ignoring RAN up switch", 2.51-28, tunnel and P-CSCF already up). */
    const char *networks = wifi ? "\"WIFI\",\"LTE\"" : "\"LTE\"";

    char ims_cfg[2048];
    snprintf(ims_cfg, sizeof(ims_cfg),
             "@ims\n"
             "IMS_services:json:[{\"service\":\"voice\",\"feature_tag\":\"urn:urn-7:3gpp-service.ims.icsi.mmtel\",\"network\":[%s]}]\n"
             "Mobility_Management_IMS_Voice_Termination:n:1\n"
             "IMS_profilesV2:json:[%s]\n"
             "supported_networks:json:[%s]\n"
             "PCSCF_discoveryV2:json:[\"PCO\"]\n"
             "SDK_Config::3GPP\n"
             "IMS_always_on:b:true\n"
             /* ponytail: HD Voice on for every network; add per-carrier
                handling if one rejects AMR-WB. */
             "AudioConfig:json:{\"HDvoice\":true}\n"
             /* Values from the stock config of a carrier that ships them (BlackBerry's own
                PPS DB). They let ims_rrm hand a VoLTE call the network refuses (SilentRedial)
                or doesn't answer in time (SIP_Timer_CSFB) back to the phone service to redial
                over CS (3G or 2G). Which error codes trigger the redial is not verified yet. */
             "SilentRedial:b:%s\n"
             "SIP_Timer_CSFB:n:%d\n"
             "%s",
             networks, wifi ? "\"IR92\",\"WFC\"" : "\"IR92\"", networks, no_cs ? "false" : "true",
             no_cs ? 0 : 6, dial_cfg);

    /* REGISTER is about 1900 bytes. Some network routes drop it as fragmented UDP, so
       large messages go over TCP. A data/sip-udp file keeps everything on UDP, to test
       networks whose own requests don't arrive over TCP (Mobily, IPv6).
       ponytail: a manual switch; make it per network if UDP proves out. */
    char cfg[1024];
    int udp = switch_on(SWITCH_SIP_UDP, 0);
    /* An explicit limit, since a key left out may keep its old value in PPS. */
    snprintf(cfg, sizeof(cfg), "%sUDP_max_size:n:%d\n", ims_cfg, udp ? 10000 : 1300);
    if (udp)
        log_msg("[BBE] SIP_TRANSPORT: UDP");
    write_file("/var/dca/sources/ims/services/carrier_config/ims/ims", cfg, 0644);

    /* ims_rrm sends an SMS over IMS only when sms_over_ip_indication is true: without it its SMS
       domain stays CS, it refuses the send (ImsApiSms.cpp "domain 1") and the SMS goes out over
       the CS network, which a network with no 2G or 3G core doesn't have. Stock sets the key for
       the carriers that do SMS over IMS. A data/sms-over-ims file turns it on; incoming SMS over
       IMS needs nothing. Written both ways, since a key left out may keep its old value in PPS. */
    int sms_over_ims = switch_on(SWITCH_SMS_OVER_IMS, 0);
    if (sms_over_ims)
        log_msg("[BBE] SMS_OVER_IMS: on");

    const char *sources[] = {"ims", "ims_defaults", "omadm", "test"};
    char cellular_cfg[256];
    snprintf(cellular_cfg, sizeof(cellular_cfg),
             "@cellular_protocol_configuration\n"
             "voice_domain_preference_EUTRAN:n:3\n"
             "ue_usage_setting::voice_centric\n"
             "wcdma_to_lte_ps_ho_support:b:false\n"
             "sms_over_ip_indication:b:%s\n",
             sms_over_ims ? "true" : "false");

    char path[512];
    for (size_t i = 0; i < sizeof(sources) / sizeof(sources[0]); i++)
    {
        snprintf(path, sizeof(path), "/var/dca/sources/%s/services/carrier_config/radio_common", sources[i]);
        mkdir_p(path, 0755);

        snprintf(path, sizeof(path), "/var/dca/sources/%s/services/carrier_config/radio_common/cellular_protocol_configuration", sources[i]);
        write_file(path, cellular_cfg, 0644);
    }

    mkdir_p("/var/dca/sources/test/services/carrier_config/radio_qct", 0755);
    write_file("/var/dca/sources/test/services/carrier_config/radio_qct/ims", "@ims\nIMS_platform::common\n", 0644);
}

/* Writing /var/dca/sources does nothing until dca copies it into /pps, where ims_rrm reads it. */
int ims_dca_push(void)
{
    char log_file[512];
    snprintf(log_file, sizeof(log_file), "%s/dca-enable.log", RUN_PATH);
    char *dca_args[] = {"dca", "-s", "-a", "/pps", NULL};
    return run_cmd_spawn(dca_args, log_file);
}
