/* Characterization test for src/ims_service.c: ims_dca_write(), ims_dca_push(),
 * ims_service_allow_provisioning(), ims_service_stop() and ims_service_enable_crypto_provider(); and for
 * src/wifi_calling.c: wifi_calling_decide() and wifi_calling_write_dca().
 *
 * It pins today's behaviour so the file can be split without changing it: the bytes of every file
 * written, the log lines, the arguments handed to other modules, and the order of all of it. It only
 * calls the public functions of the files under test. The daemon's libc calls and neighbour modules are
 * replaced by fakes that record one event line each; a scenario's event list is compared whole.
 * Each scenario runs in a forked child, since ims_service.c keeps state in statics.
 *
 * Build and run (from the repo root):
 *   cc -std=gnu99 -Wall -Wno-unused-function -Isrc -Itests/qnx tests/test_ims_dca.c -o build/test_ims_dca && ./build/test_ims_dca
 */
#include "ims_control_fake.h"

/* ====================================================================================== */
/* Goldens. Written out here, not built with the daemon's format strings.                  */
/* ====================================================================================== */
#define D "/var/dca/sources/"
#define IMS_DIR D "ims/services/carrier_config/ims"
#define P_IR92 IMS_DIR "/ir92"
#define P_IMS IMS_DIR "/ims"
#define P_WFC IMS_DIR "/wfc"
#define EPDG_DIR D "ims/services/carrier_config/epdg"
#define P_EPDG EPDG_DIR "/epdg"
#define P_QCT D "test/services/carrier_config/radio_qct/ims"
#define P_CELL(src) D src "/services/carrier_config/radio_common/cellular_protocol_configuration"

#define G_IR92_DEFAULT \
    "@ir92\nUsePreconditions:b:true\nSMS_Format::3GPP\namr_modeset_list::0,2,4,7\namrwb_modeset_list::0,1,2\n"

#define G_IMS_LTE                                                                                                   \
    "@ims\n"                                                                                                        \
    "IMS_services:json:[{\"service\":\"voice\",\"feature_tag\":\"urn:urn-7:3gpp-service.ims.icsi.mmtel\","          \
    "\"network\":[\"LTE\"]}]\n"                                                                                     \
    "Mobility_Management_IMS_Voice_Termination:n:1\n"                                                               \
    "IMS_profilesV2:json:[\"IR92\"]\n"                                                                              \
    "supported_networks:json:[\"LTE\"]\n"                                                                           \
    "PCSCF_discoveryV2:json:[\"PCO\"]\n"                                                                            \
    "SDK_Config::3GPP\n"                                                                                            \
    "IMS_always_on:b:true\n"                                                                                        \
    "AudioConfig:json:{\"HDvoice\":true}\n"                                                                      \
    "SIP_Timer_TF:n:32000\n"

#define G_IMS_WIFI                                                                                                  \
    "@ims\n"                                                                                                        \
    "IMS_services:json:[{\"service\":\"voice\",\"feature_tag\":\"urn:urn-7:3gpp-service.ims.icsi.mmtel\","          \
    "\"network\":[\"WIFI\",\"LTE\"]}]\n"                                                                            \
    "Mobility_Management_IMS_Voice_Termination:n:1\n"                                                               \
    "IMS_profilesV2:json:[\"IR92\",\"WFC\"]\n"                                                                      \
    "supported_networks:json:[\"WIFI\",\"LTE\"]\n"                                                                  \
    "PCSCF_discoveryV2:json:[\"PCO\"]\n"                                                                            \
    "SDK_Config::3GPP\n"                                                                                            \
    "IMS_always_on:b:true\n"                                                                                        \
    "AudioConfig:json:{\"HDvoice\":true}\n"                                                                      \
    "SIP_Timer_TF:n:32000\n"

#define G_CS_ON "SilentRedial:b:true\nSIP_Timer_CSFB:n:6\n"
#define G_CS_OFF "SilentRedial:b:false\nSIP_Timer_CSFB:n:0\n"
#define G_DIAL_TEL "IntUrlFmt:n:0\nNatUrlFmt:n:0\n"
#define G_DIAL_IMSI "IntUrlFmt:n:1\nNatUrlFmt:n:1\n"
#define G_UDP_1300 "UDP_max_size:n:1300\n"
#define G_UDP_10000 "UDP_max_size:n:10000\n"

#define G_CELL_NOSMS                                                                                                \
    "@cellular_protocol_configuration\n"                                                                            \
    "voice_domain_preference_EUTRAN:n:3\n"                                                                          \
    "ue_usage_setting::voice_centric\n"                                                                             \
    "wcdma_to_lte_ps_ho_support:b:false\n"                                                                          \
    "sms_over_ip_indication:b:false\n"
#define G_CELL_SMS                                                                                                  \
    "@cellular_protocol_configuration\n"                                                                            \
    "voice_domain_preference_EUTRAN:n:3\n"                                                                          \
    "ue_usage_setting::voice_centric\n"                                                                             \
    "wcdma_to_lte_ps_ho_support:b:false\n"                                                                          \
    "sms_over_ip_indication:b:true\n"

#define G_QCT "@ims\nIMS_platform::common\n"
#define G_WFC "@wfc\nSIP_TLS:b:false\nSRTP:b:false\n"
#define G_EPDG_OFF "@epdg\nEnabled:b:false\n"
#define G_EPDG_ON "@epdg\nEnabled:b:true\nRoveIn_Restriction::none\n"

/* Event fragments. */
#define E_HEAD                                                                                                      \
"mkdir " IMS_DIR " 0755", "write " P_IR92 " 0644"
#define E_HEAD_NOLOAD "mkdir " IMS_DIR " 0755", "write " P_IR92 " 0644"
#define E_WIFI_ON "mkdir " EPDG_DIR " 0755", "write " P_EPDG " 0644", "write " P_WFC " 0644"
#define E_TAIL                                                                                                      \
    "mkdir " D "ims/services/carrier_config/radio_common 0755", "write " P_CELL("ims") " 0644",                    \
        "mkdir " D "ims_defaults/services/carrier_config/radio_common 0755", "write " P_CELL("ims_defaults") " 0644", \
        "mkdir " D "omadm/services/carrier_config/radio_common 0755", "write " P_CELL("omadm") " 0644",             \
        "mkdir " D "test/services/carrier_config/radio_common 0755", "write " P_CELL("test") " 0644",               \
        "mkdir " D "test/services/carrier_config/radio_qct 0755", "write " P_QCT " 0644"

/* The five files every run writes, by content. */
static void check_files_at(int line, const char *ir92, const char *ims, const char *cell)
{
    (void)line;
    CHECK_STR("ir92", fs_get(P_IR92), ir92);
    CHECK_STR("ims/ims", fs_get(P_IMS), ims);
    CHECK_STR("cell ims", fs_get(P_CELL("ims")), cell);
    CHECK_STR("cell ims_defaults", fs_get(P_CELL("ims_defaults")), cell);
    CHECK_STR("cell omadm", fs_get(P_CELL("omadm")), cell);
    CHECK_STR("cell test", fs_get(P_CELL("test")), cell);
    CHECK_STR("radio_qct/ims", fs_get(P_QCT), G_QCT);
}
#define CHECK_FILES(ir92, ims, cell) check_files_at(__LINE__, ir92, ims, cell)

static void check_absent_at(const char *path)
{
    if (fs_get(path))
    {
        fprintf(stderr, "FAIL: %s exists\n", path);
        _exit(1);
    }
}

/* ====================================================================================== */
/* 1. Defaults                                                                             */
/* ====================================================================================== */
static void t_defaults(void)
{
    ims_dca_write();
    EXPECT_EVENTS(E_HEAD, "verbose DIAL_MODE: tel", "unlink " P_WFC, "write " P_IMS " 0644", E_TAIL);
    CHECK_FILES(G_IR92_DEFAULT, G_IMS_LTE G_CS_ON G_DIAL_TEL G_UDP_1300, G_CELL_NOSMS);
    check_absent_at(P_EPDG);
    check_absent_at(P_WFC);
    CHECK_INT("g_wifi_calling", g_wifi_calling, 0);
}

/* ====================================================================================== */
/* 2. Dial modes                                                                           */
/* ====================================================================================== */
static void t_mode_sip_imsi(void)
{
    g_mode = DIAL_SIP_IMSI;
    ims_dca_write();
    EXPECT_EVENTS(E_HEAD, "verbose DIAL_MODE: sip-imsi", "unlink " P_WFC, "write " P_IMS " 0644", E_TAIL);
    CHECK_FILES(G_IR92_DEFAULT, G_IMS_LTE G_CS_ON G_DIAL_IMSI G_UDP_1300, G_CELL_NOSMS);
}

static void t_mode_sip_imsi_ignores_domain(void)
{
    g_mode = DIAL_SIP_IMSI;
    g_domain = "ims.example.net";
    ims_dca_write();
    EXPECT_EVENTS(E_HEAD, "verbose DIAL_MODE: sip-imsi", "unlink " P_WFC, "write " P_IMS " 0644", E_TAIL);
    CHECK_FILES(G_IR92_DEFAULT, G_IMS_LTE G_CS_ON G_DIAL_IMSI G_UDP_1300, G_CELL_NOSMS);
}

static void t_mode_sip_learned(void)
{
    g_mode = DIAL_SIP_LEARNED;
    g_domain = "ims.example.net";
    ims_dca_write();
    EXPECT_EVENTS(E_HEAD, "verbose DIAL_MODE: sip-learned, domain ims.example.net", "unlink " P_WFC,
                  "write " P_IMS " 0644", E_TAIL);
    CHECK_FILES(G_IR92_DEFAULT,
                G_IMS_LTE G_CS_ON "Home_network_domain_name::ims.example.net\n" G_DIAL_IMSI G_UDP_1300, G_CELL_NOSMS);
}

/* Pinned: sip-learned with no domain yet falls back to the tel: form, not to sip-imsi. */
static void t_mode_sip_learned_empty_domain(void)
{
    g_mode = DIAL_SIP_LEARNED;
    g_domain = "";
    ims_dca_write();
    EXPECT_EVENTS(E_HEAD, "verbose DIAL_MODE: tel", "unlink " P_WFC, "write " P_IMS " 0644", E_TAIL);
    CHECK_FILES(G_IR92_DEFAULT, G_IMS_LTE G_CS_ON G_DIAL_TEL G_UDP_1300, G_CELL_NOSMS);
}

/* Pinned: the dial block is a 192 byte buffer. A 150 character domain still fits "IntUrlFmt" but
   loses the whole "NatUrlFmt:n:1" line. */
static void t_mode_sip_learned_long_domain(void)
{
    g_mode = DIAL_SIP_LEARNED;
    g_domain = repeat("d", 150);
    ims_dca_write();
    char want[2048];
    snprintf(want, sizeof(want), "%s%s%s\n%s%s", G_IMS_LTE G_CS_ON "Home_network_domain_name::", repeat("d", 150), "",
             "IntUrlFmt:n:1\n", G_UDP_1300);
    CHECK_STR("ims/ims", fs_get(P_IMS), want);
}

/* ====================================================================================== */
/* 3. no-cs                                                                                */
/* ====================================================================================== */
static void t_no_cs(void)
{
    fs_put("/data/no-cs-70", "");
    ims_dca_write();
    EXPECT_EVENTS(E_HEAD, "verbose DIAL_MODE: tel", "unlink " P_WFC, "write " P_IMS " 0644", E_TAIL);
    CHECK_FILES(G_IR92_DEFAULT, G_IMS_LTE G_CS_OFF G_DIAL_TEL G_UDP_1300, G_CELL_NOSMS);
}

/* ====================================================================================== */
/* 4. sip-udp, 5. sms-over-ims                                                             */
/* ====================================================================================== */
static void t_sip_udp(void)
{
    fs_put("/data/sip-udp", "");
    ims_dca_write();
    EXPECT_EVENTS(E_HEAD, "verbose DIAL_MODE: tel", "unlink " P_WFC, "log [BBE] SIP_TRANSPORT: UDP",
                  "write " P_IMS " 0644", E_TAIL);
    CHECK_FILES(G_IR92_DEFAULT, G_IMS_LTE G_CS_ON G_DIAL_TEL G_UDP_10000, G_CELL_NOSMS);
}

/* Only for the carrier with the file; the key goes last. */
static void t_no_sip_instance(void)
{
    fs_put("/data/no-sip-instance-70", "");
    ims_dca_write();
    EXPECT_EVENTS(E_HEAD, "verbose DIAL_MODE: tel", "unlink " P_WFC, "log [BBE] SIP_INSTANCE: none for carrier 70",
                  "write " P_IMS " 0644", E_TAIL);
    CHECK_FILES(G_IR92_DEFAULT, G_IMS_LTE G_CS_ON G_DIAL_TEL G_UDP_1300 "SIP_instance::none\n", G_CELL_NOSMS);
}

static void t_no_sip_instance_other_carrier(void)
{
    fs_put("/data/no-sip-instance-71", "");
    ims_dca_write();
    CHECK_FILES(G_IR92_DEFAULT, G_IMS_LTE G_CS_ON G_DIAL_TEL G_UDP_1300, G_CELL_NOSMS);
}

/* Only for the carrier with the file, in every source of the cellular object. */
static void t_default_fgi(void)
{
    fs_put("/data/default-fgi-70", "");
    ims_dca_write();
    EXPECT_EVENTS(E_HEAD, "verbose DIAL_MODE: tel", "unlink " P_WFC, "write " P_IMS " 0644",
                  "log [BBE] LTE_FEATURE_BITS: modem default for carrier 70", E_TAIL);
    CHECK_FILES(G_IR92_DEFAULT, G_IMS_LTE G_CS_ON G_DIAL_TEL G_UDP_1300,
                G_CELL_NOSMS "fdd_fgi_feature_support:json:{\"default\":true}\n");
}

static void t_default_fgi_other_carrier(void)
{
    fs_put("/data/default-fgi-71", "");
    ims_dca_write();
    CHECK_FILES(G_IR92_DEFAULT, G_IMS_LTE G_CS_ON G_DIAL_TEL G_UDP_1300, G_CELL_NOSMS);
}

/* The -debug package's file: every carrier, a SIM not in the carrier list too. */
static void t_default_fgi_all(void)
{
    fs_put("/data/default-fgi-all", "");
    ims_dca_write();
    CHECK_FILES(G_IR92_DEFAULT, G_IMS_LTE G_CS_ON G_DIAL_TEL G_UDP_1300,
                G_CELL_NOSMS "fdd_fgi_feature_support:json:{\"default\":true}\n");
}

/* A phone model qct_rrm has no default for gets explicit values, and only that one. */
#define DEVICEINFO "/pps/system/nvram/deviceinfo"
static void t_fgi_model_without_default(void)
{
    fs_put("/data/default-fgi-all", "");
    fs_put("/data/sms-over-ims", "");
    fs_put(DEVICEINFO, "@deviceinfo\nHardwareIDx::0x1\nHardwareID::0x8F002C0A\nPIN::x\n");
    ims_dca_write();
    EXPECT_EVENTS(E_HEAD, "verbose DIAL_MODE: tel", "unlink " P_WFC, "write " P_IMS " 0644",
                  "log [BBE] SMS_OVER_IMS: on",
                  "log [BBE] LTE_FEATURE_BITS: stock values for this phone model for carrier 70", E_TAIL);
    CHECK_FILES(G_IR92_DEFAULT, G_IMS_LTE G_CS_ON G_DIAL_TEL G_UDP_1300,
                G_CELL_SMS "fdd_fgi_feature_support:json:"
                           "{\"R8\":[186,254,207,127],\"R9\":[0,0,0,192],\"R10\":[0,0,4,0]}\n");
}

static void t_fgi_model_with_default(void)
{
    fs_put("/data/default-fgi-all", "");
    fs_put(DEVICEINFO, "@deviceinfo\nHardwareID::0x87002c0a\n");
    ims_dca_write();
    CHECK_FILES(G_IR92_DEFAULT, G_IMS_LTE G_CS_ON G_DIAL_TEL G_UDP_1300,
                G_CELL_NOSMS "fdd_fgi_feature_support:json:{\"default\":true}\n");
}

/* Without the switch the key stays out on that model too. */
static void t_fgi_model_switch_off(void)
{
    fs_put(DEVICEINFO, "@deviceinfo\nHardwareID::0x8f002c0a\n");
    ims_dca_write();
    CHECK_FILES(G_IR92_DEFAULT, G_IMS_LTE G_CS_ON G_DIAL_TEL G_UDP_1300, G_CELL_NOSMS);
}

static void t_sms_over_ims(void)
{
    fs_put("/data/sms-over-ims", "");
    ims_dca_write();
    EXPECT_EVENTS(E_HEAD, "verbose DIAL_MODE: tel", "unlink " P_WFC, "write " P_IMS " 0644",
                  "log [BBE] SMS_OVER_IMS: on", E_TAIL);
    CHECK_FILES(G_IR92_DEFAULT, G_IMS_LTE G_CS_ON G_DIAL_TEL G_UDP_1300, G_CELL_SMS);
}

/* ====================================================================================== */
/* 6. Wi-Fi calling: the DCA objects follow g_wifi_calling, with no lookup                 */
/* ====================================================================================== */
/* Neither the switch nor a gateway: the objects follow g_wifi_calling alone, which stays as it was. */
static void t_wifi_on(void)
{
    g_wifi_calling = 1;
    ims_dca_write();
    EXPECT_EVENTS(E_HEAD, "verbose DIAL_MODE: tel", E_WIFI_ON, "write " P_IMS " 0644", E_TAIL);
    CHECK_FILES(G_IR92_DEFAULT, G_IMS_WIFI G_CS_ON G_DIAL_TEL G_UDP_1300, G_CELL_NOSMS);
    CHECK_STR("epdg object", fs_get(P_EPDG), G_EPDG_ON);
    CHECK_STR("wfc object", fs_get(P_WFC), G_WFC);
    CHECK_INT("g_wifi_calling", g_wifi_calling, 1);
}

/* The epdg object exists from an earlier run: it is overwritten with the on object. */
static void t_wifi_on_epdg_object_exists(void)
{
    g_wifi_calling = 1;
    fs_put(P_EPDG, G_EPDG_OFF);
    fs_put(P_WFC, "stale");
    ims_dca_write();
    EXPECT_EVENTS(E_HEAD, "verbose DIAL_MODE: tel", E_WIFI_ON, "write " P_IMS " 0644", E_TAIL);
    CHECK_STR("epdg object", fs_get(P_EPDG), G_EPDG_ON);
    CHECK_STR("wfc object", fs_get(P_WFC), G_WFC);
    CHECK_INT("g_wifi_calling", g_wifi_calling, 1);
}

/* A SIM with no carrier ID gets the objects too: they do not depend on the carrier. */
static void t_wifi_on_without_carrier_id(void)
{
    g_carrier_id = 0;
    g_wifi_calling = 1;
    ims_dca_write();
    EXPECT_EVENTS(E_HEAD_NOLOAD, "verbose DIAL_MODE: tel", E_WIFI_ON, "write " P_IMS " 0644", E_TAIL);
    CHECK_STR("epdg object", fs_get(P_EPDG), G_EPDG_ON);
    CHECK_INT("g_wifi_calling", g_wifi_calling, 1);
}

/* Shared by the "stays off" cases: nothing of Wi-Fi calling is written, wfc is unlinked. */
static void expect_wifi_off_plain(void)
{
    EXPECT_EVENTS(E_HEAD, "verbose DIAL_MODE: tel", "unlink " P_WFC, "write " P_IMS " 0644", E_TAIL);
    CHECK_FILES(G_IR92_DEFAULT, G_IMS_LTE G_CS_ON G_DIAL_TEL G_UDP_1300, G_CELL_NOSMS);
    check_absent_at(P_EPDG);
    check_absent_at(P_WFC);
    CHECK_INT("g_wifi_calling", g_wifi_calling, 0);
}

/* Switch on and a gateway cached (or found by a lookup) change nothing once the start decided off. */
static void t_wifi_off_switch_and_gateway(void)
{
    g_fake_epdg_gw = 1;
    g_fake_epdg_found = 1;
    fs_put("/data/wifi-calling", "");
    ims_dca_write();
    expect_wifi_off_plain();
}

/* Off, with an epdg DCA object left from an earlier run: it is overwritten with Enabled:b:false. */
static void t_wifi_off_epdg_object_exists(void)
{
    fs_put(P_EPDG, G_EPDG_ON);
    fs_put(P_WFC, G_WFC);
    ims_dca_write();
    EXPECT_EVENTS(E_HEAD, "verbose DIAL_MODE: tel", "write " P_EPDG " 0644", "unlink " P_WFC,
                  "write " P_IMS " 0644", E_TAIL);
    CHECK_STR("epdg object", fs_get(P_EPDG), G_EPDG_OFF);
    check_absent_at(P_WFC);
    CHECK_FILES(G_IR92_DEFAULT, G_IMS_LTE G_CS_ON G_DIAL_TEL G_UDP_1300, G_CELL_NOSMS);
    CHECK_INT("g_wifi_calling", g_wifi_calling, 0);
}

/* Off with no epdg object: it is not created (t_defaults and the cases above check the same). */
static void t_wifi_off_epdg_object_absent(void)
{
    fs_put("/data/wifi-calling", "");
    ims_dca_write();
    check_absent_at(P_EPDG);
    CHECK_INT("g_wifi_calling", g_wifi_calling, 0);
}

/* wifi_calling_write_dca() alone: the same objects, no lookup, g_wifi_calling left as it was. */
static void t_wifi_write_dca_on(void)
{
    g_wifi_calling = 1;
    wifi_calling_write_dca();
    EXPECT_EVENTS(E_WIFI_ON);
    CHECK_STR("epdg object", fs_get(P_EPDG), G_EPDG_ON);
    CHECK_STR("wfc object", fs_get(P_WFC), G_WFC);
    CHECK_INT("g_wifi_calling", g_wifi_calling, 1);
}

static void t_wifi_write_dca_off(void)
{
    g_fake_epdg_gw = 1;
    g_fake_epdg_found = 1;
    fs_put("/data/wifi-calling", "");
    fs_put(P_EPDG, G_EPDG_ON);
    fs_put(P_WFC, G_WFC);
    wifi_calling_write_dca();
    EXPECT_EVENTS("write " P_EPDG " 0644", "unlink " P_WFC);
    CHECK_STR("epdg object", fs_get(P_EPDG), G_EPDG_OFF);
    check_absent_at(P_WFC);
    CHECK_INT("g_wifi_calling", g_wifi_calling, 0);
}

/* ====================================================================================== */
/* 6b. wifi_calling_decide()                                                               */
/* ====================================================================================== */
/* From the cache: no lookup, no log; on only with the switch on and a cached gateway. */
static void decide_cached(int gateways, int switch_file, int was, int want)
{
    g_fake_epdg_gw = gateways;
    g_fake_epdg_found = 1; /* a lookup would find one: it must not run */
    if (switch_file)
        fs_put("/data/wifi-calling", "");
    g_wifi_calling = was;
    CHECK_INT("result", wifi_calling_decide(false), want);
    CHECK_INT("g_wifi_calling", g_wifi_calling, want);
    CHECK_INT("events", g_nev, 0);
}

static void t_decide_cached_on(void) { decide_cached(1, 1, 0, 1); }
static void t_decide_cached_switch_no_gateway(void) { decide_cached(0, 1, 1, 0); }
static void t_decide_cached_gateway_no_switch(void) { decide_cached(2, 0, 1, 0); }
static void t_decide_cached_neither(void) { decide_cached(0, 0, 1, 0); }

/* With a lookup: on only with the switch on and gateways after it; the log line only then. */
static void t_decide_lookup_on(void)
{
    g_fake_epdg_gw = 2;
    fs_put("/data/wifi-calling", "");
    CHECK_INT("result", wifi_calling_decide(true), 1);
    CHECK_INT("g_wifi_calling", g_wifi_calling, 1);
    EXPECT_EVENTS("epdg_lookup 262 01", "log [BBE] WIFI_CALLING: on");
}

/* The lookup finds the first gateway: the cache alone said off. */
static void t_decide_lookup_finds_gateway(void)
{
    g_fake_epdg_found = 1;
    fs_put("/data/wifi-calling", "");
    CHECK_INT("cache only", wifi_calling_decide(false), 0);
    CHECK_INT("with the lookup", wifi_calling_decide(true), 1);
    CHECK_INT("g_wifi_calling", g_wifi_calling, 1);
    EXPECT_EVENTS("epdg_lookup 262 01", "log [BBE] WIFI_CALLING: on");
}

static void t_decide_lookup_switch_no_gateway(void)
{
    fs_put("/data/wifi-calling", "");
    g_wifi_calling = 1;
    CHECK_INT("result", wifi_calling_decide(true), 0);
    CHECK_INT("g_wifi_calling", g_wifi_calling, 0);
    EXPECT_EVENTS("epdg_lookup 262 01");
}

static void t_decide_lookup_gateway_no_switch(void)
{
    g_fake_epdg_gw = 1;
    g_fake_epdg_found = 1;
    g_wifi_calling = 1;
    CHECK_INT("result", wifi_calling_decide(true), 0);
    CHECK_INT("g_wifi_calling", g_wifi_calling, 0);
    EXPECT_EVENTS("epdg_lookup 262 01");
}

/* The network's own gateway: a SIM with no carrier ID is decided the same way. */
static void t_decide_lookup_without_carrier_id(void)
{
    g_carrier_id = 0;
    g_fake_epdg_gw = 1;
    fs_put("/data/wifi-calling", "");
    CHECK_INT("result", wifi_calling_decide(true), 1);
    EXPECT_EVENTS("epdg_lookup 262 01", "log [BBE] WIFI_CALLING: on");
}

/* Paused after a gateway that never answered: off with the switch on and a gateway, logged only with the lookup. */
static void t_decide_paused(void)
{
    g_fake_epdg_gw = 1;
    fs_put("/data/wifi-calling", "");
    fs_put("/var/tmp/bb10-volte/epdg-silent", "");
    g_wifi_calling = 1;
    CHECK_INT("cache only", wifi_calling_decide(false), 0);
    CHECK_INT("events", g_nev, 0);
    CHECK_INT("with the lookup", wifi_calling_decide(true), 0);
    CHECK_INT("g_wifi_calling", g_wifi_calling, 0);
    EXPECT_EVENTS("epdg_lookup 262 01", "log [BBE] WIFI_CALLING: paused (no login to the gateway worked)");
    g_nev = 0;

    /* Without the switch or a gateway it is plain off: no pause line. */
    fs_remove("/data/wifi-calling");
    CHECK_INT("no switch", wifi_calling_decide(true), 0);
    EXPECT_EVENTS("epdg_lookup 262 01");
    g_nev = 0;

    /* Resumed: on again. */
    fs_put("/data/wifi-calling", "");
    wifi_calling_resume();
    EXPECT_EVENTS("unlink /var/tmp/bb10-volte/epdg-silent");
    g_nev = 0;
    CHECK_INT("resumed", wifi_calling_decide(true), 1);
    EXPECT_EVENTS("epdg_lookup 262 01", "log [BBE] WIFI_CALLING: on");
}

static void t_pause_and_answered(void)
{
    CHECK_INT("not paused", wifi_calling_paused(), 0);
    wifi_calling_pause();
    EXPECT_EVENTS("mkdir /var/tmp/bb10-volte 0755", "write /var/tmp/bb10-volte/epdg-silent 0644");
    g_nev = 0;
    CHECK_INT("paused", wifi_calling_paused(), 1);
    wifi_calling_resume();
    CHECK_INT("resumed", wifi_calling_paused(), 0);
    wifi_calling_resume(); /* nothing to remove: harmless */
    EXPECT_EVENTS("unlink /var/tmp/bb10-volte/epdg-silent", "unlink /var/tmp/bb10-volte/epdg-silent");
    g_nev = 0;

    /* Kept in the data folder; written once, however often a tunnel is seen. */
    CHECK_INT("never answered", wifi_calling_answered(), 0);
    wifi_calling_note_answered();
    wifi_calling_note_answered();
    EXPECT_EVENTS("write /data/epdg-answered 0644");
    g_nev = 0;
    CHECK_INT("answered", wifi_calling_answered(), 1);
}

/* ====================================================================================== */
/* 7. Per-carrier IR.92                                                                    */
/* ====================================================================================== */
static void t_ir92_carrier_config(void)
{
    g_ir92_out = "@ir92\nUsePreconditions:b:false\namr_modeset_list::none\n";
    ims_dca_write();
    EXPECT_EVENTS(E_HEAD, "verbose DIAL_MODE: tel", "unlink " P_WFC, "write " P_IMS " 0644", E_TAIL);
    CHECK_FILES("@ir92\nUsePreconditions:b:false\namr_modeset_list::none\n",
                G_IMS_LTE G_CS_ON G_DIAL_TEL G_UDP_1300, G_CELL_NOSMS);
}

static void t_ir92_loader_fails(void)
{
    g_ir92_ret = -1;
    g_ir92_out = "@ir92\nignored\n";
    ims_dca_write();
    EXPECT_EVENTS(E_HEAD, "verbose DIAL_MODE: tel", "unlink " P_WFC, "write " P_IMS " 0644", E_TAIL);
    CHECK_FILES(G_IR92_DEFAULT, G_IMS_LTE G_CS_ON G_DIAL_TEL G_UDP_1300, G_CELL_NOSMS);
}

static void t_ir92_carrier_id_zero(void)
{
    g_carrier_id = 0;
    g_ir92_out = "@ir92\nignored\n";
    ims_dca_write();
    EXPECT_EVENTS(E_HEAD_NOLOAD, "verbose DIAL_MODE: tel", "unlink " P_WFC, "write " P_IMS " 0644",
                  E_TAIL);
    CHECK_FILES(G_IR92_DEFAULT, G_IMS_LTE G_CS_ON G_DIAL_TEL G_UDP_1300, G_CELL_NOSMS);
}

static void t_ir92_carrier_id_negative(void)
{
    g_carrier_id = -5;
    ims_dca_write();
    EXPECT_EVENTS(E_HEAD_NOLOAD, "verbose DIAL_MODE: tel", "unlink " P_WFC, "write " P_IMS " 0644",
                  E_TAIL);
    CHECK_FILES(G_IR92_DEFAULT, G_IMS_LTE G_CS_ON G_DIAL_TEL G_UDP_1300, G_CELL_NOSMS);
}

/* The data folder and carrier id reach the loader as given. */
static void t_ir92_loader_arguments(void)
{
    snprintf(g_data_path, sizeof(g_data_path), "/other/data");
    g_carrier_id = 1234;
    ims_dca_write();
    CHECK_STR("loader data dir", g_ir92_data_dir, "/other/data");
    CHECK_INT("loader carrier id", g_ir92_carrier_id, 1234);
}

/* ====================================================================================== */
/* 8. Everything on                                                                        */
/* ====================================================================================== */
static void t_combination(void)
{
    g_mode = DIAL_SIP_LEARNED;
    g_domain = "ims.example.net";
    fs_put("/data/no-cs-70", "");
    g_ir92_out = "@ir92\nUsePreconditions:b:true\namr_modeset_list::none\namrwb_modeset_list::none\n";
    fs_put("/data/sip-udp", "");
    fs_put("/data/sms-over-ims", "");
    g_wifi_calling = 1;
    ims_dca_write();
    EXPECT_EVENTS(E_HEAD, "verbose DIAL_MODE: sip-learned, domain ims.example.net", E_WIFI_ON,
                  "log [BBE] SIP_TRANSPORT: UDP", "write " P_IMS " 0644", "log [BBE] SMS_OVER_IMS: on", E_TAIL);
    CHECK_FILES("@ir92\nUsePreconditions:b:true\namr_modeset_list::none\namrwb_modeset_list::none\n",
                G_IMS_WIFI G_CS_OFF "Home_network_domain_name::ims.example.net\n" G_DIAL_IMSI G_UDP_10000,
                G_CELL_SMS);
    CHECK_STR("epdg object", fs_get(P_EPDG), G_EPDG_ON);
    CHECK_STR("wfc object", fs_get(P_WFC), G_WFC);
    CHECK_INT("g_wifi_calling", g_wifi_calling, 1);
}

/* ====================================================================================== */
/* ims_dca_push, ims_service_allow_provisioning, ims_service_stop, ims_service_enable_crypto_provider                   */
/* ====================================================================================== */
static void t_push_ok(void)
{
    g_run_ret = 0;
    CHECK_INT("result", ims_dca_push(), 0);
    EXPECT_EVENTS("run [dca][-s][-a][/pps] log=/var/tmp/bb10-volte/dca-enable.log");
}

static void t_push_result_passed_on(void)
{
    g_run_ret = 7;
    CHECK_INT("result", ims_dca_push(), 7);
    EXPECT_EVENTS("run [dca][-s][-a][/pps] log=/var/tmp/bb10-volte/dca-enable.log");
}

static void t_push_negative_result(void)
{
    g_run_ret = -1;
    CHECK_INT("result", ims_dca_push(), -1);
}

static void t_apply_resolved(void)
{
    g_resolve_path = "/var/ims/carrier/imsconfig_70.xml";
    ims_service_allow_provisioning();
    EXPECT_EVENTS("provision /var/ims/carrier/imsconfig_70.xml",
                  "verbose VoLTE provisioning applied via XML: /var/ims/carrier/imsconfig_70.xml");
    CHECK_STR("g_ims_xml_path", g_ims_xml_path, "/var/ims/carrier/imsconfig_70.xml");
}

static void t_apply_fallback_path(void)
{
    g_resolve_ret = -1;
    ims_service_allow_provisioning();
    EXPECT_EVENTS("provision /var/ims/carrier/imsconfig_001.xml",
                  "verbose VoLTE provisioning applied via XML: /var/ims/carrier/imsconfig_001.xml");
    CHECK_STR("g_ims_xml_path", g_ims_xml_path, "/var/ims/carrier/imsconfig_001.xml");
}

static void t_apply_resolves_once(void)
{
    g_resolve_path = "/var/ims/carrier/imsconfig_70.xml";
    ims_service_allow_provisioning();
    g_resolve_path = "/var/ims/carrier/imsconfig_99.xml";
    ims_service_allow_provisioning();
    EXPECT_EVENTS("provision /var/ims/carrier/imsconfig_70.xml",
                  "verbose VoLTE provisioning applied via XML: /var/ims/carrier/imsconfig_70.xml",
                  "provision /var/ims/carrier/imsconfig_70.xml",
                  "verbose VoLTE provisioning applied via XML: /var/ims/carrier/imsconfig_70.xml");
}

/* Pinned: the fallback path sticks too, even when resolving would work on the next call. */
static void t_apply_fallback_sticks(void)
{
    g_resolve_ret = -1;
    ims_service_allow_provisioning();
    g_resolve_ret = 0;
    ims_service_allow_provisioning();
    EXPECT_EVENTS("provision /var/ims/carrier/imsconfig_001.xml",
                  "verbose VoLTE provisioning applied via XML: /var/ims/carrier/imsconfig_001.xml",
                  "provision /var/ims/carrier/imsconfig_001.xml",
                  "verbose VoLTE provisioning applied via XML: /var/ims/carrier/imsconfig_001.xml");
}

static void t_apply_preset_path(void)
{
    snprintf(g_ims_xml_path, sizeof(g_ims_xml_path), "/custom/ims.xml");
    ims_service_allow_provisioning();
    EXPECT_EVENTS("provision /custom/ims.xml", "verbose VoLTE provisioning applied via XML: /custom/ims.xml");
}

static void t_apply_failure(void)
{
    g_prov_ret = -1;
    ims_service_allow_provisioning();
    EXPECT_EVENTS("provision /var/ims/carrier/imsconfig_70.xml",
                  "log [BBE] PROVISIONING_FAILED: /var/ims/carrier/imsconfig_70.xml");
    /* not fatal: it can run again, with the stored path */
    ims_service_allow_provisioning();
    CHECK_INT("events", g_nev, 4);
    CHECK_STR("second try", g_ev[2], "provision /var/ims/carrier/imsconfig_70.xml");
    CHECK_STR("second log", g_ev[3], "log [BBE] PROVISIONING_FAILED: /var/ims/carrier/imsconfig_70.xml");
}

static void t_apply_failure_positive_value(void)
{
    g_prov_ret = 3;
    ims_service_allow_provisioning();
    EXPECT_EVENTS("provision /var/ims/carrier/imsconfig_70.xml",
                  "log [BBE] PROVISIONING_FAILED: /var/ims/carrier/imsconfig_70.xml");
}

static void t_stop_found_none(void)
{
    g_slay_ret = 0;
    CHECK_INT("exited", guarded(ims_service_stop), 0);
    EXPECT_EVENTS("slay ims_rrm 15000");
}

static void t_stop_slayed(void)
{
    g_slay_ret = 1;
    CHECK_INT("exited", guarded(ims_service_stop), 0);
    EXPECT_EVENTS("slay ims_rrm 15000", "sleep 2");
}

static void t_stop_slayed_several(void)
{
    g_slay_ret = 3;
    CHECK_INT("exited", guarded(ims_service_stop), 0);
    EXPECT_EVENTS("slay ims_rrm 15000", "sleep 2");
}

static void t_stop_error(void)
{
    g_slay_ret = -1;
    CHECK_INT("exited", guarded(ims_service_stop), 1);
    EXPECT_EVENTS("slay ims_rrm 15000", "exit IMS_STOP_FAILED 1");
}

/* With the monitor running nothing would start the daemon again, so it starts over instead of exiting. */
static void t_stop_error_while_monitoring(void)
{
    g_slay_ret = -1;
    g_lte_monitor_running = 1;
    CHECK_INT("exited", guarded(ims_service_stop), 0);
    EXPECT_EVENTS("slay ims_rrm 15000", "log [BBE] ERROR: IMS_STOP_FAILED, starting over", "restart requested");
}

static void t_provider_ok(void)
{
    snprintf(g_init_path, sizeof(g_init_path), "/some/init");
    g_run_ret = 0;
    CHECK_INT("exited", guarded(ims_service_enable_crypto_provider), 0);
    EXPECT_EVENTS("run [mount][-T][io-pkt][-o][enable][/some/init/devnp-volte-swcrypto.so] "
                  "log=/var/tmp/bb10-volte/provider.log");
}

static void t_provider_fails(void)
{
    g_run_ret = 1;
    CHECK_INT("exited", guarded(ims_service_enable_crypto_provider), 1);
    EXPECT_EVENTS("run [mount][-T][io-pkt][-o][enable][/init/devnp-volte-swcrypto.so] "
                  "log=/var/tmp/bb10-volte/provider.log",
                  "exit PROVIDER_FAILED 1");
}

static void t_provider_fails_negative(void)
{
    g_run_ret = -1;
    CHECK_INT("exited", guarded(ims_service_enable_crypto_provider), 1);
    CHECK_STR("exit", g_ev[1], "exit PROVIDER_FAILED 1");
}

int main(void)
{
    RUN(t_defaults);
    RUN(t_mode_sip_imsi);
    RUN(t_mode_sip_imsi_ignores_domain);
    RUN(t_mode_sip_learned);
    RUN(t_mode_sip_learned_empty_domain);
    RUN(t_mode_sip_learned_long_domain);
    RUN(t_no_cs);
    RUN(t_sip_udp);
    RUN(t_no_sip_instance);
    RUN(t_no_sip_instance_other_carrier);
    RUN(t_default_fgi);
    RUN(t_default_fgi_other_carrier);
    RUN(t_default_fgi_all);
    RUN(t_fgi_model_without_default);
    RUN(t_fgi_model_with_default);
    RUN(t_fgi_model_switch_off);
    RUN(t_sms_over_ims);
    RUN(t_wifi_on);
    RUN(t_wifi_on_epdg_object_exists);
    RUN(t_wifi_on_without_carrier_id);
    RUN(t_wifi_off_switch_and_gateway);
    RUN(t_wifi_off_epdg_object_exists);
    RUN(t_wifi_off_epdg_object_absent);
    RUN(t_wifi_write_dca_on);
    RUN(t_wifi_write_dca_off);
    RUN(t_decide_cached_on);
    RUN(t_decide_cached_switch_no_gateway);
    RUN(t_decide_cached_gateway_no_switch);
    RUN(t_decide_cached_neither);
    RUN(t_decide_lookup_on);
    RUN(t_decide_lookup_finds_gateway);
    RUN(t_decide_lookup_switch_no_gateway);
    RUN(t_decide_lookup_gateway_no_switch);
    RUN(t_decide_lookup_without_carrier_id);
    RUN(t_decide_paused);
    RUN(t_pause_and_answered);
    RUN(t_ir92_carrier_config);
    RUN(t_ir92_loader_fails);
    RUN(t_ir92_carrier_id_zero);
    RUN(t_ir92_carrier_id_negative);
    RUN(t_ir92_loader_arguments);
    RUN(t_combination);
    RUN(t_push_ok);
    RUN(t_push_result_passed_on);
    RUN(t_push_negative_result);
    RUN(t_apply_resolved);
    RUN(t_apply_fallback_path);
    RUN(t_apply_resolves_once);
    RUN(t_apply_fallback_sticks);
    RUN(t_apply_preset_path);
    RUN(t_apply_failure);
    RUN(t_apply_failure_positive_value);
    RUN(t_stop_found_none);
    RUN(t_stop_slayed);
    RUN(t_stop_slayed_several);
    RUN(t_stop_error);
    RUN(t_stop_error_while_monitoring);
    RUN(t_provider_ok);
    RUN(t_provider_fails);
    RUN(t_provider_fails_negative);
    printf("%d of %d scenarios failed\n", g_failed, g_run);
    if (!g_failed)
        printf("ims_dca: all ok\n");
    return g_failed ? 1 : 0;
}
