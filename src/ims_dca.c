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
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdbool.h>

/* LTE feature bits for the phone models qct_rrm has no default for: with {"default":true} it logs "getFddFgiDefault:
   unsupported hwid" and writes nothing. Stock values for the same hardware, from carrier 1 (AT&T), with the voice bits
   3 and 7 on. qct_rrm (radio 10.3.3, file 0x6221a) writes values given like this without looking at the model. Not
   here, as no stock values with those bits are known: 0x87002a07, 0x8c002a07 and some 0x0400.... to 0x0600.... ones. */
static const struct
{
    unsigned long hwid;
    const char *bits;
} fgi_by_hwid[] = {
    {0x04002e0a, "{\"R8\":[186,252,207,127],\"R9\":[0,0,0,192]}"},
    {0x05002e0a, "{\"R8\":[186,254,207,127],\"R9\":[0,0,0,192]}"},
    {0x86002c0a, "{\"R8\":[222,248,15,126],\"R9\":[0,0,0,16],\"R10\":[0,0,4,0]}"},
    {0x8f00240a, "{\"R8\":[216,248,15,126],\"R9\":[0,0,0,16]}"},
    {0x8f002c0a, "{\"R8\":[186,254,207,127],\"R9\":[0,0,0,192],\"R10\":[0,0,4,0]}"},
    {0x9600240a, "{\"R8\":[186,254,207,127],\"R9\":[0,0,0,192]}"},
    {0x9700240a, "{\"R8\":[154,252,15,127],\"R9\":[0,0,0,192]}"},
    {0x9c00240a, "{\"R8\":[186,254,207,127],\"R9\":[0,0,0,192]}"},
    {0x9d00080a, "{\"R8\":[186,254,79,127],\"R9\":[0,0,0,192],\"R10\":[0,0,4,0]}"},
    {0x9e00080a, "{\"R8\":[218,248,15,126],\"R9\":[0,0,0,16]}"},
    {0xa700240a, "{\"R8\":[218,248,15,126],\"R9\":[0,0,0,16]}"},
    {0xb400240a, "{\"R8\":[222,248,15,126],\"R9\":[0,0,0,16],\"R10\":[0,0,4,0]}"},
};

/* The fdd_fgi_feature_support value for this phone. */
static const char *fgi_value(void)
{
    char info[2048];
    const char *p = NULL;

    if (read_file("/pps/system/nvram/deviceinfo", info, sizeof(info)) > 0)
        p = strstr(info, "\nHardwareID:");
    p = p ? strchr(p + strlen("\nHardwareID:"), ':') : NULL; /* the PPS type, if any, stands before this one */
    unsigned long hwid = p ? strtoul(p + 1, NULL, 16) : 0;
    for (size_t i = 0; hwid && i < sizeof(fgi_by_hwid) / sizeof(fgi_by_hwid[0]); i++)
        if (fgi_by_hwid[i].hwid == hwid)
            return fgi_by_hwid[i].bits;
    return "{\"default\":true}";
}

void ims_dca_write(void)
{
    mkdir_p("/var/dca/sources/ims/services/carrier_config/ims", 0755);

    int carrier_id = carrier_lookup_id(g_sim.mcc, g_sim.mnc, g_sim.gid1);

    /* The SDP answer copies these lists. Answering an offer of 0,2,4,7 with only the stock value 7 left
       incoming calls without audio from the phone. A carrier may ship data/ir92-<id> to replace it. */
    const char *ir92_default = "@ir92\nUsePreconditions:b:true\nSMS_Format::3GPP\namr_modeset_list::0,2,4,7\namrwb_modeset_list::0,1,2\n";
    char ir92_cfg[512];
    if (carrier_id <= 0 ||
        carrier_load_ir92(g_data_path, carrier_id, ir92_default, ir92_cfg, sizeof(ir92_cfg)) != 0)
        snprintf(ir92_cfg, sizeof(ir92_cfg), "%s", ir92_default);
    write_file(IR92_PATH, ir92_cfg, 0644);

    /* The dial form follows the app's mode: 0 dials tel:<number>, 1 dials sip:<number>@<home domain>;user=phone.
       The home domain is the IMSI one unless sip-learned writes Home_network_domain_name. Some networks
       answer the IMSI-domain form with 503. */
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

    /* With no 2G or 3G network (data/no-cs-<id>) there is nothing to redial on: a CS attempt drops the IMS
       registration and the call fails anyway. The keys are written with off values (a key left out may keep
       its old value in PPS); a CSFB timer of 0 or less starts no timer. */
    int no_cs = switch_on(SWITCH_NO_CS, carrier_id);

    wifi_calling_write_dca();
    bool wifi = g_wifi_calling;
    /* Wi-Fi first: the order sets the rove priorities, and with Wi-Fi ranked below LTE ims_rrm ignores the ePDG interface. */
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
             /* ponytail: HD Voice on for every network; add per-carrier handling if one rejects AMR-WB. */
             "AudioConfig:json:{\"HDvoice\":true}\n"
             /* SIP transaction timeout (Timer F). Unset, ims_rrm takes 64 x T1 = 128 s, so a lost or unsendable
                REGISTER (a TCP reset only reports "closed") holds IMS for 2 minutes before ims_rrm retries by itself.
                32 s is the RFC 3261 value and what stock US carriers set. */
             "SIP_Timer_TF:n:32000\n"
             /* Hand a call the network does not answer within SIP_Timer_CSFB seconds back to the phone service to redial over CS
                (on weak LTE: that does not ring by then, see ims_patch.c). A refused call is not redialled. */
             "SilentRedial:b:%s\n"
             "SIP_Timer_CSFB:n:%d\n"
             "%s",
             networks, wifi ? "\"IR92\",\"WFC\"" : "\"IR92\"", networks, no_cs ? "false" : "true",
             no_cs ? 0 : 6, dial_cfg);

    /* A REGISTER is about 1900 bytes and some routes drop it as fragmented UDP, so large messages go over TCP.
       data/sip-udp keeps everything on UDP, for networks that do not deliver TCP requests. */
    /* ponytail: a manual switch; make it per network if UDP proves out. */
    char cfg[1024];
    int udp = switch_on(SWITCH_SIP_UDP, 0);
    /* data/no-sip-instance-<id>: no +sip.instance (the IMEI) in our Contact, a test for a network that refuses calls
       by device. "none" is ims_rrm's value 0 (IMEI 1, IMEISV 2, UUID 3; values are case-sensitive). Left out
       otherwise: the carrier reload rebuilds the object without it (checked on the Classic). */
    int no_instance = switch_on(SWITCH_NO_SIP_INSTANCE, carrier_id);
    /* Explicit limit: a key left out may keep its old value in PPS. */
    snprintf(cfg, sizeof(cfg), "%sUDP_max_size:n:%d\n%s", ims_cfg, udp ? 10000 : 1300,
             no_instance ? "SIP_instance::none\n" : "");
    if (udp)
        log_msg("[BBE] SIP_TRANSPORT: UDP");
    if (no_instance)
        log_msg("[BBE] SIP_INSTANCE: none for carrier %d", carrier_id);
    write_file("/var/dca/sources/ims/services/carrier_config/ims/ims", cfg, 0644);

    /* ims_rrm sends an SMS over IMS only when sms_over_ip_indication is true; otherwise the SMS goes out over
       CS, which a network with no 2G or 3G core lacks. data/sms-over-ims turns it on. Written both ways
       (a key left out may keep its old value in PPS). */
    int sms_over_ims = switch_on(SWITCH_SMS_OVER_IMS, 0);
    if (sms_over_ims)
        log_msg("[BBE] SMS_OVER_IMS: on");

    /* data/default-fgi-<id>, or -all: BlackBerry's config for some carriers replaces the LTE feature bits the phone reports to the
       tower, with the ones for voice bearers (3 and 7, TS 36.331 annex B) off. With the key present but no R8, R9 or
       R10 in it, qct_rrm writes its own default for this phone model to the modem; fgi_value() covers models without one. dca takes our sources after the
       carrier's ("generic", see /etc/config.dca), so ours wins; without it the carrier's values come back. */
    char all_carriers[600];
    snprintf(all_carriers, sizeof(all_carriers), "%s/default-fgi-all", g_data_path); /* shipped */
    int default_fgi = switch_on(SWITCH_DEFAULT_FGI, carrier_id) || access(all_carriers, F_OK) == 0;
    const char *fgi = default_fgi ? fgi_value() : NULL;
    if (fgi)
        log_msg("[BBE] LTE_FEATURE_BITS: %s for carrier %d",
                strstr(fgi, "default") ? "modem default" : "stock values for this phone model", carrier_id);

    const char *sources[] = {"ims", "ims_defaults", "omadm", "test"};
    char cellular_cfg[384];
    snprintf(cellular_cfg, sizeof(cellular_cfg),
             "@cellular_protocol_configuration\n"
             "voice_domain_preference_EUTRAN:n:3\n"
             "ue_usage_setting::voice_centric\n"
             "wcdma_to_lte_ps_ho_support:b:false\n"
             "sms_over_ip_indication:b:%s\n%s%s%s",
             sms_over_ims ? "true" : "false",
             fgi ? "fdd_fgi_feature_support:json:" : "", fgi ? fgi : "", fgi ? "\n" : "");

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
