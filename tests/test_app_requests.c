/* Characterization test of src/app_requests.c: the settings app's requests (poll and
   poll_busy), the knobs and the status file. It pins what the code does today, so a split of the
   file can be shown to keep it. Everything is checked through the public functions, the fake
   file system and the trace of calls into other modules: see tests/volte_settings_fake.h.

   Build: see the compile commands in the commit that added it (cc ... tests/test_*.c src/app_parse.c src/dial_sip_log.c src/dial_format.c). */
#include "volte_settings_fake.h"

#define BUSY_ERROR "VoLTE is still connecting; try again in a few minutes. VoLTE off works now."
#define CALL_ERROR "A call is in progress; try again"
#define RESTART_TAIL                                  \
    "status[applying] <Restarting IMS...>\n"          \
    "ims_registration_reset_radio_budget\n"              \
    "ims_registration_reconnect\n"                    \
    "status[idle] <Saved; VoLTE restarted>\n"
#define TURN_OFF_TRACE                                                                        \
    "write_file_replace(/data/dial-auto,42 forced\\n)\n"                                              \
    "log [BBE] VOLTE_OFF: turned off in the settings app; calls use 3G or 2G\n"               \
    "ims_service_stop\n"                                                                              \
    "status[idle] <VoLTE is off; calls use 3G or 2G>\n"
#define DEBUG_TRACE_OK                                                                        \
    "status[applying] <Collecting debug log...>\n"                                            \
    "run_cmd_spawn(rm -rf /var/tmp/volte-debug-bundle)\n"                                     \
    "mkdir_p(/var/tmp/volte-debug-bundle,755)\n"                                              \
    "run_cmd_spawn(/bin/sh -c PATH=/proc/boot:/bin:/usr/bin:/sbin:/usr/sbin; export PATH; "   \
    "cat \"/data/volte-debug.sh\" | sh -s \"/var/tmp/volte-debug-bundle\")\n"                 \
    "zip_directory(/var/tmp/volte-debug-bundle,"                                              \
    "/accounts/1000/shared/documents/volte-debug-20231114-2213.zip)\n"                             \
    "status[idle] <Debug log saved: volte-debug-20231114-2213.zip>\n"                              \
    "run_cmd_spawn(rm -rf /var/tmp/volte-debug-bundle)\n"
#define FETCH_TRACE_OK                                                                        \
    "status[applying] <Downloading the carrier list...>\n"                                    \
    "log [BBE] FETCH: carrier list requested from the settings app\n"                         \
    "carrier_publish_refresh_list(1)\n"                                                                 \
    "status[applying] <Carrier list updated. Restarting VoLTE...>\n"                          \
    "lifecycle_request_restart\n"
#define APPLY_TAIL(done)                                                                      \
    "status[applying] <Restarting IMS...>\n"                                                  \
    "ims_registration_reset_radio_budget\n"                                                      \
    "ims_registration_reconnect\n"                                                            \
    "status[idle] <" done ">\n"

static void hook_mode_off(void)
{
    put_request("mode=off");
    app_requests_poll_busy();
}

/* ================= init and the status file ================= */

static void init_writes_status(void)
{
    env_default();
    app_requests_init();
    CHECK_TRACE("mkdir_p(/accounts/1000/shared/documents,777)\n"
                "unlink(/accounts/1000/shared/documents/volte-domain.request)\n"
                "status[idle] <>\n");
    CHECK_STR(status_text(),
              "request=\n"
              "carrier=42\n"
              "mode=tel\n"
              "state=idle\n"
              "imsi_domain=ims.mnc001.mcc262.3gppnetwork.org\n"
              "learned_domain=ims.mnc001.mcc262.3gppnetwork.org\n"
              "last_result=no call seen\n"
              "last_uri_domain=\n"
              "debug_state=idle\n"
              "debug_file=\n"
              "message=\n"
              "selection=auto\n"
              "auto_state=testing\n"
              "auto_note=\n"
              "knobs=force-ims-voice:0,rtcp-bw:0,no-cs:0,data-reattach:0,ims-without-data:0,"
              "sms-over-ims:0,ims-signalling:0,gps-release:0\n"
              "dns=custom\n"
              "dns_servers=1.1.1.1,9.9.9.9\n"
              "dns_active=100.64.0.1\n"
              "carrier_list=ok\n"
              "mobile_data=on\n"
              "ims=connected\n"
              "ims_rrm=running\n"
              "mcc=262\n"
              "mnc=01\n"
              "ims_apn=ims.example\n"
              "internet_apn=web.example\n"
              "updated=1700000000\n");
    CHECK(g_capture_n == 1);
    CHECK_STR(g_capture_cmd, "slog2info -b ims_rrm");
    CHECK(!g_ims_patch_home_domain && !g_ims_patch_rtcp_bw && !g_force_ims_voice);
}

static void init_status_other_state(void)
{
    /* Everything the status reports, different: a 3-digit MNC, no carrier list, no data, IMS
       down, ims_rrm gone, no carrier config file, a failed call in the log, and the flag files
       of this carrier. */
    char slog[1024];

    env_default();
    snprintf(g_sim.mcc, sizeof(g_sim.mcc), "310");
    snprintf(g_sim.mnc, sizeof(g_sim.mnc), "410");
    g_fake_carrier = 7;
    g_db_present = 0;
    g_data_on = 0;
    g_ims_conn = 0;
    g_rrm_pid = 0;
    g_dns_mode = "carrier";
    g_dns_servers = "";
    g_dns_active = "";
    fs_del(T_XML);
    fs_put("/usr/bin/slog2info", "x");
    fs_put("/data/dial-modes", "7 sip-imsi\n");
    fs_put("/data/rtcp-bw-7", "on\n");
    g_fake_epdg_gw = 1;
    fs_put("/data/wifi-calling", "on\n");
    slog_call(slog, sizeof(slog), 't', 1, 503);
    g_slog = slog;
    app_requests_init();
    CHECK_TRACE("log [BBE] RTCP_BW: patch on for carrier 7\n"
                "mkdir_p(/accounts/1000/shared/documents,777)\n"
                "unlink(/accounts/1000/shared/documents/volte-domain.request)\n"
                "status[idle] <>\n");
    CHECK_STR(status_text(),
              "request=\n"
              "carrier=7\n"
              "mode=sip-imsi\n"
              "state=idle\n"
              "imsi_domain=ims.mnc410.mcc310.3gppnetwork.org\n"
              "learned_domain=ims.mnc410.mcc310.3gppnetwork.org\n"
              "last_result=503 (1:223)\n"
              "last_uri_domain=tel:\n"
              "debug_state=idle\n"
              "debug_file=\n"
              "message=\n"
              "selection=auto\n"
              "auto_state=testing\n"
              "auto_note=\n"
              "knobs=force-ims-voice:0,rtcp-bw:1,no-cs:0,data-reattach:0,ims-without-data:0,"
              "sms-over-ims:0,wifi-calling:1,ims-signalling:0,gps-release:0\n"
              "dns=carrier\n"
              "dns_servers=\n"
              "dns_active=\n"
              "carrier_list=missing\n"
              "mobile_data=off\n"
              "ims=disconnected\n"
              "ims_rrm=stopped\n"
              "mcc=310\n"
              "mnc=410\n"
              "ims_apn=\n"
              "internet_apn=\n"
              "updated=1700000000\n");
    CHECK_STR(g_capture_cmd, "/usr/bin/slog2info -b ims_rrm");
    CHECK(g_ims_patch_rtcp_bw == 1);
}

static void init_unknown_carrier_knobs(void)
{
    /* No carrier id: the per-carrier knobs are not offered. */
    env_default();
    g_fake_carrier = -1;
    fs_put("/data/rtcp-bw--1", "on\n");
    boot();
    CHECK_ST("carrier", "-1");
    CHECK_ST("knobs", "force-ims-voice:0,data-reattach:0,ims-without-data:0,sms-over-ims:0,gps-release:0");
    CHECK(!g_ims_patch_rtcp_bw);
}

static void init_unknown_carrier_wifi_with_gateway(void)
{
    /* The gateway comes from the SIM's network, so Wi-Fi calling needs no carrier id. */
    env_default();
    g_fake_carrier = -1;
    g_fake_epdg_gw = 1;
    boot();
    CHECK_ST("knobs", "force-ims-voice:0,data-reattach:0,ims-without-data:0,sms-over-ims:0,wifi-calling:0,gps-release:0");
}

static void init_carrier_zero_knobs(void)
{
    env_default();
    g_fake_carrier = 0;
    boot();
    CHECK_ST("carrier", "0");
    CHECK_ST("knobs", "force-ims-voice:0,data-reattach:0,ims-without-data:0,sms-over-ims:0,gps-release:0");
}

static void knobs_line_all_on(void)
{
    env_default();
    fs_put("/data/force-ims-voice", "on\n");
    fs_put("/data/rtcp-bw-42", "on\n");
    fs_put("/data/no-cs-42", "on\n");
    fs_put("/data/data-reattach", "on\n");
    fs_put("/data/ims-without-data", "on\n");
    fs_put("/data/sms-over-ims", "on\n");
    fs_put("/data/wifi-calling", "on\n");
    fs_put("/data/ims-signalling-42", "on\n");
    g_fake_epdg_gw = 1;
    app_requests_init();
    CHECK_TRACE("log [BBE] RTCP_BW: patch on for carrier 42\n"
                "mkdir_p(/accounts/1000/shared/documents,777)\n"
                "unlink(/accounts/1000/shared/documents/volte-domain.request)\n"
                "status[idle] <>\n");
    CHECK_ST("knobs",
             "force-ims-voice:1,rtcp-bw:1,no-cs:1,data-reattach:1,ims-without-data:1,"
             "sms-over-ims:1,wifi-calling:1,ims-signalling:1,gps-release:0");
    CHECK(g_ims_patch_rtcp_bw == 1);
}

static void knobs_line_other_carrier_files(void)
{
    /* A flag of another carrier does not count; a known gateway alone shows the Wi-Fi switch off. */
    env_default();
    fs_put("/data/rtcp-bw-7", "on\n");
    fs_put("/data/no-cs-7", "on\n");
    g_fake_epdg_gw = 1;
    boot();
    CHECK_ST("knobs",
             "force-ims-voice:0,rtcp-bw:0,no-cs:0,data-reattach:0,ims-without-data:0,"
             "sms-over-ims:0,wifi-calling:0,ims-signalling:0,gps-release:0");
}

static void knobs_line_no_gateway_hides_wifi(void)
{
    env_default();
    fs_put("/data/wifi-calling", "on\n");
    boot();
    CHECK_ST("knobs", "force-ims-voice:0,rtcp-bw:0,no-cs:0,data-reattach:0,ims-without-data:0,"
                      "sms-over-ims:0,ims-signalling:0,gps-release:0");
}

static void init_unlinks_old_request(void)
{
    /* The request path in the shared folder is no longer read: it is removed, never run. */
    env_default();
    fs_put(T_OLD_REQUEST, "request=9\nmode=off\n");
    boot();
    CHECK(fs_get(T_OLD_REQUEST) == NULL);
    app_requests_poll();
    CHECK_TRACE("");
    CHECK_STR(dial_selection_name(dial_state_selection()), "auto");
}

static void init_rtcp_flag_sets_global(void)
{
    env_default();
    fs_put("/data/rtcp-bw-42", "on\n");
    boot();
    CHECK(g_ims_patch_rtcp_bw == 1);
}

/* data/ims-ua-<id>: its first line is the User-Agent, 1 to 55 printable characters without '%'. Anything else
   counts as absent (no list here, so the stock one stays). */
static void init_ims_ua_first_line(void)
{
    static const char *const unusable[] = {
        "0123456789012345678901234567890123456789012345678901234X\n", /* 56 characters */
        "\nsamsung_SM-F731B_Android14_UP1A.231005.007\n",
        "Rogers\tPixel 4\n",
        "Rogers 100% Pixel 4\n",
    };

    env_default();
    fs_put("/data/ims-ua-42", "samsung_SM-F731B_Android14_UP1A.231005.007\nsecond line\n");
    app_requests_init();
    CHECK_STR(g_ims_ua, "samsung_SM-F731B_Android14_UP1A.231005.007");
    CHECK(strstr(g_trace, "log [BBE] IMS_UA: \"samsung_SM-F731B_Android14_UP1A.231005.007\" (data/ims-ua-42)\n") != NULL);

    fs_put("/data/ims-ua-42", "0123456789012345678901234567890123456789012345678901234\r\n");
    boot();
    CHECK_STR(g_ims_ua, "0123456789012345678901234567890123456789012345678901234");

    for (size_t i = 0; i < sizeof(unusable) / sizeof(unusable[0]); i++)
    {
        fs_put("/data/ims-ua-42", unusable[i]);
        app_requests_init();
        CHECK_STR(g_ims_ua, "");
        CHECK(strstr(g_trace, "log [BBE] IMS_UA: data/ims-ua-42 is not a usable User-Agent, the list is used\n") != NULL);
        trace_clear();
    }

    /* A missing file: the stock User-Agent, nothing logged. */
    fs_put("/data/ims-ua-42", "Rogers Pixel 4 QQ3A.200805.001\n");
    boot();
    CHECK_STR(g_ims_ua, "Rogers Pixel 4 QQ3A.200805.001");
    fs_del("/data/ims-ua-42");
    app_requests_init();
    CHECK_STR(g_ims_ua, "");
    CHECK(strstr(g_trace, "IMS_UA") == NULL);
}

/* data/ims-ua: the SIM network's line wherever it stands, else the * line; an unusable line keeps the stock one.
   The reader itself (list_file_find) is tested in test_volte_settings.c. */
static void init_ims_ua_list(void)
{
    env_default(); /* SIM 262/01, carrier 42 */
    fs_put("/data/ims-ua", "# User-Agent by network\n"
                           "\n"
                           "# 26201 commented out\n"
                           "* SM-S948B-BZL3 Samsung IMS 6.0\n"
                           "25099 samsung_SM-F731B_Android14_UP1A.231005.007\n"
                           "26201 Samsung IMS 6.0 BZL3\r\n");
    app_requests_init();
    CHECK_STR(g_ims_ua, "Samsung IMS 6.0 BZL3");
    CHECK(strstr(g_trace, "log [BBE] IMS_UA: \"Samsung IMS 6.0 BZL3\" (list, 26201)\n") != NULL);
    trace_clear();

    /* Another network: the * line. */
    snprintf(g_sim.mnc, sizeof(g_sim.mnc), "02");
    app_requests_init();
    CHECK_STR(g_ims_ua, "SM-S948B-BZL3 Samsung IMS 6.0");
    CHECK(strstr(g_trace, "log [BBE] IMS_UA: \"SM-S948B-BZL3 Samsung IMS 6.0\" (list, *)\n") != NULL);
    trace_clear();
    snprintf(g_sim.mnc, sizeof(g_sim.mnc), "01");

    /* The carrier's own file wins over the list; an unusable one falls through to it. */
    fs_put("/data/ims-ua-42", "Rogers Pixel 4 QQ3A.200805.001\n");
    boot();
    CHECK_STR(g_ims_ua, "Rogers Pixel 4 QQ3A.200805.001");
    fs_put("/data/ims-ua-42", "Rogers 100% Pixel 4\n");
    app_requests_init();
    CHECK_STR(g_ims_ua, "Samsung IMS 6.0 BZL3");
    CHECK(strstr(g_trace, "log [BBE] IMS_UA: data/ims-ua-42 is not a usable User-Agent, the list is used\n"
                          "log [BBE] IMS_UA: \"Samsung IMS 6.0 BZL3\" (list, 26201)\n") != NULL);
    trace_clear();
    fs_del("/data/ims-ua-42");

    /* The network's own line with a '%' or 56 characters keeps the stock User-Agent: no fallback to the * line. */
    fs_put("/data/ims-ua", "* SM-S948B-BZL3 Samsung IMS 6.0\n"
                           "26201 Samsung %s IMS\n");
    app_requests_init();
    CHECK_STR(g_ims_ua, "");
    CHECK(strstr(g_trace, "log [BBE] IMS_UA: the list line for 26201 is not usable, stock one kept\n") != NULL);
    trace_clear();
    fs_put("/data/ims-ua", "26201 0123456789012345678901234567890123456789012345678901234X\n"
                           "* SM-S948B-BZL3 Samsung IMS 6.0\n");
    boot();
    CHECK_STR(g_ims_ua, "");

    /* An unusable * line keeps it too. */
    fs_put("/data/ims-ua", "* Samsung\tIMS\n");
    app_requests_init();
    CHECK_STR(g_ims_ua, "");
    CHECK(strstr(g_trace, "log [BBE] IMS_UA: the list line for * is not usable, stock one kept\n") != NULL);
    trace_clear();

    /* No * line and no line for the network, or no list: the stock User-Agent, nothing logged. */
    fs_put("/data/ims-ua", "25099 samsung_SM-F731B_Android14_UP1A.231005.007\n");
    app_requests_init();
    CHECK_STR(g_ims_ua, "");
    CHECK(strstr(g_trace, "IMS_UA") == NULL);
    trace_clear();
    fs_del("/data/ims-ua");
    app_requests_init();
    CHECK_STR(g_ims_ua, "");
    CHECK(strstr(g_trace, "IMS_UA") == NULL);
}

/* The shipped list (run from the repo root): well formed, one * line, no network twice, Beeline's tester string. */
static void ims_ua_shipped_list(void)
{
    FILE *f = (fopen)("pkg/data/ims-ua", "r"); /* the real file, not the fake file system */
    static char all[65536], keys[400][8];
    char line[512];
    size_t len = 0, nkeys = 0, stars = 0;

    CHECK(f != NULL);
    while (fgets(line, sizeof(line), f))
    {
        char *text;
        size_t n;

        CHECK(len + strlen(line) < sizeof(all));
        memcpy(all + len, line, strlen(line) + 1);
        len += strlen(line);
        line[strcspn(line, "\r\n")] = '\0';
        if (line[0] == '#' || line[0] == '\0')
            continue;
        text = strchr(line, ' ');
        CHECK(text != NULL);
        *text++ = '\0';
        n = strlen(line);
        CHECK(strcmp(line, "*") == 0 || ((n == 5 || n == 6) && strspn(line, "0123456789") == n));
        CHECK(ims_ua_usable(text));
        stars += strcmp(line, "*") == 0;
        for (size_t i = 0; i < nkeys; i++)
            CHECK(strcmp(keys[i], line) != 0);
        CHECK(nkeys < sizeof(keys) / sizeof(keys[0]));
        memcpy(keys[nkeys++], line, n + 1);
        if (strcmp(line, "25099") == 0)
            CHECK_STR(text, "samsung_SM-F731B_Android14_UP1A.231005.007");
    }
    fclose(f);
    CHECK(stars == 1);

    /* The loader on it: Beeline gets its line, a network without one the default. */
    env_default();
    fs_put("/data/ims-ua", all);
    snprintf(g_sim.mcc, sizeof(g_sim.mcc), "250");
    snprintf(g_sim.mnc, sizeof(g_sim.mnc), "99");
    boot();
    CHECK_STR(g_ims_ua, "samsung_SM-F731B_Android14_UP1A.231005.007");
    snprintf(g_sim.mcc, sizeof(g_sim.mcc), "001");
    snprintf(g_sim.mnc, sizeof(g_sim.mnc), "01");
    boot();
    CHECK_STR(g_ims_ua, "SM-S948B-BZL3 Samsung IMS 6.0");
}

/* ================= which requests run ================= */

static void poll_before_init_does_nothing(void)
{
    env_default();
    put_request("mode=off");
    app_requests_poll();
    app_requests_poll_busy();
    CHECK_TRACE("");
    CHECK(status_text() == NULL);
    CHECK(g_capture_n == 0);
    CHECK_STR(dial_selection_name(dial_state_selection()), "auto");
}

static void request_from_before_init_is_not_run(void)
{
    env_default();
    fs_put(T_REQUEST, "request=777\nmode=off\n");
    boot();
    CHECK_ST("request", "777");
    app_requests_poll();
    app_requests_poll_busy();
    CHECK_TRACE("");
    CHECK(!dial_state_voice_off());
    CHECK(g_capture_n == 1); /* only init's */
    /* A newer one runs. */
    put_request("mode=off");
    app_requests_poll();
    CHECK_TRACE(TURN_OFF_TRACE);
    CHECK_ST("request", "101");
}

static void handled_request_is_ignored(void)
{
    env_default();
    boot();
    do_request("knob=data-reattach:1");
    CHECK_TRACE("write_file(/data/data-reattach,on\\n)\n"
                "log [BBE] KNOB: data-reattach on\n"
                "status[idle] <Saved>\n");
    CHECK(g_capture_n == 2);
    trace_clear();
    app_requests_poll();
    app_requests_poll_busy();
    CHECK_TRACE("");
    CHECK(g_capture_n == 2);
}

static void request_without_id_is_not_run(void)
{
    env_default();
    boot();
    fs_put(T_REQUEST, "mode=off\n");
    app_requests_poll();
    app_requests_poll_busy();
    CHECK_TRACE("");
    CHECK(!dial_state_voice_off());
}

static void request_with_empty_id_is_not_run(void)
{
    env_default();
    boot();
    fs_put(T_REQUEST, "request=\nknob=data-reattach:1\n");
    app_requests_poll();
    app_requests_poll_busy();
    CHECK_TRACE("");
}

static void request_file_unreadable_is_nothing(void)
{
    env_default();
    boot();
    app_requests_poll();
    app_requests_poll_busy();
    CHECK_TRACE("");
}

static void newest_request_file_wins(void)
{
    env_default();
    boot();
    fs_put_ex("/accounts/1000/appdata/com.zsavajji.voltedomain.gen1/data/volte-domain.request",
              "request=1\nknob=force-ims-voice:1\n", 5, 0);
    fs_put_ex("/accounts/1000/appdata/com.zsavajji.voltedomain.gen2/data/volte-domain.request",
              "request=2\nknob=data-reattach:1\n", 9, 0);
    /* A link is never read, however new. */
    fs_put_ex("/accounts/1000/appdata/com.zsavajji.voltedomain.gen3/data/volte-domain.request",
              "request=3\nknob=no-cs:1\n", 20, 1);
    app_requests_poll();
    CHECK_TRACE("write_file(/data/data-reattach,on\\n)\n"
                "log [BBE] KNOB: data-reattach on\n"
                "status[idle] <Saved>\n");
    CHECK_ST("request", "2");
}

static void request_in_other_folder_is_not_read(void)
{
    env_default();
    boot();
    fs_put("/accounts/1000/shared/documents/volte-domain.request", "request=5\nmode=off\n");
    fs_put("/accounts/1000/appdata/com.other.app.gen1/data/volte-domain.request",
           "request=6\nmode=off\n");
    app_requests_poll();
    app_requests_poll_busy();
    CHECK_TRACE("");
}

static void bare_request_is_idle(void)
{
    env_default();
    boot();
    do_request("knob=data-reattach:1");
    CHECK_ST("message", "Saved");
    trace_clear();
    do_request("");
    CHECK_TRACE("status[idle] <>\n");
    CHECK_ST("request", "102");
    CHECK_ST("state", "idle");
    CHECK_ST("message", "");
    CHECK(g_capture_n == 3);
}

static void request_scans_log_once_before_acting(void)
{
    char slog[512];

    env_default();
    boot();
    slog_call(slog, sizeof(slog), 't', 3, 1);
    g_slog = slog;
    do_request("knob=data-reattach:1");
    CHECK(g_capture_n == 2);
    CHECK_ST("last_result", "connected");
    CHECK_ST("last_uri_domain", "tel:");
}

static void empty_log_keeps_last_result(void)
{
    char slog[512];

    env_default();
    slog_call(slog, sizeof(slog), 't', 4, 503);
    g_slog = slog;
    boot();
    CHECK_ST("last_result", "503 (1:223)");
    g_slog = "";
    do_request("");
    CHECK_ST("last_result", "503 (1:223)");
    CHECK_ST("last_uri_domain", "tel:");
}

/* ================= action=fetch ================= */

static void fetch_call_active(void)
{
    env_default();
    boot();
    set_call(1);
    do_request("action=fetch");
    CHECK_TRACE("status[error] <" CALL_ERROR ">\n");
}

static void fetch_download_fails(void)
{
    env_default();
    boot();
    g_refresh_rc = -1;
    do_request("action=fetch");
    CHECK_TRACE("status[applying] <Downloading the carrier list...>\n"
                "log [BBE] FETCH: carrier list requested from the settings app\n"
                "carrier_publish_refresh_list(1)\n"
                "status[error] <Download failed. Connect to Wi-Fi or switch Mobile Data on, then try "
                "again>\n");
}

static void fetch_succeeds(void)
{
    env_default();
    boot();
    do_request("action=fetch");
    CHECK_TRACE(FETCH_TRACE_OK);
    CHECK_ST("state", "applying");
}

static void fetch_with_a_positive_result_succeeds(void)
{
    env_default();
    boot();
    g_refresh_rc = 3;
    do_request("action=fetch");
    CHECK_TRACE(FETCH_TRACE_OK);
}

static void fetch_comes_before_mode(void)
{
    env_default();
    boot();
    do_request("mode=tel\naction=fetch");
    CHECK_TRACE(FETCH_TRACE_OK);
    CHECK_STR(dial_selection_name(dial_state_selection()), "auto");
}

/* ================= action=restart ================= */

static void restart_call_active(void)
{
    env_default();
    boot();
    set_call(1);
    do_request("action=restart");
    CHECK_TRACE("status[error] <" CALL_ERROR ">\n");
}

static void restart_voice_off(void)
{
    env_default();
    fs_put("/data/dial-auto", "42 forced\n");
    g_db_present = 0;
    boot();
    do_request("action=restart");
    CHECK_TRACE("status[error] <VoLTE is off. Choose Automatic or a format and tap Apply to turn it on>\n");
}

static void restart_without_carrier_list_fetches(void)
{
    env_default();
    g_db_present = 0;
    boot();
    do_request("action=restart");
    CHECK_TRACE("log [BBE] RESTART_IMS: requested from the settings app\n" FETCH_TRACE_OK);
}

static void restart_without_carrier_list_download_fails(void)
{
    env_default();
    g_db_present = 0;
    g_refresh_rc = -1;
    boot();
    do_request("action=restart");
    CHECK_TRACE("log [BBE] RESTART_IMS: requested from the settings app\n"
                "status[applying] <Downloading the carrier list...>\n"
                "log [BBE] FETCH: carrier list requested from the settings app\n"
                "carrier_publish_refresh_list(1)\n"
                "status[error] <Download failed. Connect to Wi-Fi or switch Mobile Data on, then try "
                "again>\n");
}

static void restart_normal(void)
{
    env_default();
    boot();
    do_request("action=restart");
    CHECK_TRACE("log [BBE] RESTART_IMS: requested from the settings app\n"
                "write_file_replace(/data/dial-modes,42 tel\\n)\n"
                "ims_dca_write(mode=tel,domain=)\n"
                "ims_dca_push\n" APPLY_TAIL("IMS restarted"));
    CHECK_FILE("/data/dial-modes", "42 tel\n");
    CHECK_FILE("/data/dial-auto", NULL);
    CHECK_ST("state", "idle");
    CHECK_ST("message", "IMS restarted");
}

static void restart_keeps_stored_mode_and_selection(void)
{
    env_default();
    fs_put("/data/dial-modes", "42 sip-imsi\n");
    fs_put("/data/dial-auto", "42 manual\n");
    boot();
    do_request("action=restart");
    CHECK_TRACE("log [BBE] RESTART_IMS: requested from the settings app\n"
                "write_file_replace(/data/dial-modes,42 sip-imsi\\n)\n"
                "ims_dca_write(mode=sip-imsi,domain=)\n"
                "ims_dca_push\n" APPLY_TAIL("IMS restarted"));
    CHECK_FILE("/data/dial-auto", "42 manual\n");
}

static void restart_reconnect_fails(void)
{
    env_default();
    boot();
    g_reconnect_ok = 0;
    do_request("action=restart");
    CHECK_TRACE("log [BBE] RESTART_IMS: requested from the settings app\n"
                "write_file_replace(/data/dial-modes,42 tel\\n)\n"
                "ims_dca_write(mode=tel,domain=)\n"
                "ims_dca_push\n"
                "status[applying] <Restarting IMS...>\n"
                "ims_registration_reset_radio_budget\n"
                "ims_registration_reconnect\n"
                "status[error] <IMS did not connect>\n");
}

static void restart_push_fails(void)
{
    env_default();
    boot();
    g_push_rc = 1;
    do_request("action=restart");
    CHECK_TRACE("log [BBE] RESTART_IMS: requested from the settings app\n"
                "write_file_replace(/data/dial-modes,42 tel\\n)\n"
                "ims_dca_write(mode=tel,domain=)\n"
                "ims_dca_push\n"
                "status[error] <Could not load the new config (dca failed)>\n");
}

static void restart_without_carrier_id_stores_nothing(void)
{
    env_default();
    g_fake_carrier = -1;
    boot();
    do_request("action=restart");
    CHECK_TRACE("log [BBE] RESTART_IMS: requested from the settings app\n"
                "ims_dca_write(mode=tel,domain=)\n"
                "ims_dca_push\n" APPLY_TAIL("IMS restarted"));
}

/* ================= mode=tel | sip-imsi | sip-learned ================= */

static void mode_env(void)
{
    env_default();
    fs_put("/data/learned-domains", "42 ims.telekom.de\n");
    boot();
}

static void mode_unknown(void)
{
    mode_env();
    do_request("mode=bogus");
    CHECK_TRACE("status[error] <Unknown dial mode>\n");
    CHECK_STR(dial_selection_name(dial_state_selection()), "auto");
    CHECK_STR(dial_format_name(dial_state_format()), "tel");
}

static void mode_unknown_before_call_check(void)
{
    mode_env();
    set_call(1);
    do_request("mode=bogus");
    CHECK_TRACE("status[error] <Unknown dial mode>\n");
}

static void mode_sip_learned_equals_imsi(void)
{
    env_default();
    boot(); /* no learned domain in the log: the IMSI domain stands in for it */
    do_request("mode=sip-learned");
    CHECK_TRACE("status[error] <The learned domain is the IMSI domain: use sip-imsi>\n");
    CHECK_STR(dial_selection_name(dial_state_selection()), "auto");
    CHECK_STR(dial_format_name(dial_state_format()), "tel");
}

static void mode_call_active(void)
{
    mode_env();
    set_call(1);
    do_request("mode=sip-imsi");
    CHECK_TRACE("status[error] <" CALL_ERROR ">\n");
    CHECK_STR(dial_selection_name(dial_state_selection()), "auto");
    CHECK_STR(dial_format_name(dial_state_format()), "tel");
    CHECK_FILE("/data/dial-auto", NULL);
}

static void mode_tel(void)
{
    mode_env();
    do_request("mode=tel");
    CHECK_TRACE("write_file_replace(/data/dial-auto,42 manual\\n)\n"
                "write_file_replace(/data/dial-modes,42 tel\\n)\n"
                "ims_dca_write(mode=tel,domain=)\n"
                "ims_dca_push\n" APPLY_TAIL("Applied"));
    CHECK_STR(dial_format_name(dial_state_format()), "tel");
    CHECK_STR(dial_state_home_domain(), "");
    CHECK(g_ims_patch_home_domain == 0);
    CHECK_STR(dial_selection_name(dial_state_selection()), "manual");
    CHECK_ST("selection", "manual");
    CHECK_ST("auto_state", "testing");
    CHECK_ST("mode", "tel");
    CHECK_ST("message", "Applied");
}

static void mode_sip_imsi(void)
{
    mode_env();
    do_request("mode=sip-imsi");
    CHECK_TRACE("write_file_replace(/data/dial-auto,42 manual\\n)\n"
                "write_file_replace(/data/dial-modes,42 sip-imsi\\n)\n"
                "ims_dca_write(mode=sip-imsi,domain=)\n"
                "ims_dca_push\n" APPLY_TAIL("Applied"));
    CHECK_STR(dial_format_name(dial_state_format()), "sip-imsi");
    CHECK_STR(dial_state_home_domain(), "");
    CHECK(g_ims_patch_home_domain == 0);
}

static void mode_sip_learned(void)
{
    mode_env();
    do_request("mode=sip-learned");
    CHECK_TRACE("write_file_replace(/data/dial-auto,42 manual\\n)\n"
                "write_file_replace(/data/dial-modes,42 sip-learned\\n)\n"
                "ims_dca_write(mode=sip-learned,domain=ims.telekom.de)\n"
                "ims_dca_push\n" APPLY_TAIL("Applied"));
    CHECK_STR(dial_format_name(dial_state_format()), "sip-learned");
    CHECK_STR(dial_state_home_domain(), "ims.telekom.de");
    CHECK(g_ims_patch_home_domain == 1);
    CHECK_ST("learned_domain", "ims.telekom.de");
}

static void mode_back_from_sip_learned_clears_global(void)
{
    mode_env();
    do_request("mode=sip-learned");
    CHECK(g_ims_patch_home_domain == 1);
    do_request("mode=tel");
    CHECK(g_ims_patch_home_domain == 0);
    CHECK_FILE("/data/dial-modes", "42 tel\n");
}

static void mode_apply_resets_confirmed_and_failed(void)
{
    env_default();
    fs_put("/data/learned-domains", "42 ims.telekom.de\n");
    fs_put("/data/dial-auto", "42 ok\n7 manual\n");
    boot();
    CHECK_ST("auto_state", "confirmed");
    do_request("mode=sip-imsi");
    CHECK_ST("auto_state", "testing");
    CHECK_ST("selection", "manual");
    CHECK_FILE("/data/dial-auto", "7 manual\n42 manual\n");
}

static void mode_apply_keeps_other_carriers_dial_modes(void)
{
    env_default();
    fs_put("/data/dial-modes", "7 sip-imsi\n42 sip-imsi\n9 tel\n");
    boot();
    do_request("mode=tel");
    CHECK_FILE("/data/dial-modes", "7 sip-imsi\n9 tel\n42 tel\n");
}

static void mode_push_fails(void)
{
    mode_env();
    g_push_rc = 1;
    do_request("mode=sip-imsi");
    CHECK_TRACE("write_file_replace(/data/dial-auto,42 manual\\n)\n"
                "write_file_replace(/data/dial-modes,42 sip-imsi\\n)\n"
                "ims_dca_write(mode=sip-imsi,domain=)\n"
                "ims_dca_push\n"
                "status[error] <Could not load the new config (dca failed)>\n");
    /* The mode and the selection stay changed. */
    CHECK_STR(dial_format_name(dial_state_format()), "sip-imsi");
    CHECK_STR(dial_selection_name(dial_state_selection()), "manual");
}

static void mode_reconnect_fails(void)
{
    mode_env();
    g_reconnect_ok = 0;
    do_request("mode=sip-imsi");
    CHECK_TRACE("write_file_replace(/data/dial-auto,42 manual\\n)\n"
                "write_file_replace(/data/dial-modes,42 sip-imsi\\n)\n"
                "ims_dca_write(mode=sip-imsi,domain=)\n"
                "ims_dca_push\n"
                "status[applying] <Restarting IMS...>\n"
                "ims_registration_reset_radio_budget\n"
                "ims_registration_reconnect\n"
                "status[error] <IMS did not connect>\n");
}

static void mode_reconnect_fails_and_voice_turned_off_meanwhile(void)
{
    mode_env();
    g_reconnect_ok = 0;
    g_reconnect_hook = hook_mode_off;
    do_request("mode=tel");
    CHECK_TRACE("write_file_replace(/data/dial-auto,42 manual\\n)\n"
                "write_file_replace(/data/dial-modes,42 tel\\n)\n"
                "ims_dca_write(mode=tel,domain=)\n"
                "ims_dca_push\n"
                "status[applying] <Restarting IMS...>\n"
                "ims_registration_reset_radio_budget\n"
                "ims_registration_reconnect\n" TURN_OFF_TRACE);
    CHECK_ST("message", "VoLTE is off; calls use 3G or 2G");
    CHECK_FILE("/data/dial-auto", "42 forced\n");
}

static void mode_reconnect_ok_but_voice_turned_off_meanwhile(void)
{
    /* A success leaves the off status alone too. */
    mode_env();
    g_reconnect_hook = hook_mode_off;
    do_request("mode=tel");
    CHECK_TRACE("write_file_replace(/data/dial-auto,42 manual\\n)\n"
                "write_file_replace(/data/dial-modes,42 tel\\n)\n"
                "ims_dca_write(mode=tel,domain=)\n"
                "ims_dca_push\n"
                "status[applying] <Restarting IMS...>\n"
                "ims_registration_reset_radio_budget\n"
                "ims_registration_reconnect\n" TURN_OFF_TRACE);
    CHECK(dial_state_voice_off());
}

static void mode_beats_knob_and_debug(void)
{
    mode_env();
    do_request("mode=tel\nknob=data-reattach:1\ndebug=1");
    CHECK_TRACE("write_file_replace(/data/dial-auto,42 manual\\n)\n"
                "write_file_replace(/data/dial-modes,42 tel\\n)\n"
                "ims_dca_write(mode=tel,domain=)\n"
                "ims_dca_push\n" APPLY_TAIL("Applied"));
}

static void mode_without_carrier_id(void)
{
    env_default();
    g_fake_carrier = -1;
    boot();
    do_request("mode=sip-imsi");
    CHECK_TRACE("ims_dca_write(mode=sip-imsi,domain=)\n"
                "ims_dca_push\n" APPLY_TAIL("Applied"));
    CHECK_STR(dial_format_name(dial_state_format()), "sip-imsi");
    CHECK_STR(dial_selection_name(dial_state_selection()), "manual");
}

/* ================= mode=off ================= */

static void mode_off(void)
{
    env_default();
    fs_put("/data/dial-modes", "42 sip-imsi\n");
    boot();
    do_request("mode=off");
    CHECK_TRACE(TURN_OFF_TRACE);
    CHECK(dial_state_voice_off());
    CHECK_STR(dial_selection_name(dial_state_selection()), "off");
    CHECK_ST("selection", "off");
    CHECK_ST("auto_state", "testing");
    CHECK_ST("message", "VoLTE is off; calls use 3G or 2G");
    CHECK_STR(dial_format_name(dial_state_format()), "sip-imsi"); /* the format stays */
    CHECK_FILE("/data/dial-modes", "42 sip-imsi\n");
}

static void mode_off_call_active(void)
{
    env_default();
    boot();
    set_call(1);
    do_request("mode=off");
    CHECK_TRACE("status[error] <" CALL_ERROR ">\n");
    CHECK(!dial_state_voice_off());
    CHECK_FILE("/data/dial-auto", NULL);
}

static void mode_off_without_carrier_id(void)
{
    env_default();
    g_fake_carrier = -1;
    boot();
    do_request("mode=off");
    CHECK_TRACE("log [BBE] VOLTE_OFF: turned off in the settings app; calls use 3G or 2G\n"
                "ims_service_stop\n"
                "status[idle] <VoLTE is off; calls use 3G or 2G>\n");
    CHECK(dial_state_voice_off());
}

static void mode_off_saves_forced_even_when_confirmed(void)
{
    env_default();
    fs_put("/data/dial-auto", "42 ok\n");
    boot();
    do_request("mode=off");
    CHECK_FILE("/data/dial-auto", "42 forced\n");
    CHECK_ST("auto_state", "confirmed");
}

/* ================= mode=auto ================= */

static void mode_auto_when_on(void)
{
    env_default();
    fs_put("/data/dial-auto", "42 manual\n");
    boot();
    do_request("mode=auto");
    CHECK_TRACE("write_file_replace(/data/dial-auto,42 auto\\n)\n"
                "status[idle] <Automatic selection on>\n");
    CHECK_STR(dial_selection_name(dial_state_selection()), "auto");
    CHECK_ST("selection", "auto");
    CHECK_ST("auto_state", "testing");
}

static void mode_auto_resets_confirmed_and_failed(void)
{
    env_default();
    fs_put("/data/dial-auto", "42 ok\n");
    boot();
    do_request("mode=auto");
    CHECK_FILE("/data/dial-auto", "42 auto\n");
    CHECK_ST("auto_state", "testing");
}

static void mode_auto_clears_failed_letters(void)
{
    env_default();
    fs_put("/data/dial-auto", "42 auto-t\n");
    boot();
    do_request("mode=auto");
    CHECK_FILE("/data/dial-auto", "42 auto\n");
}

static void mode_auto_when_off_by_user(void)
{
    env_default();
    fs_put("/data/dial-auto", "42 forced\n");
    boot();
    CHECK(dial_state_voice_off());
    do_request("mode=auto");
    CHECK_TRACE("write_file_replace(/data/dial-auto,42 auto\\n)\n"
                "status[applying] <Turning VoLTE back on...>\n"
                "ims_registration_reset_radio_budget\n"
                "ims_registration_reconnect\n"
                "status[idle] <VoLTE is back on>\n");
    CHECK(!dial_state_voice_off());
    CHECK_ST("message", "VoLTE is back on");
}

static void mode_auto_when_off_by_network(void)
{
    env_default();
    fs_put("/data/dial-auto", "42 off\n");
    boot();
    CHECK(dial_state_voice_off());
    do_request("mode=auto");
    CHECK_TRACE("write_file_replace(/data/dial-auto,42 auto\\n)\n"
                "status[applying] <Turning VoLTE back on...>\n"
                "ims_registration_reset_radio_budget\n"
                "ims_registration_reconnect\n"
                "status[idle] <VoLTE is back on>\n");
    CHECK(!dial_state_voice_off());
}

static void mode_auto_when_off_reconnect_fails(void)
{
    env_default();
    fs_put("/data/dial-auto", "42 forced\n");
    boot();
    g_reconnect_ok = 0;
    do_request("mode=auto");
    CHECK_TRACE("write_file_replace(/data/dial-auto,42 auto\\n)\n"
                "status[applying] <Turning VoLTE back on...>\n"
                "ims_registration_reset_radio_budget\n"
                "ims_registration_reconnect\n"
                "status[error] <IMS did not connect>\n");
    CHECK(!dial_state_voice_off());
}

static void mode_auto_when_off_reconnect_fails_and_turned_off_again(void)
{
    env_default();
    fs_put("/data/dial-auto", "42 forced\n");
    boot();
    g_reconnect_ok = 0;
    g_reconnect_hook = hook_mode_off;
    do_request("mode=auto");
    CHECK_TRACE("write_file_replace(/data/dial-auto,42 auto\\n)\n"
                "status[applying] <Turning VoLTE back on...>\n"
                "ims_registration_reset_radio_budget\n"
                "ims_registration_reconnect\n" TURN_OFF_TRACE);
    CHECK(dial_state_voice_off());
}

static void mode_auto_when_off_reconnect_ok_and_turned_off_again(void)
{
    env_default();
    fs_put("/data/dial-auto", "42 forced\n");
    boot();
    g_reconnect_hook = hook_mode_off;
    do_request("mode=auto");
    CHECK_TRACE("write_file_replace(/data/dial-auto,42 auto\\n)\n"
                "status[applying] <Turning VoLTE back on...>\n"
                "ims_registration_reset_radio_budget\n"
                "ims_registration_reconnect\n" TURN_OFF_TRACE);
    CHECK(dial_state_voice_off());
}

static void mode_auto_allowed_during_call(void)
{
    env_default();
    fs_put("/data/dial-auto", "42 manual\n");
    boot();
    set_call(1);
    do_request("mode=auto");
    CHECK_TRACE("write_file_replace(/data/dial-auto,42 auto\\n)\n"
                "status[idle] <Automatic selection on>\n");
}

static void mode_auto_clears_note_only_when_it_was_off(void)
{
    /* A refused tel call with the other formats already refused turns VoLTE off with a note. */
    char slog[512];

    env_default();
    fs_put("/data/dial-auto", "42 auto-ti\n");
    boot();
    slog_call(slog, sizeof(slog), 't', 5, 503);
    g_slog = slog;
    app_requests_phone_changed();
    app_requests_poll();
    CHECK(dial_state_voice_off());
    CHECK_ST("auto_note",
             "Network refused every dial format; VoLTE is off on this network and calls use 3G or 2G");
    do_request("mode=auto");
    CHECK_ST("auto_note", "");
    CHECK(!dial_state_voice_off());

    /* On and confirmed: the note stays. */
    slog_call(slog, sizeof(slog), 't', 6, 1);
    app_requests_phone_changed();
    app_requests_poll();
    CHECK_ST("auto_note", "Calls connect with tel");
    do_request("mode=auto");
    CHECK_ST("auto_note", "Calls connect with tel");
    CHECK_ST("message", "Automatic selection on");
}

/* ================= knobs ================= */

typedef struct
{
    const char *name;
    int per_carrier;
    const char *file;      /* flag file for carrier 42 */
    int blocked_by_call;
    int *global;           /* what the daemon reads, or NULL */
    int needs_epdg;
    const char *on_trace;  /* turning it on, VoLTE on */
    const char *off_trace; /* turning it off, the file there */
    const char *off_voice; /* turning it on while VoLTE is off */
} knob_row_t;

static const knob_row_t g_knob_rows[] = {
    {"force-ims-voice", 0, "/data/force-ims-voice", 0, &g_force_ims_voice, 0,
     "write_file(/data/force-ims-voice,on\\n)\n"
     "log [BBE] KNOB: force-ims-voice on\n"
     "status[idle] <Saved>\n",
     "unlink(/data/force-ims-voice)\n"
     "log [BBE] KNOB: force-ims-voice off\n"
     "status[idle] <Saved; the phone drops the flag at its next network update>\n",
     "write_file(/data/force-ims-voice,on\\n)\n"
     "log [BBE] KNOB: force-ims-voice on\n"
     "status[idle] <Saved>\n"},
    {"rtcp-bw", 1, "/data/rtcp-bw-42", 1, &g_ims_patch_rtcp_bw, 0,
     "write_file(/data/rtcp-bw-42,on\\n)\n"
     "log [BBE] KNOB: rtcp-bw on\n" RESTART_TAIL,
     "unlink(/data/rtcp-bw-42)\n"
     "log [BBE] KNOB: rtcp-bw off\n" RESTART_TAIL,
     "write_file(/data/rtcp-bw-42,on\\n)\n"
     "log [BBE] KNOB: rtcp-bw on\n"
     "status[idle] <Saved; applies when VoLTE is on>\n"},
    {"no-cs", 1, "/data/no-cs-42", 1, NULL, 0,
     "write_file(/data/no-cs-42,on\\n)\n"
     "log [BBE] KNOB: no-cs on\n"
     "ims_dca_write(mode=tel,domain=)\n"
     "ims_dca_push\n" RESTART_TAIL,
     "unlink(/data/no-cs-42)\n"
     "log [BBE] KNOB: no-cs off\n"
     "ims_dca_write(mode=tel,domain=)\n"
     "ims_dca_push\n" RESTART_TAIL,
     "write_file(/data/no-cs-42,on\\n)\n"
     "log [BBE] KNOB: no-cs on\n"
     "ims_dca_write(mode=tel,domain=)\n"
     "ims_dca_push\n"
     "status[idle] <Saved; applies when VoLTE is on>\n"},
    {"data-reattach", 0, "/data/data-reattach", 0, NULL, 0,
     "write_file(/data/data-reattach,on\\n)\n"
     "log [BBE] KNOB: data-reattach on\n"
     "status[idle] <Saved>\n",
     "unlink(/data/data-reattach)\n"
     "log [BBE] KNOB: data-reattach off\n"
     "status[idle] <Saved>\n",
     "write_file(/data/data-reattach,on\\n)\n"
     "log [BBE] KNOB: data-reattach on\n"
     "status[idle] <Saved>\n"},
    {"gps-release", 0, "/data/gps-release", 0, NULL, 0,
     "write_file(/data/gps-release,on\\n)\n"
     "log [BBE] KNOB: gps-release on\n"
     "status[idle] <Saved>\n",
     "unlink(/data/gps-release)\n"
     "log [BBE] KNOB: gps-release off\n"
     "status[idle] <Saved>\n",
     "write_file(/data/gps-release,on\\n)\n"
     "log [BBE] KNOB: gps-release on\n"
     "status[idle] <Saved>\n"},
    {"ims-without-data", 0, "/data/ims-without-data", 1, NULL, 0,
     "write_file(/data/ims-without-data,on\\n)\n"
     "log [BBE] KNOB: ims-without-data on\n"
     "status[applying] <Saved; restarting VoLTE...>\n"
     "lifecycle_request_restart\n",
     "unlink(/data/ims-without-data)\n"
     "log [BBE] KNOB: ims-without-data off\n"
     "status[applying] <Saved; restarting VoLTE...>\n"
     "lifecycle_request_restart\n",
     "write_file(/data/ims-without-data,on\\n)\n"
     "log [BBE] KNOB: ims-without-data on\n"
     "status[applying] <Saved; restarting VoLTE...>\n"
     "lifecycle_request_restart\n"},
    {"sms-over-ims", 0, "/data/sms-over-ims", 1, NULL, 0,
     "write_file(/data/sms-over-ims,on\\n)\n"
     "log [BBE] KNOB: sms-over-ims on\n"
     "ims_dca_write(mode=tel,domain=)\n"
     "ims_dca_push\n" RESTART_TAIL,
     "unlink(/data/sms-over-ims)\n"
     "log [BBE] KNOB: sms-over-ims off\n"
     "ims_dca_write(mode=tel,domain=)\n"
     "ims_dca_push\n" RESTART_TAIL,
     "write_file(/data/sms-over-ims,on\\n)\n"
     "log [BBE] KNOB: sms-over-ims on\n"
     "ims_dca_write(mode=tel,domain=)\n"
     "ims_dca_push\n"
     "status[idle] <Saved; applies when VoLTE is on>\n"},
    {"wifi-calling", 0, "/data/wifi-calling", 1, NULL, 1,
     "write_file(/data/wifi-calling,on\\n)\n"
     "log [BBE] KNOB: wifi-calling on\n"
     "unlink(/var/tmp/bb10-volte/epdg-silent)\n"
     "status[applying] <Saved; restarting VoLTE...>\n"
     "lifecycle_request_restart\n",
     "unlink(/data/wifi-calling)\n"
     "log [BBE] KNOB: wifi-calling off\n"
     "unlink(/var/tmp/bb10-volte/epdg-silent)\n"
     "status[applying] <Saved; restarting VoLTE...>\n"
     "lifecycle_request_restart\n",
     "write_file(/data/wifi-calling,on\\n)\n"
     "log [BBE] KNOB: wifi-calling on\n"
     "unlink(/var/tmp/bb10-volte/epdg-silent)\n"
     "status[applying] <Saved; restarting VoLTE...>\n"
     "lifecycle_request_restart\n"},
    {"ims-signalling", 1, "/data/ims-signalling-42", 1, NULL, 0,
     "write_file(/data/ims-signalling-42,on\\n)\n"
     "log [BBE] KNOB: ims-signalling on\n"
     "status[applying] <Saved; restarting VoLTE...>\n"
     "lifecycle_request_restart\n",
     "unlink(/data/ims-signalling-42)\n"
     "log [BBE] KNOB: ims-signalling off\n"
     "status[applying] <Saved; restarting VoLTE...>\n"
     "lifecycle_request_restart\n",
     "write_file(/data/ims-signalling-42,on\\n)\n"
     "log [BBE] KNOB: ims-signalling on\n"
     "status[applying] <Saved; restarting VoLTE...>\n"
     "lifecycle_request_restart\n"},
};
#define KNOB_ROWS ((int)(sizeof(g_knob_rows) / sizeof(g_knob_rows[0])))

#define ROW (&g_knob_rows[g_row])

static void knob_env(void)
{
    env_default();
    if (ROW->needs_epdg)
        g_fake_epdg_gw = 1;
}

static void knob_request(const char *name, int on)
{
    char body[96];

    snprintf(body, sizeof(body), "knob=%s:%d", name, on);
    do_request(body);
}

static void knob_turned_on(void)
{
    knob_env();
    boot();
    knob_request(ROW->name, 1);
    CHECK_TRACE(ROW->on_trace);
    CHECK_FILE(ROW->file, "on\n");
    if (ROW->global)
        CHECK(*ROW->global == 1);
    CHECK_STR(dial_selection_name(dial_state_selection()), "auto");
    CHECK(strstr(st("knobs"), ROW->name) != NULL);
}

static void knob_turned_off(void)
{
    knob_env();
    fs_put(ROW->file, "on\n");
    boot();
    if (ROW->global)
        *ROW->global = 1;
    knob_request(ROW->name, 0);
    CHECK_TRACE(ROW->off_trace);
    CHECK(fs_get(ROW->file) == NULL);
    if (ROW->global)
        CHECK(*ROW->global == 0);
}

static void knob_listed_in_status_after_change(void)
{
    char want[64];

    knob_env();
    boot();
    knob_request(ROW->name, 1);
    snprintf(want, sizeof(want), "%s:1", ROW->name);
    CHECK(strstr(st("knobs"), want) != NULL);
}

static void knob_already_on(void)
{
    knob_env();
    fs_put(ROW->file, "on\n");
    boot();
    if (ROW->global)
        *ROW->global = 1;
    knob_request(ROW->name, 1);
    CHECK_TRACE("status[idle] <No change>\n");
    CHECK_FILE(ROW->file, "on\n");
    if (ROW->global)
        CHECK(*ROW->global == 1);
}

static void knob_already_off(void)
{
    knob_env();
    boot();
    knob_request(ROW->name, 0);
    CHECK_TRACE("status[idle] <No change>\n");
    CHECK(fs_get(ROW->file) == NULL);
}

static void knob_no_change_beats_call_check(void)
{
    knob_env();
    boot();
    set_call(1);
    knob_request(ROW->name, 0);
    CHECK_TRACE("status[idle] <No change>\n");
}

static void knob_on_during_call(void)
{
    knob_env();
    boot();
    set_call(1);
    knob_request(ROW->name, 1);
    if (ROW->blocked_by_call)
    {
        CHECK_TRACE("status[error] <" CALL_ERROR ">\n");
        CHECK(fs_get(ROW->file) == NULL);
        if (ROW->global)
            CHECK(*ROW->global == 0);
    }
    else
    {
        CHECK_TRACE(ROW->on_trace);
        CHECK_FILE(ROW->file, "on\n");
    }
}

static void knob_off_during_call(void)
{
    knob_env();
    fs_put(ROW->file, "on\n");
    boot();
    if (ROW->global)
        *ROW->global = 1;
    set_call(1);
    knob_request(ROW->name, 0);
    if (ROW->blocked_by_call)
    {
        CHECK_TRACE("status[error] <" CALL_ERROR ">\n");
        CHECK_FILE(ROW->file, "on\n");
        if (ROW->global)
            CHECK(*ROW->global == 1);
    }
    else
    {
        CHECK_TRACE(ROW->off_trace);
        CHECK(fs_get(ROW->file) == NULL);
    }
}

static void knob_without_carrier_id(void)
{
    knob_env();
    g_fake_carrier = -1;
    g_fake_epdg_gw = 0;
    boot();
    knob_request(ROW->name, 1);
    if (ROW->per_carrier || ROW->needs_epdg)
    {
        CHECK_TRACE(ROW->needs_epdg ? "status[error] <Wi-Fi calling is not offered: no ePDG gateway found for this network>\n"
                                    : "status[error] <Carrier not known yet>\n");
        CHECK(fs_get(ROW->file) == NULL);
        CHECK(fs_get("/data/rtcp-bw--1") == NULL && fs_get("/data/no-cs--1") == NULL);
    }
    else
    {
        CHECK_TRACE(ROW->on_trace);
        CHECK_FILE(ROW->file, "on\n");
    }
}

static void knob_with_carrier_zero(void)
{
    knob_env();
    g_fake_carrier = 0;
    g_fake_epdg_gw = 0;
    boot();
    knob_request(ROW->name, 1);
    if (ROW->per_carrier || ROW->needs_epdg)
        CHECK_TRACE(ROW->needs_epdg ? "status[error] <Wi-Fi calling is not offered: no ePDG gateway found for this network>\n"
                                    : "status[error] <Carrier not known yet>\n");
    else
        CHECK_TRACE(ROW->on_trace);
}

static void knob_while_voice_off(void)
{
    knob_env();
    fs_put("/data/dial-auto", "42 forced\n");
    boot();
    knob_request(ROW->name, 1);
    CHECK_TRACE(ROW->off_voice);
    CHECK_FILE(ROW->file, "on\n");
    if (ROW->global)
        CHECK(*ROW->global == 1);
}

static void knob_while_voice_off_by_network(void)
{
    knob_env();
    fs_put("/data/dial-auto", "42 off\n");
    boot();
    knob_request(ROW->name, 1);
    CHECK_TRACE(ROW->off_voice);
}

static void knob_flag_cannot_be_written(void)
{
    char want[256];

    knob_env();
    boot();
    g_write_fail = "/data/";
    knob_request(ROW->name, 1);
    snprintf(want, sizeof(want),
             "write_file FAILED(%s,on\\n)\nstatus[error] <Could not save the setting>\n", ROW->file);
    CHECK_TRACE(want);
    CHECK(fs_get(ROW->file) == NULL);
    if (ROW->global)
        CHECK(*ROW->global == 0);
}

static void knob_flag_cannot_be_removed(void)
{
    char want[256];

    knob_env();
    fs_put(ROW->file, "on\n");
    boot();
    g_unlink_fail = 1;
    knob_request(ROW->name, 0);
    snprintf(want, sizeof(want), "unlink(%s)\nstatus[error] <Could not save the setting>\n", ROW->file);
    CHECK_TRACE(want);
    CHECK_FILE(ROW->file, "on\n");
}

static void knob_dca_push_fails(void)
{
    knob_env();
    boot();
    g_push_rc = 1;
    knob_request(ROW->name, 1);
    if (strcmp(ROW->name, "no-cs") == 0 || strcmp(ROW->name, "sms-over-ims") == 0)
    {
        char want[512];

        snprintf(want, sizeof(want),
                 "write_file(%s,on\\n)\nlog [BBE] KNOB: %s on\n"
                 "ims_dca_write(mode=tel,domain=)\nims_dca_push\n"
                 "status[error] <Could not apply the setting>\n",
                 ROW->file, ROW->name);
        CHECK_TRACE(want);
        CHECK_FILE(ROW->file, "on\n"); /* the flag stays */
    }
    else
        CHECK_TRACE(ROW->on_trace); /* the others never push */
}

static void knob_reconnect_fails(void)
{
    knob_env();
    boot();
    g_reconnect_ok = 0;
    knob_request(ROW->name, 1);
    if (strcmp(ROW->name, "rtcp-bw") == 0 || strcmp(ROW->name, "no-cs") == 0 ||
        strcmp(ROW->name, "sms-over-ims") == 0)
    {
        char want[768];
        const char *dca = strcmp(ROW->name, "rtcp-bw") == 0
                              ? ""
                              : "ims_dca_write(mode=tel,domain=)\nims_dca_push\n";

        snprintf(want, sizeof(want),
                 "write_file(%s,on\\n)\nlog [BBE] KNOB: %s on\n%s"
                 "status[applying] <Restarting IMS...>\nims_registration_reset_radio_budget\n"
                 "ims_registration_reconnect\nstatus[error] <IMS did not connect>\n",
                 ROW->file, ROW->name, dca);
        CHECK_TRACE(want);
    }
    else
        CHECK_TRACE(ROW->on_trace);
}

static void knob_reconnect_fails_and_turned_off_meanwhile(void)
{
    knob_env();
    boot();
    g_reconnect_ok = 0;
    g_reconnect_hook = hook_mode_off;
    knob_request(ROW->name, 1);
    if (strcmp(ROW->name, "rtcp-bw") == 0 || strcmp(ROW->name, "no-cs") == 0 ||
        strcmp(ROW->name, "sms-over-ims") == 0)
    {
        CHECK_ST("message", "VoLTE is off; calls use 3G or 2G");
        CHECK_ST("state", "idle");
        CHECK(dial_state_voice_off());
    }
    else
        CHECK_TRACE(ROW->on_trace);
}

static void knob_reconnect_ok_and_turned_off_meanwhile(void)
{
    knob_env();
    boot();
    g_reconnect_hook = hook_mode_off;
    knob_request("rtcp-bw", 1);
    CHECK_ST("message", "VoLTE is off; calls use 3G or 2G");
    CHECK_ST("state", "idle");
    CHECK(dial_state_voice_off());
}

/* ---- knob names and values ---- */

static void knob_bad_requests(void)
{
    static const char *bad[] = {"knob=bogus:1", "knob=rtcp-bw:2", "knob=rtcp-bw:", "knob=rtcp-bw",
                                "knob=:1",      "knob=force-ims-voice:on", "knob=force-ims-voice:01",
                                "knob=force-ims-voice", "knob=dns", "knob=RTCP-BW:1",
                                "knob=rtcp-bw:1:1"};
    size_t i;

    env_default();
    boot();
    for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
    {
        do_request(bad[i]);
        CHECK_TRACE("status[error] <Unknown setting>\n");
        trace_clear();
    }
    CHECK(fs_get("/data/rtcp-bw-42") == NULL && fs_get("/data/force-ims-voice") == NULL);
}

static void knob_unknown_name_before_carrier_check(void)
{
    env_default();
    g_fake_carrier = -1;
    boot();
    do_request("knob=bogus:1");
    CHECK_TRACE("status[error] <Unknown setting>\n");
}

static void knob_bad_value_before_call_check(void)
{
    env_default();
    boot();
    set_call(1);
    do_request("knob=no-cs:2");
    CHECK_TRACE("status[error] <Unknown setting>\n");
}

static void knob_wifi_refused_without_epdg(void)
{
    env_default();
    boot();
    do_request("knob=wifi-calling:1");
    CHECK_TRACE("status[error] <Wi-Fi calling is not offered: no ePDG gateway found for this network>\n");
    CHECK(fs_get("/data/wifi-calling") == NULL);
    CHECK(strstr(st("knobs"), "wifi-calling") == NULL);
    /* Off is refused the same way, even with the flag left over. */
    fs_put("/data/wifi-calling", "on\n");
    trace_clear();
    do_request("knob=wifi-calling:0");
    CHECK_TRACE("status[error] <Wi-Fi calling is not offered: no ePDG gateway found for this network>\n");
    CHECK_FILE("/data/wifi-calling", "on\n");
}

static void knob_signalling_hidden_for_hand_written_profile(void)
{
    /* The flag goes only into profiles built on the phone; a hand-written one decides by itself. */
    env_default();
    fs_put("/data/carrier-42-volte.xml", "<x/>");
    boot();
    CHECK(strstr(st("knobs"), "ims-signalling") == NULL);
    do_request("knob=ims-signalling:1");
    CHECK(fs_get("/data/ims-signalling-42") == NULL);
    CHECK_ST("state", "error");
}

static void knob_wifi_available_with_gateway(void)
{
    env_default();
    g_fake_epdg_gw = 1;
    boot();
    CHECK_ST("knobs", "force-ims-voice:0,rtcp-bw:0,no-cs:0,data-reattach:0,ims-without-data:0,"
                      "sms-over-ims:0,wifi-calling:0,ims-signalling:0,gps-release:0");
    do_request("knob=wifi-calling:1");
    CHECK_ST("knobs", "force-ims-voice:0,rtcp-bw:0,no-cs:0,data-reattach:0,ims-without-data:0,"
                      "sms-over-ims:0,wifi-calling:1,ims-signalling:0,gps-release:0");
}

static void knob_wifi_ends_pause(void)
{
    /* Paused after a gateway that never answered: the status says so until another message replaces it, and
       setting the switch, either way, ends the pause before the restart. */
    env_default();
    g_fake_epdg_gw = 1;
    fs_put("/data/wifi-calling", "on\n");
    fs_put("/var/tmp/bb10-volte/epdg-silent", "");
    boot();
    CHECK_ST("message", "Wi-Fi calling is paused: no login to the gateway worked");
    do_request("knob=bogus:1");
    CHECK_ST("message", "Unknown setting");
    do_request("");
    CHECK_ST("message", "Wi-Fi calling is paused: no login to the gateway worked");
    do_request("knob=wifi-calling:0");
    CHECK(fs_get("/var/tmp/bb10-volte/epdg-silent") == NULL);
    CHECK_ST("message", "Saved; restarting VoLTE...");
    do_request("");
    CHECK_ST("message", "");

    fs_put("/var/tmp/bb10-volte/epdg-silent", "");
    do_request("knob=wifi-calling:1");
    CHECK(fs_get("/var/tmp/bb10-volte/epdg-silent") == NULL);
}

static void knob_per_carrier_file_name(void)
{
    env_default();
    g_fake_carrier = 305;
    boot();
    do_request("knob=no-cs:1");
    CHECK_FILE("/data/no-cs-305", "on\n");
    do_request("knob=rtcp-bw:1");
    CHECK_FILE("/data/rtcp-bw-305", "on\n");
    do_request("knob=data-reattach:1");
    CHECK_FILE("/data/data-reattach", "on\n");
}

static void knob_data_path_is_used(void)
{
    env_default();
    snprintf(g_data_path, sizeof(g_data_path), "/addon/data");
    boot();
    do_request("knob=no-cs:1");
    CHECK_TRACE("write_file(/addon/data/no-cs-42,on\\n)\n"
                "log [BBE] KNOB: no-cs on\n"
                "ims_dca_write(mode=tel,domain=)\n"
                "ims_dca_push\n" RESTART_TAIL);
}

static void knob_dca_sees_sip_learned(void)
{
    env_default();
    fs_put("/data/dial-modes", "42 sip-learned\n");
    fs_put("/data/learned-domains", "42 ims.telekom.de\n");
    boot();
    do_request("knob=no-cs:1");
    CHECK_TRACE("write_file(/data/no-cs-42,on\\n)\n"
                "log [BBE] KNOB: no-cs on\n"
                "ims_dca_write(mode=sip-learned,domain=ims.telekom.de)\n"
                "ims_dca_push\n" RESTART_TAIL);
}

/* ---- dns ---- */

static void dns_saved(void)
{
    env_default();
    boot();
    do_request("knob=dns:manual,1.1.1.1,9.9.9.9");
    CHECK_TRACE("data_dns_set(manual,1.1.1.1,9.9.9.9)\n"
                "status[idle] <Saved>\n");
}

static void dns_invalid(void)
{
    env_default();
    boot();
    g_dns_set_rc = -1;
    do_request("knob=dns:bogus");
    CHECK_TRACE("data_dns_set(bogus)\n"
                "status[error] <Invalid DNS setting>\n");
}

static void dns_not_saved(void)
{
    env_default();
    boot();
    g_dns_set_rc = -2;
    do_request("knob=dns:google");
    CHECK_TRACE("data_dns_set(google)\n"
                "status[error] <Could not save the setting>\n");
}

static void dns_other_failure_code(void)
{
    env_default();
    boot();
    g_dns_set_rc = 5;
    do_request("knob=dns:google");
    CHECK_TRACE("data_dns_set(google)\n"
                "status[error] <Could not save the setting>\n");
}

static void dns_during_call(void)
{
    env_default();
    boot();
    set_call(1);
    do_request("knob=dns:cloudflare");
    CHECK_TRACE("data_dns_set(cloudflare)\n"
                "status[idle] <Saved>\n");
}

static void dns_without_carrier_id(void)
{
    env_default();
    g_fake_carrier = -1;
    boot();
    do_request("knob=dns:carrier");
    CHECK_TRACE("data_dns_set(carrier)\n"
                "status[idle] <Saved>\n");
}

static void dns_empty_setting_goes_to_the_module(void)
{
    env_default();
    boot();
    do_request("knob=dns:");
    CHECK_TRACE("data_dns_set()\n"
                "status[idle] <Saved>\n");
}

static void dns_status_fields_come_from_the_module(void)
{
    env_default();
    boot();
    g_dns_mode = "google";
    g_dns_servers = "8.8.8.8,8.8.4.4";
    g_dns_active = "8.8.8.8";
    do_request("knob=dns:google");
    CHECK_ST("dns", "google");
    CHECK_ST("dns_servers", "8.8.8.8,8.8.4.4");
    CHECK_ST("dns_active", "8.8.8.8");
}

/* ================= debug=1 ================= */

static int g_hook_seen;

static void spawn_hook_checks_running(int n)
{
    if (n == 0)
    {
        /* Before the first command: the report is "running" and the old file name is gone. */
        CHECK_ST("debug_state", "running");
        CHECK_ST("debug_file", "");
        CHECK_ST("state", "applying");
        CHECK_ST("message", "Collecting debug log...");
        g_hook_seen = 1;
    }
}

static void debug_succeeds(void)
{
    env_default();
    boot();
    g_spawn_hook = spawn_hook_checks_running;
    do_request("debug=1");
    CHECK_TRACE(DEBUG_TRACE_OK);
    CHECK(g_hook_seen);
    CHECK_ST("debug_state", "done");
    CHECK_ST("debug_file", "volte-debug-20231114-2213.zip");
    CHECK_ST("state", "idle");
    CHECK_ST("message", "Debug log saved: volte-debug-20231114-2213.zip");
}

static void debug_collection_fails(void)
{
    env_default();
    boot();
    g_spawn_rc[1] = 1; /* the sh script */
    do_request("debug=1");
    CHECK_TRACE("status[applying] <Collecting debug log...>\n"
                "run_cmd_spawn(rm -rf /var/tmp/volte-debug-bundle)\n"
                "mkdir_p(/var/tmp/volte-debug-bundle,755)\n"
                "run_cmd_spawn(/bin/sh -c PATH=/proc/boot:/bin:/usr/bin:/sbin:/usr/sbin; export PATH; "
                "cat \"/data/volte-debug.sh\" | sh -s \"/var/tmp/volte-debug-bundle\")\n"
                "status[error] <Debug log failed>\n");
    CHECK_ST("debug_state", "error");
    CHECK_ST("debug_file", "");
    CHECK_ST("state", "error");
}

static void debug_zip_fails(void)
{
    env_default();
    boot();
    g_zip_rc = 1;
    do_request("debug=1");
    CHECK_TRACE("status[applying] <Collecting debug log...>\n"
                "run_cmd_spawn(rm -rf /var/tmp/volte-debug-bundle)\n"
                "mkdir_p(/var/tmp/volte-debug-bundle,755)\n"
                "run_cmd_spawn(/bin/sh -c PATH=/proc/boot:/bin:/usr/bin:/sbin:/usr/sbin; export PATH; "
                "cat \"/data/volte-debug.sh\" | sh -s \"/var/tmp/volte-debug-bundle\")\n"
                "zip_directory(/var/tmp/volte-debug-bundle,"
                "/accounts/1000/shared/documents/volte-debug-20231114-2213.zip)\n"
                "status[error] <Debug log failed>\n");
    CHECK_ST("debug_state", "error");
    CHECK_ST("debug_file", "");
}

static void debug_name_follows_the_date_and_time(void)
{
    env_default();
    boot();
    g_now = 1767225599; /* 2025-12-31 23:59:59 UTC */
    do_request("debug=1");
    CHECK_ST("debug_file", "volte-debug-20251231-2359.zip");
    CHECK_ST("message", "Debug log saved: volte-debug-20251231-2359.zip");
}

static void debug_again_after_failure_clears_the_file(void)
{
    env_default();
    boot();
    do_request("debug=1");
    CHECK_ST("debug_file", "volte-debug-20231114-2213.zip");
    g_spawn_n = 0;
    g_spawn_rc[1] = 1;
    do_request("debug=1");
    CHECK_ST("debug_state", "error");
    CHECK_ST("debug_file", "");
}

static void debug_during_call_runs(void)
{
    env_default();
    boot();
    set_call(1);
    do_request("debug=1");
    CHECK_TRACE(DEBUG_TRACE_OK);
}

static void debug_zero_is_not_a_debug_request(void)
{
    env_default();
    boot();
    do_request("debug=0");
    CHECK_TRACE("status[idle] <>\n");
}

static void debug_after_knob_in_same_request_is_ignored(void)
{
    env_default();
    boot();
    do_request("knob=data-reattach:1\ndebug=1");
    CHECK_TRACE("write_file(/data/data-reattach,on\\n)\n"
                "log [BBE] KNOB: data-reattach on\n"
                "status[idle] <Saved>\n");
}

/* ================= poll_busy ================= */

static void busy_mode_off(void)
{
    env_default();
    boot();
    do_busy("mode=off");
    CHECK_TRACE(TURN_OFF_TRACE);
    CHECK(g_capture_n == 1); /* no log scan */
}

static void busy_mode_off_call_active(void)
{
    env_default();
    boot();
    set_call(1);
    do_busy("mode=off");
    CHECK_TRACE("status[error] <" CALL_ERROR ">\n");
}

static void busy_debug(void)
{
    env_default();
    boot();
    do_busy("debug=1");
    CHECK_TRACE(DEBUG_TRACE_OK);
    CHECK(g_capture_n == 1);
}

static void busy_debug_fails(void)
{
    env_default();
    boot();
    g_zip_rc = 1;
    do_busy("debug=1");
    CHECK_ST("debug_state", "error");
    CHECK_ST("message", "Debug log failed");
}

static void busy_off_beats_debug(void)
{
    env_default();
    boot();
    do_busy("mode=off\ndebug=1");
    CHECK_TRACE(TURN_OFF_TRACE);
}

static void busy_debug_beats_fetch(void)
{
    env_default();
    boot();
    do_busy("debug=1\naction=fetch");
    CHECK_TRACE(DEBUG_TRACE_OK);
}

static void busy_fetch_ok(void)
{
    env_default();
    boot();
    do_busy("action=fetch");
    CHECK_TRACE(FETCH_TRACE_OK);
}

static void busy_fetch_fails(void)
{
    env_default();
    boot();
    g_refresh_rc = -1;
    do_busy("action=fetch");
    CHECK_TRACE("status[applying] <Downloading the carrier list...>\n"
                "log [BBE] FETCH: carrier list requested from the settings app\n"
                "carrier_publish_refresh_list(1)\n"
                "status[error] <Download failed. Connect to Wi-Fi or switch Mobile Data on, then try "
                "again>\n");
}

static void busy_fetch_call_active(void)
{
    env_default();
    boot();
    set_call(1);
    do_busy("action=fetch");
    CHECK_TRACE("status[error] <" CALL_ERROR ">\n");
}

static void busy_restart_while_reconnecting(void)
{
    env_default();
    boot();
    do_busy("action=restart");
    CHECK_TRACE("log [BBE] RESTART_IMS: requested from the settings app while reconnecting\n"
                "status[applying] <Restarting VoLTE...>\n"
                "lifecycle_request_restart\n");
    CHECK_ST("state", "applying");
}

static void busy_restart_call_active(void)
{
    env_default();
    boot();
    set_call(1);
    do_busy("action=restart");
    CHECK_TRACE("status[error] <" CALL_ERROR ">\n");
}

static void busy_restart_monitor_not_running(void)
{
    env_default();
    boot();
    g_lte_monitor_running = 0;
    do_busy("action=restart");
    CHECK_TRACE("status[error] <" BUSY_ERROR ">\n");
}

static void busy_restart_voice_off(void)
{
    env_default();
    fs_put("/data/dial-auto", "42 forced\n");
    boot();
    do_busy("action=restart");
    CHECK_TRACE("status[error] <" BUSY_ERROR ">\n");
}

static void busy_restart_voice_off_by_network(void)
{
    env_default();
    fs_put("/data/dial-auto", "42 off\n");
    boot();
    do_busy("action=restart");
    CHECK_TRACE("status[error] <" BUSY_ERROR ">\n");
}

static void busy_dns(void)
{
    env_default();
    boot();
    do_busy("knob=dns:manual,1.1.1.1,9.9.9.9");
    CHECK_TRACE("data_dns_set(manual,1.1.1.1,9.9.9.9)\n"
                "status[idle] <Saved>\n");
    g_dns_set_rc = -1;
    trace_clear();
    do_busy("knob=dns:bogus");
    CHECK_TRACE("data_dns_set(bogus)\n"
                "status[error] <Invalid DNS setting>\n");
    g_dns_set_rc = -2;
    trace_clear();
    do_busy("knob=dns:google");
    CHECK_TRACE("data_dns_set(google)\n"
                "status[error] <Could not save the setting>\n");
}

static void busy_wifi_calling(void)
{
    env_default();
    g_fake_epdg_gw = 1;
    boot();
    g_lte_monitor_running = 0;
    do_busy("knob=wifi-calling:1");
    CHECK_TRACE("write_file(/data/wifi-calling,on\\n)\n"
                "log [BBE] KNOB: wifi-calling on\n"
                "unlink(/var/tmp/bb10-volte/epdg-silent)\n"
                "status[applying] <Saved; restarting VoLTE...>\n"
                "lifecycle_request_restart\n");
}

static void busy_wifi_calling_off_and_no_change(void)
{
    env_default();
    g_fake_epdg_gw = 1;
    fs_put("/data/wifi-calling", "on\n");
    boot();
    do_busy("knob=wifi-calling:1");
    CHECK_TRACE("status[idle] <No change>\n");
    trace_clear();
    do_busy("knob=wifi-calling:0");
    CHECK_TRACE("unlink(/data/wifi-calling)\n"
                "log [BBE] KNOB: wifi-calling off\n"
                "unlink(/var/tmp/bb10-volte/epdg-silent)\n"
                "status[applying] <Saved; restarting VoLTE...>\n"
                "lifecycle_request_restart\n");
}

static void busy_wifi_calling_refused_without_epdg(void)
{
    env_default();
    boot();
    do_busy("knob=wifi-calling:1");
    CHECK_TRACE("status[error] <Wi-Fi calling is not offered: no ePDG gateway found for this network>\n");
}

static void busy_wifi_calling_call_active(void)
{
    env_default();
    g_fake_epdg_gw = 1;
    boot();
    set_call(1);
    do_busy("knob=wifi-calling:1");
    CHECK_TRACE("status[error] <" CALL_ERROR ">\n");
}

static void busy_ims_signalling_off(void)
{
    /* The way back when a network refuses the flag and IMS or LTE never comes up. */
    env_default();
    fs_put("/data/ims-signalling-42", "on\n");
    boot();
    do_busy("knob=ims-signalling:0");
    CHECK_TRACE("unlink(/data/ims-signalling-42)\n"
                "log [BBE] KNOB: ims-signalling off\n"
                "status[applying] <Saved; restarting VoLTE...>\n"
                "lifecycle_request_restart\n");
}

static void busy_ims_without_data(void)
{
    env_default();
    boot();
    do_busy("knob=ims-without-data:1");
    CHECK_TRACE("write_file(/data/ims-without-data,on\\n)\n"
                "log [BBE] KNOB: ims-without-data on\n"
                "status[applying] <Saved; restarting VoLTE...>\n"
                "lifecycle_request_restart\n");
}

static void busy_ims_without_data_bad_value(void)
{
    env_default();
    boot();
    do_busy("knob=ims-without-data:2");
    CHECK_TRACE("status[error] <Unknown setting>\n");
}

static void busy_other_knob_is_busy(void)
{
    static const char *other[] = {"knob=no-cs:1", "knob=rtcp-bw:1", "knob=force-ims-voice:1",
                                  "knob=data-reattach:1", "knob=sms-over-ims:1", "knob=bogus:1",
                                  "knob=dns", "knob=wifi-calling", "knob=ims-without-data"};
    size_t i;

    env_default();
    boot();
    for (i = 0; i < sizeof(other) / sizeof(other[0]); i++)
    {
        do_busy(other[i]);
        CHECK_TRACE("status[error] <" BUSY_ERROR ">\n");
        trace_clear();
    }
    CHECK(fs_get("/data/no-cs-42") == NULL && fs_get("/data/force-ims-voice") == NULL);
}

static void busy_other_modes_are_busy(void)
{
    static const char *other[] = {"mode=tel", "mode=sip-imsi", "mode=sip-learned", "mode=auto",
                                  "mode=bogus", "action=bogus", "action=restart\nmode=tel"};
    size_t i;

    env_default();
    boot();
    g_lte_monitor_running = 0;
    for (i = 0; i < sizeof(other) / sizeof(other[0]); i++)
    {
        do_busy(other[i]);
        CHECK_TRACE("status[error] <" BUSY_ERROR ">\n");
        trace_clear();
    }
    CHECK_FILE("/data/dial-auto", NULL);
}

static void busy_bare_request(void)
{
    env_default();
    boot();
    do_busy("");
    CHECK_TRACE("status[idle] <VoLTE is still connecting. VoLTE off works now.>\n");
    CHECK_ST("state", "idle");
    CHECK_ST("message", "VoLTE is still connecting. VoLTE off works now.");
}

static void busy_answer_uses_the_request_id(void)
{
    env_default();
    boot();
    do_busy("mode=tel");
    CHECK_ST("request", "101");
}

static void busy_refused_request_is_not_run_later(void)
{
    /* The busy answer uses the request up: poll() does not run it once the daemon is free. */
    env_default();
    boot();
    do_busy("mode=tel");
    trace_clear();
    app_requests_poll();
    CHECK_TRACE("");
    CHECK_FILE("/data/dial-auto", NULL);
}

static void busy_handled_request_is_ignored(void)
{
    env_default();
    boot();
    do_busy("mode=tel");
    trace_clear();
    app_requests_poll_busy();
    CHECK_TRACE("");
}

static void busy_request_from_before_init(void)
{
    env_default();
    fs_put(T_REQUEST, "request=55\nmode=off\n");
    boot();
    app_requests_poll_busy();
    CHECK_TRACE("");
}

static void busy_without_request_file(void)
{
    env_default();
    boot();
    app_requests_poll_busy();
    CHECK_TRACE("");
}

static void busy_does_not_check_the_last_call(void)
{
    char slog[512];

    env_default();
    boot();
    slog_call(slog, sizeof(slog), 't', 9, 503);
    g_slog = slog;
    app_requests_phone_changed();
    do_busy("");
    CHECK_TRACE("status[idle] <VoLTE is still connecting. VoLTE off works now.>\n");
    CHECK_ST("last_result", "no call seen"); /* no scan: the log is not read here */
    CHECK(g_capture_n == 1);
}

int main(void)
{
    RUN(init_writes_status);
    RUN(init_status_other_state);
    RUN(init_unknown_carrier_knobs);
    RUN(init_unknown_carrier_wifi_with_gateway);
    RUN(init_carrier_zero_knobs);
    RUN(knobs_line_all_on);
    RUN(knobs_line_other_carrier_files);
    RUN(knobs_line_no_gateway_hides_wifi);
    RUN(init_unlinks_old_request);
    RUN(init_rtcp_flag_sets_global);
    RUN(init_ims_ua_first_line);
    RUN(init_ims_ua_list);
    RUN(ims_ua_shipped_list);

    RUN(poll_before_init_does_nothing);
    RUN(request_from_before_init_is_not_run);
    RUN(handled_request_is_ignored);
    RUN(request_without_id_is_not_run);
    RUN(request_with_empty_id_is_not_run);
    RUN(request_file_unreadable_is_nothing);
    RUN(newest_request_file_wins);
    RUN(request_in_other_folder_is_not_read);
    RUN(bare_request_is_idle);
    RUN(request_scans_log_once_before_acting);
    RUN(empty_log_keeps_last_result);

    RUN(fetch_call_active);
    RUN(fetch_download_fails);
    RUN(fetch_succeeds);
    RUN(fetch_with_a_positive_result_succeeds);
    RUN(fetch_comes_before_mode);

    RUN(restart_call_active);
    RUN(restart_voice_off);
    RUN(restart_without_carrier_list_fetches);
    RUN(restart_without_carrier_list_download_fails);
    RUN(restart_normal);
    RUN(restart_keeps_stored_mode_and_selection);
    RUN(restart_reconnect_fails);
    RUN(restart_push_fails);
    RUN(restart_without_carrier_id_stores_nothing);

    RUN(mode_unknown);
    RUN(mode_unknown_before_call_check);
    RUN(mode_sip_learned_equals_imsi);
    RUN(mode_call_active);
    RUN(mode_tel);
    RUN(mode_sip_imsi);
    RUN(mode_sip_learned);
    RUN(mode_back_from_sip_learned_clears_global);
    RUN(mode_apply_resets_confirmed_and_failed);
    RUN(mode_apply_keeps_other_carriers_dial_modes);
    RUN(mode_push_fails);
    RUN(mode_reconnect_fails);
    RUN(mode_reconnect_fails_and_voice_turned_off_meanwhile);
    RUN(mode_reconnect_ok_but_voice_turned_off_meanwhile);
    RUN(mode_beats_knob_and_debug);
    RUN(mode_without_carrier_id);

    RUN(mode_off);
    RUN(mode_off_call_active);
    RUN(mode_off_without_carrier_id);
    RUN(mode_off_saves_forced_even_when_confirmed);

    RUN(mode_auto_when_on);
    RUN(mode_auto_resets_confirmed_and_failed);
    RUN(mode_auto_clears_failed_letters);
    RUN(mode_auto_when_off_by_user);
    RUN(mode_auto_when_off_by_network);
    RUN(mode_auto_when_off_reconnect_fails);
    RUN(mode_auto_when_off_reconnect_fails_and_turned_off_again);
    RUN(mode_auto_when_off_reconnect_ok_and_turned_off_again);
    RUN(mode_auto_allowed_during_call);
    RUN(mode_auto_clears_note_only_when_it_was_off);

    RUN_ROWS(knob_turned_on, KNOB_ROWS);
    RUN_ROWS(knob_turned_off, KNOB_ROWS);
    RUN_ROWS(knob_listed_in_status_after_change, KNOB_ROWS);
    RUN_ROWS(knob_already_on, KNOB_ROWS);
    RUN_ROWS(knob_already_off, KNOB_ROWS);
    RUN_ROWS(knob_no_change_beats_call_check, KNOB_ROWS);
    RUN_ROWS(knob_on_during_call, KNOB_ROWS);
    RUN_ROWS(knob_off_during_call, KNOB_ROWS);
    RUN_ROWS(knob_without_carrier_id, KNOB_ROWS);
    RUN_ROWS(knob_with_carrier_zero, KNOB_ROWS);
    RUN_ROWS(knob_while_voice_off, KNOB_ROWS);
    RUN_ROWS(knob_while_voice_off_by_network, KNOB_ROWS);
    RUN_ROWS(knob_flag_cannot_be_written, KNOB_ROWS);
    RUN_ROWS(knob_flag_cannot_be_removed, KNOB_ROWS);
    RUN_ROWS(knob_dca_push_fails, KNOB_ROWS);
    RUN_ROWS(knob_reconnect_fails, KNOB_ROWS);
    RUN_ROWS(knob_reconnect_fails_and_turned_off_meanwhile, KNOB_ROWS);
    RUN(knob_reconnect_ok_and_turned_off_meanwhile);
    RUN(knob_bad_requests);
    RUN(knob_unknown_name_before_carrier_check);
    RUN(knob_bad_value_before_call_check);
    RUN(knob_wifi_refused_without_epdg);
    RUN(knob_wifi_available_with_gateway);
    RUN(knob_wifi_ends_pause);
    RUN(knob_signalling_hidden_for_hand_written_profile);
    RUN(knob_per_carrier_file_name);
    RUN(knob_data_path_is_used);
    RUN(knob_dca_sees_sip_learned);

    RUN(dns_saved);
    RUN(dns_invalid);
    RUN(dns_not_saved);
    RUN(dns_other_failure_code);
    RUN(dns_during_call);
    RUN(dns_without_carrier_id);
    RUN(dns_empty_setting_goes_to_the_module);
    RUN(dns_status_fields_come_from_the_module);

    RUN(debug_succeeds);
    RUN(debug_collection_fails);
    RUN(debug_zip_fails);
    RUN(debug_name_follows_the_date_and_time);
    RUN(debug_again_after_failure_clears_the_file);
    RUN(debug_during_call_runs);
    RUN(debug_zero_is_not_a_debug_request);
    RUN(debug_after_knob_in_same_request_is_ignored);

    RUN(busy_mode_off);
    RUN(busy_mode_off_call_active);
    RUN(busy_debug);
    RUN(busy_debug_fails);
    RUN(busy_off_beats_debug);
    RUN(busy_debug_beats_fetch);
    RUN(busy_fetch_ok);
    RUN(busy_fetch_fails);
    RUN(busy_fetch_call_active);
    RUN(busy_restart_while_reconnecting);
    RUN(busy_restart_call_active);
    RUN(busy_restart_monitor_not_running);
    RUN(busy_restart_voice_off);
    RUN(busy_restart_voice_off_by_network);
    RUN(busy_dns);
    RUN(busy_wifi_calling);
    RUN(busy_wifi_calling_off_and_no_change);
    RUN(busy_wifi_calling_refused_without_epdg);
    RUN(busy_wifi_calling_call_active);
    RUN(busy_ims_without_data);
    RUN(busy_ims_signalling_off);
    RUN(busy_ims_without_data_bad_value);
    RUN(busy_other_knob_is_busy);
    RUN(busy_other_modes_are_busy);
    RUN(busy_bare_request);
    RUN(busy_answer_uses_the_request_id);
    RUN(busy_refused_request_is_not_run_later);
    RUN(busy_handled_request_is_ignored);
    RUN(busy_request_from_before_init);
    RUN(busy_without_request_file);
    RUN(busy_does_not_check_the_last_call);

    return finish("test_app_requests");
}
