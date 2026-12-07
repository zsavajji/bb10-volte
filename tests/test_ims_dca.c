/* Characterization test for src/ims_service.c: write_dca_configs(), push_dca_configs(),
 * apply_volte_provisioning(), stop_ims() and provider_enable().
 *
 * It pins today's behaviour so the file can be split without changing it: the bytes of every file
 * written, the log lines, the arguments handed to other modules, and the order of all of it. It only
 * calls the public functions of ims_service.h. The daemon's libc calls and neighbour modules are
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
    "AudioConfig:json:{\"HDvoice\":true}\n"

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
    "AudioConfig:json:{\"HDvoice\":true}\n"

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
#define E_WIFI_ON                                                                                                   \
    "mkdir " EPDG_DIR " 0755", "log [BBE] WIFI_CALLING: on", "write " P_EPDG " 0644", "write " P_WFC " 0644"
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
    g_wifi_calling = 7;
    write_dca_configs();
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
    g_mode = "sip-imsi";
    write_dca_configs();
    EXPECT_EVENTS(E_HEAD, "verbose DIAL_MODE: sip-imsi", "unlink " P_WFC, "write " P_IMS " 0644", E_TAIL);
    CHECK_FILES(G_IR92_DEFAULT, G_IMS_LTE G_CS_ON G_DIAL_IMSI G_UDP_1300, G_CELL_NOSMS);
}

static void t_mode_sip_imsi_ignores_domain(void)
{
    g_mode = "sip-imsi";
    g_domain = "ims.example.net";
    write_dca_configs();
    EXPECT_EVENTS(E_HEAD, "verbose DIAL_MODE: sip-imsi", "unlink " P_WFC, "write " P_IMS " 0644", E_TAIL);
    CHECK_FILES(G_IR92_DEFAULT, G_IMS_LTE G_CS_ON G_DIAL_IMSI G_UDP_1300, G_CELL_NOSMS);
}

static void t_mode_sip_learned(void)
{
    g_mode = "sip-learned";
    g_domain = "ims.example.net";
    write_dca_configs();
    EXPECT_EVENTS(E_HEAD, "verbose DIAL_MODE: sip-learned, domain ims.example.net", "unlink " P_WFC,
                  "write " P_IMS " 0644", E_TAIL);
    CHECK_FILES(G_IR92_DEFAULT,
                G_IMS_LTE G_CS_ON "Home_network_domain_name::ims.example.net\n" G_DIAL_IMSI G_UDP_1300, G_CELL_NOSMS);
}

/* Pinned: sip-learned with no domain yet falls back to the tel: form, not to sip-imsi. */
static void t_mode_sip_learned_empty_domain(void)
{
    g_mode = "sip-learned";
    g_domain = "";
    write_dca_configs();
    EXPECT_EVENTS(E_HEAD, "verbose DIAL_MODE: tel", "unlink " P_WFC, "write " P_IMS " 0644", E_TAIL);
    CHECK_FILES(G_IR92_DEFAULT, G_IMS_LTE G_CS_ON G_DIAL_TEL G_UDP_1300, G_CELL_NOSMS);
}

static void t_mode_unknown(void)
{
    g_mode = "whatever";
    write_dca_configs();
    EXPECT_EVENTS(E_HEAD, "verbose DIAL_MODE: tel", "unlink " P_WFC, "write " P_IMS " 0644", E_TAIL);
    CHECK_FILES(G_IR92_DEFAULT, G_IMS_LTE G_CS_ON G_DIAL_TEL G_UDP_1300, G_CELL_NOSMS);
}

/* Pinned: the dial block is a 192 byte buffer. A 150 character domain still fits "IntUrlFmt" but
   loses the whole "NatUrlFmt:n:1" line. */
static void t_mode_sip_learned_long_domain(void)
{
    g_mode = "sip-learned";
    g_domain = repeat("d", 150);
    write_dca_configs();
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
    write_dca_configs();
    EXPECT_EVENTS(E_HEAD, "verbose DIAL_MODE: tel", "unlink " P_WFC, "write " P_IMS " 0644", E_TAIL);
    CHECK_FILES(G_IR92_DEFAULT, G_IMS_LTE G_CS_OFF G_DIAL_TEL G_UDP_1300, G_CELL_NOSMS);
}

/* ====================================================================================== */
/* 4. sip-udp, 5. sms-over-ims                                                             */
/* ====================================================================================== */
static void t_sip_udp(void)
{
    fs_put("/data/sip-udp", "");
    write_dca_configs();
    EXPECT_EVENTS(E_HEAD, "verbose DIAL_MODE: tel", "unlink " P_WFC, "log [BBE] SIP_TRANSPORT: UDP",
                  "write " P_IMS " 0644", E_TAIL);
    CHECK_FILES(G_IR92_DEFAULT, G_IMS_LTE G_CS_ON G_DIAL_TEL G_UDP_10000, G_CELL_NOSMS);
}

static void t_sms_over_ims(void)
{
    fs_put("/data/sms-over-ims", "");
    write_dca_configs();
    EXPECT_EVENTS(E_HEAD, "verbose DIAL_MODE: tel", "unlink " P_WFC, "write " P_IMS " 0644",
                  "log [BBE] SMS_OVER_IMS: on", E_TAIL);
    CHECK_FILES(G_IR92_DEFAULT, G_IMS_LTE G_CS_ON G_DIAL_TEL G_UDP_1300, G_CELL_SMS);
}

/* ====================================================================================== */
/* 6. Wi-Fi calling                                                                        */
/* ====================================================================================== */
static void t_wifi_on(void)
{
    fs_put("/data/epdg-70", G_EPDG_ON);
    fs_put("/data/wifi-calling", "");
    g_wifi_calling = 0;
    write_dca_configs();
    EXPECT_EVENTS(E_HEAD, "verbose DIAL_MODE: tel", E_WIFI_ON, "write " P_IMS " 0644", E_TAIL);
    CHECK_FILES(G_IR92_DEFAULT, G_IMS_WIFI G_CS_ON G_DIAL_TEL G_UDP_1300, G_CELL_NOSMS);
    CHECK_STR("epdg object", fs_get(P_EPDG), G_EPDG_ON);
    CHECK_STR("wfc object", fs_get(P_WFC), G_WFC);
    CHECK_INT("g_wifi_calling", g_wifi_calling, 1);
}

/* The epdg object exists from an earlier run: it is overwritten with the carrier's file. */
static void t_wifi_on_epdg_object_exists(void)
{
    fs_put("/data/epdg-70", G_EPDG_ON);
    fs_put("/data/wifi-calling", "");
    fs_put(P_EPDG, G_EPDG_OFF);
    fs_put(P_WFC, "stale");
    write_dca_configs();
    EXPECT_EVENTS(E_HEAD, "verbose DIAL_MODE: tel", E_WIFI_ON, "write " P_IMS " 0644", E_TAIL);
    CHECK_STR("epdg object", fs_get(P_EPDG), G_EPDG_ON);
    CHECK_STR("wfc object", fs_get(P_WFC), G_WFC);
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

static void t_wifi_off_epdg_file_no_switch(void)
{
    fs_put("/data/epdg-70", G_EPDG_ON);
    g_wifi_calling = 1;
    write_dca_configs();
    expect_wifi_off_plain();
}

static void t_wifi_off_switch_no_epdg_file(void)
{
    fs_put("/data/wifi-calling", "");
    g_wifi_calling = 1;
    write_dca_configs();
    expect_wifi_off_plain();
}

static void t_wifi_off_bad_header(void)
{
    fs_put("/data/epdg-70", "@epdx\nEnabled:b:true\n");
    fs_put("/data/wifi-calling", "");
    g_wifi_calling = 1;
    write_dca_configs();
    expect_wifi_off_plain();
}

/* "@epdg" without its newline is not accepted either. */
static void t_wifi_off_header_without_newline(void)
{
    fs_put("/data/epdg-70", "@epdg");
    fs_put("/data/wifi-calling", "");
    g_wifi_calling = 1;
    write_dca_configs();
    expect_wifi_off_plain();
}

/* An empty file reads as a failure. */
static void t_wifi_off_empty_epdg_file(void)
{
    fs_put("/data/epdg-70", "");
    fs_put("/data/wifi-calling", "");
    g_wifi_calling = 1;
    write_dca_configs();
    expect_wifi_off_plain();
}

static void t_wifi_off_carrier_id_zero(void)
{
    g_carrier_id = 0;
    fs_put("/data/epdg-0", G_EPDG_ON);
    fs_put("/data/wifi-calling", "");
    g_wifi_calling = 1;
    write_dca_configs();
    EXPECT_EVENTS(E_HEAD_NOLOAD, "verbose DIAL_MODE: tel", "unlink " P_WFC, "write " P_IMS " 0644",
                  E_TAIL);
    CHECK_FILES(G_IR92_DEFAULT, G_IMS_LTE G_CS_ON G_DIAL_TEL G_UDP_1300, G_CELL_NOSMS);
    check_absent_at(P_EPDG);
    CHECK_INT("g_wifi_calling", g_wifi_calling, 0);
}

static void t_wifi_off_carrier_id_negative(void)
{
    g_carrier_id = -1;
    fs_put("/data/epdg--1", G_EPDG_ON);
    fs_put("/data/wifi-calling", "");
    g_wifi_calling = 1;
    write_dca_configs();
    EXPECT_EVENTS(E_HEAD_NOLOAD, "verbose DIAL_MODE: tel", "unlink " P_WFC, "write " P_IMS " 0644",
                  E_TAIL);
    check_absent_at(P_EPDG);
    CHECK_INT("g_wifi_calling", g_wifi_calling, 0);
}

/* Off, with an epdg DCA object left from an earlier run: it is overwritten with Enabled:b:false. */
static void t_wifi_off_epdg_object_exists(void)
{
    fs_put(P_EPDG, G_EPDG_ON);
    fs_put(P_WFC, G_WFC);
    g_wifi_calling = 1;
    write_dca_configs();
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
    write_dca_configs();
    check_absent_at(P_EPDG);
    CHECK_INT("g_wifi_calling", g_wifi_calling, 0);
}

/* Pinned: the carrier's epdg file is read through a 512 byte buffer, so a longer one is cut at 511. */
static void t_wifi_on_long_epdg_file(void)
{
    char file[700];
    snprintf(file, sizeof(file), "@epdg\n%s", repeat("e", 594));
    fs_put("/data/epdg-70", file);
    fs_put("/data/wifi-calling", "");
    write_dca_configs();
    char want[700];
    snprintf(want, sizeof(want), "@epdg\n%s", repeat("e", 505));
    CHECK_STR("epdg object", fs_get(P_EPDG), want);
    CHECK_INT("g_wifi_calling", g_wifi_calling, 1);
}

/* ====================================================================================== */
/* 7. Per-carrier IR.92                                                                    */
/* ====================================================================================== */
static void t_ir92_carrier_config(void)
{
    g_ir92_out = "@ir92\nUsePreconditions:b:false\namr_modeset_list::none\n";
    write_dca_configs();
    EXPECT_EVENTS(E_HEAD, "verbose DIAL_MODE: tel", "unlink " P_WFC, "write " P_IMS " 0644", E_TAIL);
    CHECK_FILES("@ir92\nUsePreconditions:b:false\namr_modeset_list::none\n",
                G_IMS_LTE G_CS_ON G_DIAL_TEL G_UDP_1300, G_CELL_NOSMS);
}

static void t_ir92_loader_fails(void)
{
    g_ir92_ret = -1;
    g_ir92_out = "@ir92\nignored\n";
    write_dca_configs();
    EXPECT_EVENTS(E_HEAD, "verbose DIAL_MODE: tel", "unlink " P_WFC, "write " P_IMS " 0644", E_TAIL);
    CHECK_FILES(G_IR92_DEFAULT, G_IMS_LTE G_CS_ON G_DIAL_TEL G_UDP_1300, G_CELL_NOSMS);
}

static void t_ir92_carrier_id_zero(void)
{
    g_carrier_id = 0;
    g_ir92_out = "@ir92\nignored\n";
    write_dca_configs();
    EXPECT_EVENTS(E_HEAD_NOLOAD, "verbose DIAL_MODE: tel", "unlink " P_WFC, "write " P_IMS " 0644",
                  E_TAIL);
    CHECK_FILES(G_IR92_DEFAULT, G_IMS_LTE G_CS_ON G_DIAL_TEL G_UDP_1300, G_CELL_NOSMS);
}

static void t_ir92_carrier_id_negative(void)
{
    g_carrier_id = -5;
    write_dca_configs();
    EXPECT_EVENTS(E_HEAD_NOLOAD, "verbose DIAL_MODE: tel", "unlink " P_WFC, "write " P_IMS " 0644",
                  E_TAIL);
    CHECK_FILES(G_IR92_DEFAULT, G_IMS_LTE G_CS_ON G_DIAL_TEL G_UDP_1300, G_CELL_NOSMS);
}

/* The data folder and carrier id reach the loader as given. */
static void t_ir92_loader_arguments(void)
{
    snprintf(g_data_path, sizeof(g_data_path), "/other/data");
    g_carrier_id = 1234;
    write_dca_configs();
    CHECK_STR("loader data dir", g_ir92_data_dir, "/other/data");
    CHECK_INT("loader carrier id", g_ir92_carrier_id, 1234);
}

/* ====================================================================================== */
/* 8. Everything on                                                                        */
/* ====================================================================================== */
static void t_combination(void)
{
    g_mode = "sip-learned";
    g_domain = "ims.example.net";
    fs_put("/data/no-cs-70", "");
    g_ir92_out = "@ir92\nUsePreconditions:b:true\namr_modeset_list::none\namrwb_modeset_list::none\n";
    fs_put("/data/sip-udp", "");
    fs_put("/data/sms-over-ims", "");
    fs_put("/data/epdg-70", G_EPDG_ON);
    fs_put("/data/wifi-calling", "");
    write_dca_configs();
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
/* push_dca_configs, apply_volte_provisioning, stop_ims, provider_enable                   */
/* ====================================================================================== */
static void t_push_ok(void)
{
    g_run_ret = 0;
    CHECK_INT("result", push_dca_configs(), 0);
    EXPECT_EVENTS("run [dca][-s][-a][/pps] log=/var/tmp/bb10-volte/dca-enable.log");
}

static void t_push_result_passed_on(void)
{
    g_run_ret = 7;
    CHECK_INT("result", push_dca_configs(), 7);
    EXPECT_EVENTS("run [dca][-s][-a][/pps] log=/var/tmp/bb10-volte/dca-enable.log");
}

static void t_push_negative_result(void)
{
    g_run_ret = -1;
    CHECK_INT("result", push_dca_configs(), -1);
}

static void t_apply_resolved(void)
{
    g_resolve_path = "/var/ims/carrier/imsconfig_70.xml";
    apply_volte_provisioning();
    EXPECT_EVENTS("provision /var/ims/carrier/imsconfig_70.xml",
                  "verbose VoLTE provisioning applied via XML: /var/ims/carrier/imsconfig_70.xml");
    CHECK_STR("g_ims_xml_path", g_ims_xml_path, "/var/ims/carrier/imsconfig_70.xml");
}

static void t_apply_fallback_path(void)
{
    g_resolve_ret = -1;
    apply_volte_provisioning();
    EXPECT_EVENTS("provision /var/ims/carrier/imsconfig_001.xml",
                  "verbose VoLTE provisioning applied via XML: /var/ims/carrier/imsconfig_001.xml");
    CHECK_STR("g_ims_xml_path", g_ims_xml_path, "/var/ims/carrier/imsconfig_001.xml");
}

static void t_apply_resolves_once(void)
{
    g_resolve_path = "/var/ims/carrier/imsconfig_70.xml";
    apply_volte_provisioning();
    g_resolve_path = "/var/ims/carrier/imsconfig_99.xml";
    apply_volte_provisioning();
    EXPECT_EVENTS("provision /var/ims/carrier/imsconfig_70.xml",
                  "verbose VoLTE provisioning applied via XML: /var/ims/carrier/imsconfig_70.xml",
                  "provision /var/ims/carrier/imsconfig_70.xml",
                  "verbose VoLTE provisioning applied via XML: /var/ims/carrier/imsconfig_70.xml");
}

/* Pinned: the fallback path sticks too, even when resolving would work on the next call. */
static void t_apply_fallback_sticks(void)
{
    g_resolve_ret = -1;
    apply_volte_provisioning();
    g_resolve_ret = 0;
    apply_volte_provisioning();
    EXPECT_EVENTS("provision /var/ims/carrier/imsconfig_001.xml",
                  "verbose VoLTE provisioning applied via XML: /var/ims/carrier/imsconfig_001.xml",
                  "provision /var/ims/carrier/imsconfig_001.xml",
                  "verbose VoLTE provisioning applied via XML: /var/ims/carrier/imsconfig_001.xml");
}

static void t_apply_preset_path(void)
{
    snprintf(g_ims_xml_path, sizeof(g_ims_xml_path), "/custom/ims.xml");
    apply_volte_provisioning();
    EXPECT_EVENTS("provision /custom/ims.xml", "verbose VoLTE provisioning applied via XML: /custom/ims.xml");
}

static void t_apply_failure(void)
{
    g_prov_ret = -1;
    apply_volte_provisioning();
    EXPECT_EVENTS("provision /var/ims/carrier/imsconfig_70.xml",
                  "log [BBE] PROVISIONING_FAILED: /var/ims/carrier/imsconfig_70.xml");
    /* not fatal: it can run again, with the stored path */
    apply_volte_provisioning();
    CHECK_INT("events", g_nev, 4);
    CHECK_STR("second try", g_ev[2], "provision /var/ims/carrier/imsconfig_70.xml");
    CHECK_STR("second log", g_ev[3], "log [BBE] PROVISIONING_FAILED: /var/ims/carrier/imsconfig_70.xml");
}

static void t_apply_failure_positive_value(void)
{
    g_prov_ret = 3;
    apply_volte_provisioning();
    EXPECT_EVENTS("provision /var/ims/carrier/imsconfig_70.xml",
                  "log [BBE] PROVISIONING_FAILED: /var/ims/carrier/imsconfig_70.xml");
}

static void t_stop_found_none(void)
{
    g_slay_ret = 0;
    CHECK_INT("exited", guarded(stop_ims), 0);
    EXPECT_EVENTS("slay ims_rrm 15000");
}

static void t_stop_slayed(void)
{
    g_slay_ret = 1;
    CHECK_INT("exited", guarded(stop_ims), 0);
    EXPECT_EVENTS("slay ims_rrm 15000", "sleep 2");
}

static void t_stop_slayed_several(void)
{
    g_slay_ret = 3;
    CHECK_INT("exited", guarded(stop_ims), 0);
    EXPECT_EVENTS("slay ims_rrm 15000", "sleep 2");
}

static void t_stop_error(void)
{
    g_slay_ret = -1;
    CHECK_INT("exited", guarded(stop_ims), 1);
    EXPECT_EVENTS("slay ims_rrm 15000", "exit IMS_STOP_FAILED 1");
}

static void t_provider_ok(void)
{
    snprintf(g_init_path, sizeof(g_init_path), "/some/init");
    g_run_ret = 0;
    CHECK_INT("exited", guarded(provider_enable), 0);
    EXPECT_EVENTS("run [mount][-T][io-pkt][-o][enable][/some/init/devnp-volte-swcrypto.so] "
                  "log=/var/tmp/bb10-volte/provider.log");
}

static void t_provider_fails(void)
{
    g_run_ret = 1;
    CHECK_INT("exited", guarded(provider_enable), 1);
    EXPECT_EVENTS("run [mount][-T][io-pkt][-o][enable][/init/devnp-volte-swcrypto.so] "
                  "log=/var/tmp/bb10-volte/provider.log",
                  "exit PROVIDER_FAILED 1");
}

static void t_provider_fails_negative(void)
{
    g_run_ret = -1;
    CHECK_INT("exited", guarded(provider_enable), 1);
    CHECK_STR("exit", g_ev[1], "exit PROVIDER_FAILED 1");
}

int main(void)
{
    RUN(t_defaults);
    RUN(t_mode_sip_imsi);
    RUN(t_mode_sip_imsi_ignores_domain);
    RUN(t_mode_sip_learned);
    RUN(t_mode_sip_learned_empty_domain);
    RUN(t_mode_unknown);
    RUN(t_mode_sip_learned_long_domain);
    RUN(t_no_cs);
    RUN(t_sip_udp);
    RUN(t_sms_over_ims);
    RUN(t_wifi_on);
    RUN(t_wifi_on_epdg_object_exists);
    RUN(t_wifi_off_epdg_file_no_switch);
    RUN(t_wifi_off_switch_no_epdg_file);
    RUN(t_wifi_off_bad_header);
    RUN(t_wifi_off_header_without_newline);
    RUN(t_wifi_off_empty_epdg_file);
    RUN(t_wifi_off_carrier_id_zero);
    RUN(t_wifi_off_carrier_id_negative);
    RUN(t_wifi_off_epdg_object_exists);
    RUN(t_wifi_off_epdg_object_absent);
    RUN(t_wifi_on_long_epdg_file);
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
    RUN(t_provider_ok);
    RUN(t_provider_fails);
    RUN(t_provider_fails_negative);
    printf("%d of %d scenarios failed\n", g_failed, g_run);
    if (!g_failed)
        printf("ims_dca: all ok\n");
    return g_failed ? 1 : 0;
}
