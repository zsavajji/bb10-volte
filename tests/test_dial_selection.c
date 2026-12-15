/* Characterization test of src/app_requests.c: the dial mode resolved at init, the persisted
   automatic selection tokens, and the automatic selection after a call. It pins what the code
   does today, so a split of the file can be shown to keep it. Everything is checked through the
   public functions, the fake file system and the trace of calls into other modules: see
   tests/volte_settings_fake.h.

   Build: see the compile commands in the commit that added it (cc ... tests/test_*.c src/app_parse.c src/dial_sip_log.c src/dial_format.c). */
#include "volte_settings_fake.h"

#define IMSI_DOMAIN "ims.mnc001.mcc262.3gppnetwork.org"
#define INIT_TRACE                                                        \
    "mkdir_p(/accounts/1000/shared/documents,777)\n"                      \
    "unlink(/accounts/1000/shared/documents/volte-domain.request)\n"      \
    "status[idle] <>\n"
#define REFUSED_ALL_NOTE \
    "Network refused every dial format; VoLTE is off on this network and calls use 3G or 2G"
#define OFF_LOG "log [BBE] VOLTE_OFF: " REFUSED_ALL_NOTE "\n"
#define SWITCH_TAIL                                                       \
    "status[applying] <Restarting IMS...>\n"                              \
    "ims_registration_reset_radio_budget\n"                                  \
    "ims_registration_reconnect\n"                                        \
    "status[idle] <Switched automatically>\n"

static char g_log[2048];

/* The next call as ims_rrm logs it, then the phone says the call is over. */
static void call_ends(char kind, int n, int outcome)
{
    slog_call(g_log, sizeof(g_log), kind, n, outcome);
    g_slog = g_log;
    app_requests_phone_changed();
    app_requests_poll();
}

/* A carrier-42 phone with a stored token, dial mode and learned domain, then init. */
static void setup(const char *token, const char *mode, const char *learned)
{
    char line[256];

    env_default();
    if (token)
    {
        snprintf(line, sizeof(line), "42 %s\n", token);
        fs_put("/data/dial-auto", line);
    }
    if (mode)
    {
        snprintf(line, sizeof(line), "42 %s\n", mode);
        fs_put("/data/dial-modes", line);
    }
    if (learned)
    {
        snprintf(line, sizeof(line), "42 %s\n", learned);
        fs_put("/data/learned-domains", line);
    }
    boot();
}

/* ================= dial mode at init ================= */

static void mode_stored_tel(void)
{
    env_default();
    fs_put("/data/dial-modes", "42 tel\n");
    app_requests_init();
    CHECK_TRACE(INIT_TRACE);
    CHECK_STR(dial_format_name(dial_state_format()), "tel");
    CHECK_STR(dial_state_home_domain(), "");
    CHECK(g_ims_patch_home_domain == 0);
    CHECK_ST("mode", "tel");
    CHECK_ST("learned_domain", IMSI_DOMAIN);
}

static void mode_stored_sip_imsi(void)
{
    env_default();
    fs_put("/data/dial-modes", "42 sip-imsi\n");
    app_requests_init();
    CHECK_TRACE(INIT_TRACE);
    CHECK_STR(dial_format_name(dial_state_format()), "sip-imsi");
    CHECK_STR(dial_state_home_domain(), "");
    CHECK(g_ims_patch_home_domain == 0);
    CHECK_ST("mode", "sip-imsi");
}

static void mode_stored_sip_learned(void)
{
    env_default();
    fs_put("/data/dial-modes", "42 sip-learned\n");
    fs_put("/data/learned-domains", "42 ims.telekom.de\n");
    app_requests_init();
    CHECK_TRACE(INIT_TRACE);
    CHECK_STR(dial_format_name(dial_state_format()), "sip-learned");
    CHECK_STR(dial_state_home_domain(), "ims.telekom.de");
    CHECK(g_ims_patch_home_domain == 1);
    CHECK_ST("mode", "sip-learned");
    CHECK_ST("learned_domain", "ims.telekom.de");
}

static void mode_stored_sip_learned_without_learned_domain(void)
{
    /* The IMSI domain stands in for the learned one, so sip-learned is sip-imsi. */
    env_default();
    fs_put("/data/dial-modes", "42 sip-learned\n");
    app_requests_init();
    CHECK_TRACE(INIT_TRACE);
    CHECK_STR(dial_format_name(dial_state_format()), "sip-imsi");
    CHECK_STR(dial_state_home_domain(), "");
    CHECK(g_ims_patch_home_domain == 0);
    CHECK_ST("learned_domain", IMSI_DOMAIN);
    CHECK_FILE("/data/dial-modes", "42 sip-learned\n"); /* nothing rewritten */
}

static void mode_stored_sip_learned_equal_to_imsi_domain(void)
{
    env_default();
    fs_put("/data/dial-modes", "42 sip-learned\n");
    fs_put("/data/learned-domains", "42 " IMSI_DOMAIN "\n");
    app_requests_init();
    CHECK_TRACE(INIT_TRACE);
    CHECK_STR(dial_format_name(dial_state_format()), "sip-imsi");
    CHECK(g_ims_patch_home_domain == 0);
}

static void mode_from_home_domains(void)
{
    env_default();
    fs_put("/data/home-domains", "7 other.example\n42 ims.example.net\n");
    app_requests_init();
    CHECK_TRACE(INIT_TRACE);
    CHECK_STR(dial_format_name(dial_state_format()), "sip-learned");
    CHECK_STR(dial_state_home_domain(), "ims.example.net");
    CHECK(g_ims_patch_home_domain == 1);
    CHECK_ST("learned_domain", "ims.example.net");
    CHECK_FILE("/data/dial-modes", NULL); /* not stored */
}

static void mode_from_home_domains_replaces_learned_domain(void)
{
    env_default();
    fs_put("/data/home-domains", "42 ims.example.net\n");
    fs_put("/data/learned-domains", "42 ims.telekom.de\n");
    app_requests_init();
    CHECK_STR(dial_format_name(dial_state_format()), "sip-learned");
    CHECK_STR(dial_state_home_domain(), "ims.example.net");
    CHECK_ST("learned_domain", "ims.example.net");
}

static void mode_from_home_domains_equal_to_imsi_domain(void)
{
    env_default();
    fs_put("/data/home-domains", "42 " IMSI_DOMAIN "\n");
    app_requests_init();
    CHECK_STR(dial_format_name(dial_state_format()), "sip-imsi");
    CHECK_STR(dial_state_home_domain(), "");
    CHECK(g_ims_patch_home_domain == 0);
    CHECK_ST("learned_domain", IMSI_DOMAIN);
}

static void mode_stored_beats_home_domains(void)
{
    env_default();
    fs_put("/data/home-domains", "42 ims.example.net\n");
    fs_put("/data/dial-modes", "42 tel\n");
    app_requests_init();
    CHECK_STR(dial_format_name(dial_state_format()), "tel");
    CHECK_ST("learned_domain", IMSI_DOMAIN);
}

static void mode_home_domains_of_another_carrier(void)
{
    env_default();
    fs_put("/data/home-domains", "7 ims.example.net\n");
    app_requests_init();
    CHECK_STR(dial_format_name(dial_state_format()), "tel");
}

static void mode_nothing_stored(void)
{
    env_default();
    app_requests_init();
    CHECK_TRACE(INIT_TRACE);
    CHECK_STR(dial_format_name(dial_state_format()), "tel");
    CHECK_STR(dial_state_home_domain(), "");
    CHECK(g_ims_patch_home_domain == 0);
    CHECK_ST("learned_domain", IMSI_DOMAIN);
    CHECK_ST("selection", "auto");
    CHECK_ST("auto_state", "testing");
    CHECK_ST("auto_note", "");
}

static void mode_unknown_carrier_reads_nothing(void)
{
    env_default();
    g_fake_carrier = -1;
    fs_put("/data/dial-modes", "-1 sip-imsi\n42 sip-imsi\n");
    fs_put("/data/dial-auto", "42 forced\n");
    fs_put("/data/home-domains", "42 ims.example.net\n");
    fs_put("/data/learned-domains", "42 ims.telekom.de\n");
    app_requests_init();
    CHECK_TRACE(INIT_TRACE);
    CHECK_STR(dial_format_name(dial_state_format()), "tel");
    CHECK_STR(dial_selection_name(dial_state_selection()), "auto");
    CHECK(!dial_state_voice_off());
    CHECK_ST("learned_domain", IMSI_DOMAIN);
}

static void mode_other_carriers_lines_are_ignored(void)
{
    env_default();
    fs_put("/data/dial-modes", "7 sip-imsi\n421 sip-imsi\n4 sip-imsi\n");
    app_requests_init();
    CHECK_STR(dial_format_name(dial_state_format()), "tel");
}

static void mode_last_line_of_the_carrier_wins(void)
{
    env_default();
    fs_put("/data/dial-modes", "42 sip-imsi\n7 tel\n42 tel\n");
    app_requests_init();
    CHECK_STR(dial_format_name(dial_state_format()), "tel");
}

static void mode_value_with_tabs_and_crlf(void)
{
    env_default();
    fs_put("/data/dial-modes", "42\t  sip-imsi\r\n");
    app_requests_init();
    CHECK_STR(dial_format_name(dial_state_format()), "sip-imsi");
}

static void mode_unknown_stored_word_means_no_stored_mode(void)
{
    /* A word that is not a format name counts as no stored mode: the default applies. */
    env_default();
    fs_put("/data/dial-modes", "42 bogus\n");
    app_requests_init();
    CHECK_STR(dial_format_name(dial_state_format()), "tel");
    CHECK_ST("mode", "tel");
    CHECK(g_ims_patch_home_domain == 0);
}

static void mode_too_long_word_is_dropped(void)
{
    env_default();
    fs_put("/data/dial-modes", "42 sixteen-chars-xxx\n");
    app_requests_init();
    CHECK_STR(dial_format_name(dial_state_format()), "tel");
}

static void imsi_domain_two_digit_mnc(void)
{
    env_default();
    snprintf(g_sim.mcc, sizeof(g_sim.mcc), "222");
    snprintf(g_sim.mnc, sizeof(g_sim.mnc), "53");
    app_requests_init();
    CHECK_ST("imsi_domain", "ims.mnc053.mcc222.3gppnetwork.org");
    CHECK_ST("learned_domain", "ims.mnc053.mcc222.3gppnetwork.org");
    CHECK_ST("mcc", "222");
    CHECK_ST("mnc", "53");
}

static void imsi_domain_three_digit_mnc(void)
{
    env_default();
    snprintf(g_sim.mcc, sizeof(g_sim.mcc), "310");
    snprintf(g_sim.mnc, sizeof(g_sim.mnc), "410");
    app_requests_init();
    CHECK_ST("imsi_domain", "ims.mnc410.mcc310.3gppnetwork.org");
}

static void imsi_domain_one_digit_and_leading_zero_mnc(void)
{
    env_default();
    snprintf(g_sim.mnc, sizeof(g_sim.mnc), "5");
    app_requests_init();
    CHECK_ST("imsi_domain", "ims.mnc005.mcc262.3gppnetwork.org");
}

static void imsi_domain_zero_mnc(void)
{
    env_default();
    snprintf(g_sim.mnc, sizeof(g_sim.mnc), "000");
    app_requests_init();
    CHECK_ST("imsi_domain", "ims.mnc000.mcc262.3gppnetwork.org");
}

static void imsi_domain_is_the_sip_imsi_comparison(void)
{
    /* A call to the IMSI domain of a 3-digit MNC counts as sip-imsi. */
    env_default();
    snprintf(g_sim.mcc, sizeof(g_sim.mcc), "310");
    snprintf(g_sim.mnc, sizeof(g_sim.mnc), "410");
    fs_put("/data/dial-modes", "42 sip-imsi\n");
    boot();
    g_slog = "10:00:01 createOutDialog(): R-URI: sip:+4910000@ims.mnc410.mcc310.3gppnetwork.org\n"
             "onDialogStateChange() 0 => 2\n"
             "onDialogEnded(): call-id x, reason 3, code 16\n";
    app_requests_phone_changed();
    app_requests_poll();
    CHECK_TRACE("sleep(1)\n"
                "write_file_replace(/data/dial-auto,42 ok\\n)\n"
                "status[idle] <>\n");
    CHECK_ST("auto_note", "Calls connect with sip-imsi");
}

/* ---- learned domain from the sip log ---- */

#define LEARNED_LINE "Nov 10 17:23:17.416 ims_rrm sip P-Associated-URI: <sip:+491234@ims.telekom.de>, <tel:+491234>\n"
#define IMSI_LEARNED_LINE \
    "Nov 10 17:23:17.416 ims_rrm sip P-Associated-Uri: <sip:+491234@" IMSI_DOMAIN ">\n"

static void learned_domain_found_at_init(void)
{
    env_default();
    g_slog = LEARNED_LINE;
    app_requests_init();
    CHECK_TRACE("write_file_replace(/data/learned-domains,42 ims.telekom.de\\n)\n" INIT_TRACE);
    CHECK_FILE("/data/learned-domains", "42 ims.telekom.de\n");
    CHECK_ST("learned_domain", "ims.telekom.de");
    CHECK_STR(dial_format_name(dial_state_format()), "tel"); /* the format is not changed by learning */
}

static void learned_domain_found_at_init_leaves_a_stored_sip_learned_alone(void)
{
    /* init settles the mode first, then reads the log. */
    env_default();
    fs_put("/data/dial-modes", "42 sip-learned\n");
    g_slog = LEARNED_LINE;
    app_requests_init();
    CHECK_STR(dial_format_name(dial_state_format()), "sip-imsi");
    CHECK_STR(dial_state_home_domain(), "");
    CHECK(g_ims_patch_home_domain == 0);
    CHECK_ST("learned_domain", "ims.telekom.de");
}

static void learned_domain_same_as_stored_is_not_rewritten(void)
{
    env_default();
    fs_put("/data/learned-domains", "42 ims.telekom.de\n");
    g_slog = LEARNED_LINE;
    app_requests_init();
    CHECK_TRACE(INIT_TRACE);
    CHECK_FILE("/data/learned-domains", "42 ims.telekom.de\n");
}

static void learned_domain_replaces_the_stored_one_and_keeps_other_lines(void)
{
    env_default();
    fs_put("/data/learned-domains", "7 x.example\n42 old.example\n9 y.example\n");
    g_slog = LEARNED_LINE;
    app_requests_init();
    CHECK_TRACE("write_file_replace(/data/learned-domains,7 x.example\\n9 y.example\\n42 ims.telekom.de\\n)\n"
                INIT_TRACE);
}

static void learned_domain_with_unknown_carrier_is_not_stored(void)
{
    env_default();
    g_fake_carrier = -1;
    g_slog = LEARNED_LINE;
    app_requests_init();
    CHECK_TRACE(INIT_TRACE);
    CHECK_ST("learned_domain", "ims.telekom.de");
}

static void learned_domain_found_on_a_request(void)
{
    env_default();
    boot();
    g_slog = LEARNED_LINE;
    do_request("");
    CHECK_TRACE("write_file_replace(/data/learned-domains,42 ims.telekom.de\\n)\n"
                "status[idle] <>\n");
    CHECK_ST("learned_domain", "ims.telekom.de");
    /* A second look finds the same domain: nothing more is written. */
    trace_clear();
    do_request("");
    CHECK_TRACE("status[idle] <>\n");
}

static void learned_domain_makes_sip_learned_selectable(void)
{
    env_default();
    boot();
    do_request("mode=sip-learned");
    CHECK_TRACE("status[error] <The learned domain is the IMSI domain: use sip-imsi>\n");
    g_slog = LEARNED_LINE;
    trace_clear();
    do_request("mode=sip-learned");
    CHECK_TRACE("write_file_replace(/data/learned-domains,42 ims.telekom.de\\n)\n"
                "write_file_replace(/data/dial-auto,42 manual\\n)\n"
                "write_file_replace(/data/dial-modes,42 sip-learned\\n)\n"
                "ims_dca_write(mode=sip-learned,domain=ims.telekom.de)\n"
                "ims_dca_push\n"
                "status[applying] <Restarting IMS...>\n"
                "ims_registration_reset_radio_budget\n"
                "ims_registration_reconnect\n"
                "status[idle] <Applied>\n");
}

static void learned_domain_imsi_only_log_keeps_an_operator_domain(void)
{
    /* A log with only the IMSI-derived domain does not replace the one learned before. */
    env_default();
    fs_put("/data/learned-domains", "42 ims.telekom.de\n");
    boot();
    g_slog = IMSI_LEARNED_LINE;
    do_request("");
    CHECK_TRACE("status[idle] <>\n");
    CHECK_ST("learned_domain", "ims.telekom.de");
    CHECK_FILE("/data/learned-domains", "42 ims.telekom.de\n");
}

static void learned_domain_log_without_one_keeps_it(void)
{
    env_default();
    fs_put("/data/learned-domains", "42 ims.telekom.de\n");
    boot();
    g_slog = "From: <sip:+6421@vodafone.co.nz>\n";
    do_request("");
    CHECK_TRACE("status[idle] <>\n");
    CHECK_ST("learned_domain", "ims.telekom.de");
}

/* ================= persisted tokens ================= */

typedef struct
{
    const char *token; /* NULL: no entry */
    const char *selection;
    const char *state;
    int voice_off;
} token_row_t;

static const token_row_t g_tokens[] = {
    {"manual", "manual", "testing", 0},
    {"forced", "off", "testing", 1},
    {"ok", "auto", "confirmed", 0},
    {"off", "auto", "off", 1},
    {"done", "auto", "off", 1},
    {"off-1a2b3c4d", "auto", "off", 1},
    {"off-", "auto", "off", 1},
    {"off-zz", "auto", "off", 1},
    {"auto", "auto", "testing", 0},
    {"auto-t", "auto", "testing", 0},
    {"auto-tl", "auto", "testing", 0},
    {"auto-", "auto", "testing", 0},
    {"bogus", "auto", "testing", 0},
    {"manualx", "auto", "testing", 0},
    {"OK", "auto", "testing", 0},
    {"offx", "auto", "testing", 0},
    {"fifteen-chars-xx", "auto", "testing", 0}, /* 16 characters: too long to be read at all */
    {NULL, "auto", "testing", 0},
};
#define TOKEN_ROWS ((int)(sizeof(g_tokens) / sizeof(g_tokens[0])))

static void token_loads(void)
{
    const token_row_t *t = &g_tokens[g_row];
    char line[64];

    env_default();
    if (t->token)
    {
        snprintf(line, sizeof(line), "42 %s\n", t->token);
        fs_put("/data/dial-auto", line);
    }
    app_requests_init();
    CHECK_TRACE(INIT_TRACE); /* loading writes nothing */
    CHECK_STR(dial_selection_name(dial_state_selection()), t->selection);
    CHECK_ST("selection", t->selection);
    CHECK_ST("auto_state", t->state);
    CHECK_ST("auto_note", "");
    CHECK(dial_state_voice_off() == t->voice_off);
    if (t->token)
    {
        snprintf(line, sizeof(line), "42 %s\n", t->token);
        CHECK_FILE("/data/dial-auto", line);
    }
}

static void token_of_another_carrier_is_not_read(void)
{
    env_default();
    fs_put("/data/dial-auto", "7 forced\n421 forced\n");
    app_requests_init();
    CHECK_STR(dial_selection_name(dial_state_selection()), "auto");
    CHECK(!dial_state_voice_off());
}

static void token_last_line_wins(void)
{
    env_default();
    fs_put("/data/dial-auto", "42 forced\n42 ok\n");
    app_requests_init();
    CHECK_ST("auto_state", "confirmed");
    CHECK_STR(dial_selection_name(dial_state_selection()), "auto");
}

static void token_save_keeps_other_carriers(void)
{
    env_default();
    fs_put("/data/dial-auto", "7 forced\n42 manual\n9 ok\n");
    boot();
    do_request("mode=auto");
    CHECK_FILE("/data/dial-auto", "7 forced\n9 ok\n42 auto\n");
}

static void token_failed_letters_are_loaded(void)
{
    /* auto-t is "tel was refused": a refused sip-imsi call then leaves nothing to try. */
    setup("auto-t", "sip-imsi", NULL);
    call_ends('i', 1, 503);
    CHECK_FILE("/data/dial-auto", "42 off\n");
    CHECK(dial_state_voice_off());
    CHECK_STR(dial_format_name(dial_state_format()), "tel"); /* the first refused format */
}

static void token_failed_letters_truncate_to_three(void)
{
    /* Only three letters fit: the fourth in the file is cut, so sip-imsi is still untried. */
    setup("auto-xyti", NULL, NULL);
    call_ends('t', 1, 503); /* tel is in the list already */
    CHECK_TRACE("sleep(1)\n"
                "write_file_replace(/data/dial-auto,42 auto-xyt\\n)\n"
                "log [BBE] DIAL_AUTO: Network refused a call with 503 using tel; switched to "
                "sip-imsi\n"
                "write_file_replace(/data/dial-modes,42 sip-imsi\\n)\n"
                "ims_dca_write(mode=sip-imsi,domain=)\n"
                "ims_dca_push\n" SWITCH_TAIL);
}

/* ---- what each state is saved as ---- */

static void saved_ok(void)
{
    setup(NULL, NULL, NULL);
    call_ends('t', 1, 1);
    CHECK_FILE("/data/dial-auto", "42 ok\n");
}

static void saved_off_without_sim(void)
{
    setup("auto-ti", NULL, NULL);
    call_ends('t', 1, 503);
    CHECK_FILE("/data/dial-auto", "42 off\n");
}

static void saved_off_with_sim_hash(void)
{
    env_default();
    g_sim.id = 0xdeadbeefUL;
    fs_put("/data/dial-auto", "42 auto-ti\n");
    boot();
    call_ends('t', 1, 503);
    CHECK_FILE("/data/dial-auto", "42 off-deadbeef\n");
    CHECK_ST("auto_state", "off");
}

static void saved_off_with_small_sim_hash_is_zero_padded(void)
{
    env_default();
    g_sim.id = 0xabcUL;
    fs_put("/data/dial-auto", "42 auto-ti\n");
    boot();
    call_ends('t', 1, 503);
    CHECK_FILE("/data/dial-auto", "42 off-00000abc\n");
}

static void saved_failed_letters(void)
{
    env_default();
    fs_put("/data/learned-domains", "42 ims.telekom.de\n");
    boot();
    call_ends('t', 1, 503);
    CHECK_FILE("/data/dial-auto", "42 auto-t\n");
    call_ends('l', 2, 503);
    CHECK_FILE("/data/dial-auto", "42 auto-tl\n");
}

static void saved_forced_wins_over_confirmed(void)
{
    setup("ok", NULL, NULL);
    do_request("mode=off");
    CHECK_FILE("/data/dial-auto", "42 forced\n");
}

static void saved_nothing_without_carrier_id(void)
{
    env_default();
    g_fake_carrier = -1;
    boot();
    call_ends('t', 1, 1);
    CHECK_TRACE("sleep(1)\nstatus[idle] <>\n");
    CHECK_ST("auto_state", "confirmed");
    CHECK(fs_get("/data/dial-auto") == NULL);
}

/* ================= SIM change at init ================= */

static void sim_off_without_hash_records_it(void)
{
    env_default();
    g_sim.id = 0x1234;
    fs_put("/data/dial-auto", "42 off\n");
    app_requests_init();
    CHECK_TRACE("write_file_replace(/data/dial-auto,42 off-00001234\\n)\n" INIT_TRACE);
    CHECK(dial_state_voice_off());
    CHECK_ST("auto_state", "off");
    CHECK_ST("auto_note", "");
}

static void sim_done_token_records_the_hash_too(void)
{
    env_default();
    g_sim.id = 0x1234;
    fs_put("/data/dial-auto", "42 done\n");
    app_requests_init();
    CHECK_TRACE("write_file_replace(/data/dial-auto,42 off-00001234\\n)\n" INIT_TRACE);
    CHECK(dial_state_voice_off());
}

static void sim_changed_turns_voice_back_on(void)
{
    env_default();
    g_sim.id = 0x5678;
    fs_put("/data/dial-auto", "42 off-00001234\n");
    app_requests_init();
    CHECK_TRACE("write_file_replace(/data/dial-auto,42 auto\\n)\n"
                "log [BBE] DIAL_AUTO: new SIM, VoLTE back on\n" INIT_TRACE);
    CHECK(!dial_state_voice_off());
    CHECK_ST("auto_state", "testing");
    CHECK_ST("selection", "auto");
    CHECK_ST("auto_note", "New SIM: trying VoLTE again");
}

static void sim_changed_forgets_the_failed_letters(void)
{
    /* The old failures were of the old SIM: tel is tried again first. */
    env_default();
    g_sim.id = 0x5678;
    fs_put("/data/dial-auto", "42 off-00001234\n");
    fs_put("/data/dial-modes", "42 sip-imsi\n");
    boot();
    call_ends('i', 1, 503);
    CHECK_FILE("/data/dial-auto", "42 auto-i\n");
    CHECK_STR(dial_format_name(dial_state_format()), "tel");
}

static void sim_same_stays_off(void)
{
    env_default();
    g_sim.id = 0x1234;
    fs_put("/data/dial-auto", "42 off-00001234\n");
    app_requests_init();
    CHECK_TRACE(INIT_TRACE);
    CHECK(dial_state_voice_off());
    CHECK_ST("auto_state", "off");
    CHECK_ST("auto_note", "");
}

static void sim_unknown_leaves_off_alone(void)
{
    env_default();
    g_sim.id = 0;
    fs_put("/data/dial-auto", "42 off-00001234\n");
    app_requests_init();
    CHECK_TRACE(INIT_TRACE);
    CHECK(dial_state_voice_off());
}

static void sim_unknown_and_no_hash_stays_off(void)
{
    env_default();
    fs_put("/data/dial-auto", "42 off\n");
    app_requests_init();
    CHECK_TRACE(INIT_TRACE);
    CHECK(dial_state_voice_off());
}

static void sim_change_does_not_touch_manual_or_forced_or_testing(void)
{
    static const char *tokens[] = {"manual", "forced", "ok", "auto", "auto-t"};
    size_t i;

    for (i = 0; i < sizeof(tokens) / sizeof(tokens[0]); i++)
    {
        pid_t pid;
        int status = 0;

        fflush(stdout);
        pid = fork();
        if (pid == 0)
        {
            char line[64];

            env_default();
            g_sim.id = 0x1234;
            snprintf(line, sizeof(line), "42 %s\n", tokens[i]);
            fs_put("/data/dial-auto", line);
            app_requests_init();
            CHECK_TRACE(INIT_TRACE);
            CHECK_FILE("/data/dial-auto", line);
            _exit(0);
        }
        CHECK(pid > 0 && waitpid(pid, &status, 0) == pid && WIFEXITED(status) &&
              WEXITSTATUS(status) == 0);
    }
}

static void sim_change_without_carrier_id_does_nothing(void)
{
    env_default();
    g_fake_carrier = -1;
    g_sim.id = 0x1234;
    fs_put("/data/dial-auto", "-1 off-00000001\n");
    app_requests_init();
    CHECK_TRACE(INIT_TRACE);
}

/* ================= automatic selection after a call ================= */

static void call_confirms_the_mode(void)
{
    setup(NULL, NULL, NULL);
    call_ends('t', 1, 1);
    CHECK_TRACE("sleep(1)\n"
                "write_file_replace(/data/dial-auto,42 ok\\n)\n"
                "status[idle] <>\n");
    CHECK_ST("auto_state", "confirmed");
    CHECK_ST("auto_note", "Calls connect with tel");
    CHECK_ST("last_result", "connected");
    CHECK_ST("last_uri_domain", "tel:");
    CHECK_STR(dial_format_name(dial_state_format()), "tel");
    CHECK(!dial_state_voice_off());
}

static void call_confirms_sip_imsi(void)
{
    setup(NULL, "sip-imsi", NULL);
    call_ends('i', 1, 1);
    CHECK_TRACE("sleep(1)\n"
                "write_file_replace(/data/dial-auto,42 ok\\n)\n"
                "status[idle] <>\n");
    CHECK_ST("auto_note", "Calls connect with sip-imsi");
}

static void call_confirms_sip_learned(void)
{
    setup(NULL, "sip-learned", "ims.telekom.de");
    call_ends('l', 1, 1);
    CHECK_TRACE("sleep(1)\n"
                "write_file_replace(/data/dial-auto,42 ok\\n)\n"
                "status[idle] <>\n");
    CHECK_ST("auto_note", "Calls connect with sip-learned");
}

static void second_connected_call_changes_nothing(void)
{
    setup(NULL, NULL, NULL);
    call_ends('t', 1, 1);
    trace_clear();
    call_ends('t', 2, 1);
    CHECK_TRACE("sleep(1)\nstatus[idle] <>\n");
    CHECK_ST("auto_note", "Calls connect with tel");
}

static void confirmed_mode_does_not_switch_on_a_refusal(void)
{
    setup("ok", NULL, NULL);
    call_ends('t', 1, 503);
    CHECK_TRACE("sleep(1)\nstatus[idle] <>\n");
    CHECK_STR(dial_format_name(dial_state_format()), "tel");
    CHECK_ST("auto_state", "confirmed");
    CHECK_FILE("/data/dial-auto", "42 ok\n");
}

static void refused_call_moves_tel_to_sip_imsi(void)
{
    setup(NULL, NULL, NULL);
    call_ends('t', 1, 503);
    CHECK_TRACE("sleep(1)\n"
                "write_file_replace(/data/dial-auto,42 auto-t\\n)\n"
                "log [BBE] DIAL_AUTO: Network refused a call with 503 using tel; switched to "
                "sip-imsi\n"
                "write_file_replace(/data/dial-modes,42 sip-imsi\\n)\n"
                "ims_dca_write(mode=sip-imsi,domain=)\n"
                "ims_dca_push\n" SWITCH_TAIL);
    CHECK_ST("auto_note", "Network refused a call with 503 using tel; switched to sip-imsi");
    CHECK_ST("auto_state", "testing");
    CHECK_ST("selection", "auto");
    CHECK_ST("mode", "sip-imsi");
    CHECK_ST("message", "Switched automatically");
    CHECK_ST("last_result", "503 (1:223)");
    CHECK_STR(dial_format_name(dial_state_format()), "sip-imsi");
    CHECK(g_ims_patch_home_domain == 0);
    CHECK(!dial_state_voice_off());
}

static void refused_call_moves_tel_to_sip_learned_when_it_differs(void)
{
    setup(NULL, NULL, "ims.telekom.de");
    call_ends('t', 1, 503);
    CHECK_TRACE("sleep(1)\n"
                "write_file_replace(/data/dial-auto,42 auto-t\\n)\n"
                "log [BBE] DIAL_AUTO: Network refused a call with 503 using tel; switched to "
                "sip-learned\n"
                "write_file_replace(/data/dial-modes,42 sip-learned\\n)\n"
                "ims_dca_write(mode=sip-learned,domain=ims.telekom.de)\n"
                "ims_dca_push\n" SWITCH_TAIL);
    CHECK_STR(dial_format_name(dial_state_format()), "sip-learned");
    CHECK_STR(dial_state_home_domain(), "ims.telekom.de");
    CHECK(g_ims_patch_home_domain == 1);
}

static void refused_sip_learned_moves_to_sip_imsi(void)
{
    setup("auto-t", "sip-learned", "ims.telekom.de");
    call_ends('l', 1, 503);
    CHECK_TRACE("sleep(1)\n"
                "write_file_replace(/data/dial-auto,42 auto-tl\\n)\n"
                "log [BBE] DIAL_AUTO: Network refused a call with 503 using sip-learned; switched to "
                "sip-imsi\n"
                "write_file_replace(/data/dial-modes,42 sip-imsi\\n)\n"
                "ims_dca_write(mode=sip-imsi,domain=)\n"
                "ims_dca_push\n" SWITCH_TAIL);
    CHECK(g_ims_patch_home_domain == 0);
}

static void refused_sip_imsi_first_moves_to_tel(void)
{
    setup(NULL, "sip-imsi", NULL);
    call_ends('i', 1, 503);
    CHECK_TRACE("sleep(1)\n"
                "write_file_replace(/data/dial-auto,42 auto-i\\n)\n"
                "log [BBE] DIAL_AUTO: Network refused a call with 503 using sip-imsi; switched to "
                "tel\n"
                "write_file_replace(/data/dial-modes,42 tel\\n)\n"
                "ims_dca_write(mode=tel,domain=)\n"
                "ims_dca_push\n" SWITCH_TAIL);
}

static void learned_format_is_skipped_when_it_is_the_imsi_one(void)
{
    /* tel, then straight to sip-imsi, then done: no sip-learned in between. */
    setup(NULL, NULL, NULL);
    call_ends('t', 1, 503);
    trace_clear();
    call_ends('i', 2, 503);
    CHECK_TRACE("sleep(1)\n"
                "write_file_replace(/data/dial-auto,42 off\\n)\n" OFF_LOG
                "write_file_replace(/data/dial-modes,42 tel\\n)\n"
                "ims_dca_write(mode=tel,domain=)\n"
                "ims_dca_push\n"
                "ims_service_stop\n"
                "status[idle] <Switched automatically>\n");
}

static void learned_format_is_tried_when_it_differs(void)
{
    /* The order is tel, sip-learned, sip-imsi. */
    setup(NULL, NULL, "ims.telekom.de");
    call_ends('t', 1, 503);
    CHECK_STR(dial_format_name(dial_state_format()), "sip-learned");
    call_ends('l', 2, 503);
    CHECK_STR(dial_format_name(dial_state_format()), "sip-imsi");
    CHECK_FILE("/data/dial-auto", "42 auto-tl\n");
    CHECK_ST("auto_note", "Network refused a call with 503 using sip-learned; switched to sip-imsi");
}

static void learned_domain_found_in_the_same_log_is_tried(void)
{
    /* The log that holds the refused call also shows the operator's domain. */
    setup(NULL, NULL, NULL);
    snprintf(g_log, sizeof(g_log), "%s", LEARNED_LINE);
    slog_call(g_log + strlen(g_log), sizeof(g_log) - strlen(g_log), 't', 1, 503);
    g_slog = g_log;
    app_requests_phone_changed();
    app_requests_poll();
    CHECK_TRACE("sleep(1)\n"
                "write_file_replace(/data/learned-domains,42 ims.telekom.de\\n)\n"
                "write_file_replace(/data/dial-auto,42 auto-t\\n)\n"
                "log [BBE] DIAL_AUTO: Network refused a call with 503 using tel; switched to "
                "sip-learned\n"
                "write_file_replace(/data/dial-modes,42 sip-learned\\n)\n"
                "ims_dca_write(mode=sip-learned,domain=ims.telekom.de)\n"
                "ims_dca_push\n" SWITCH_TAIL);
}

static void switch_push_fails(void)
{
    setup(NULL, NULL, NULL);
    g_push_rc = 1;
    call_ends('t', 1, 503);
    CHECK_TRACE("sleep(1)\n"
                "write_file_replace(/data/dial-auto,42 auto-t\\n)\n"
                "log [BBE] DIAL_AUTO: Network refused a call with 503 using tel; switched to "
                "sip-imsi\n"
                "write_file_replace(/data/dial-modes,42 sip-imsi\\n)\n"
                "ims_dca_write(mode=sip-imsi,domain=)\n"
                "ims_dca_push\n"
                "status[error] <Could not load the new config (dca failed)>\n");
    CHECK_STR(dial_format_name(dial_state_format()), "sip-imsi");
}

static void switch_reconnect_fails(void)
{
    setup(NULL, NULL, NULL);
    g_reconnect_ok = 0;
    call_ends('t', 1, 503);
    CHECK_TRACE("sleep(1)\n"
                "write_file_replace(/data/dial-auto,42 auto-t\\n)\n"
                "log [BBE] DIAL_AUTO: Network refused a call with 503 using tel; switched to "
                "sip-imsi\n"
                "write_file_replace(/data/dial-modes,42 sip-imsi\\n)\n"
                "ims_dca_write(mode=sip-imsi,domain=)\n"
                "ims_dca_push\n"
                "status[applying] <Restarting IMS...>\n"
                "ims_registration_reset_radio_budget\n"
                "ims_registration_reconnect\n"
                "status[error] <IMS did not connect>\n");
}

static void refusal_over_wifi_keeps_the_format(void)
{
    /* With the tunnel up: nothing stored, nothing restarted. The next refusal over LTE switches as usual. */
    setup(NULL, NULL, NULL);
    g_tunnel_up = 1;
    call_ends('t', 1, 503);
    CHECK_TRACE("sleep(1)\n"
                "log [BBE] DIAL_AUTO: call refused with 503 over Wi-Fi, dial format kept\n"
                "status[idle] <>\n");
    CHECK_STR(dial_format_name(dial_state_format()), "tel");
    CHECK_STR(g_dial.failed, "");

    g_tunnel_up = 0;
    trace_clear();
    call_ends('t', 2, 503);
    CHECK_STR(dial_format_name(dial_state_format()), "sip-imsi");
    CHECK_STR(g_dial.failed, "t");
}

static void switch_without_carrier_id_stores_nothing(void)
{
    env_default();
    g_fake_carrier = -1;
    boot();
    call_ends('t', 1, 503);
    CHECK_TRACE("sleep(1)\n"
                "log [BBE] DIAL_AUTO: Network refused a call with 503 using tel; switched to "
                "sip-imsi\n"
                "ims_dca_write(mode=sip-imsi,domain=)\n"
                "ims_dca_push\n" SWITCH_TAIL);
    CHECK_STR(dial_format_name(dial_state_format()), "sip-imsi");
}

static void every_format_refused_turns_voice_off(void)
{
    /* tel -> sip-learned -> sip-imsi -> off, starting from tel. */
    setup(NULL, NULL, "ims.telekom.de");
    call_ends('t', 1, 503);
    call_ends('l', 2, 503);
    trace_clear();
    call_ends('i', 3, 503);
    CHECK_TRACE("sleep(1)\n"
                "write_file_replace(/data/dial-auto,42 off\\n)\n" OFF_LOG
                "write_file_replace(/data/dial-modes,42 tel\\n)\n"
                "ims_dca_write(mode=tel,domain=)\n"
                "ims_dca_push\n"
                "ims_service_stop\n"
                "status[idle] <Switched automatically>\n");
    CHECK(dial_state_voice_off());
    CHECK_STR(dial_selection_name(dial_state_selection()), "auto");
    CHECK_STR(dial_format_name(dial_state_format()), "tel");
    CHECK_FILE("/data/dial-modes", "42 tel\n");
    CHECK(g_ims_patch_home_domain == 0);
    CHECK_ST("auto_state", "off");
    CHECK_ST("auto_note", REFUSED_ALL_NOTE);
    CHECK_ST("mode", "tel");
}

static void every_format_refused_with_the_sim_hash(void)
{
    env_default();
    g_sim.id = 0xcafe;
    boot();
    call_ends('t', 1, 503);
    call_ends('i', 2, 503);
    CHECK_FILE("/data/dial-auto", "42 off-0000cafe\n");
    CHECK(dial_state_voice_off());
}

static void every_format_refused_restores_the_first_format_tried(void)
{
    /* Started on sip-imsi: it is the one stored again at the end. */
    setup(NULL, "sip-imsi", "ims.telekom.de");
    call_ends('i', 1, 503);
    CHECK_STR(dial_format_name(dial_state_format()), "tel");
    call_ends('t', 2, 503);
    CHECK_STR(dial_format_name(dial_state_format()), "sip-learned");
    trace_clear();
    call_ends('l', 3, 503);
    CHECK_TRACE("sleep(1)\n"
                "write_file_replace(/data/dial-auto,42 off\\n)\n" OFF_LOG
                "write_file_replace(/data/dial-modes,42 sip-imsi\\n)\n"
                "ims_dca_write(mode=sip-imsi,domain=)\n"
                "ims_dca_push\n"
                "ims_service_stop\n"
                "status[idle] <Switched automatically>\n");
    CHECK_STR(dial_format_name(dial_state_format()), "sip-imsi");
    CHECK_FILE("/data/dial-modes", "42 sip-imsi\n");
    CHECK(g_ims_patch_home_domain == 0);
}

static void every_format_refused_when_already_on_the_first_format(void)
{
    /* The format in use is the first refused: nothing to store, only ims_rrm is stopped. */
    setup("auto-ti", NULL, NULL);
    call_ends('t', 1, 503);
    CHECK_TRACE("sleep(1)\n"
                "write_file_replace(/data/dial-auto,42 off\\n)\n" OFF_LOG
                "ims_service_stop\n"
                "status[idle] <>\n");
    CHECK(dial_state_voice_off());
}

static void every_format_refused_dca_fails(void)
{
    setup(NULL, NULL, "ims.telekom.de");
    call_ends('t', 1, 503);
    call_ends('l', 2, 503);
    g_push_rc = 1;
    trace_clear();
    call_ends('i', 3, 503);
    CHECK_TRACE("sleep(1)\n"
                "write_file_replace(/data/dial-auto,42 off\\n)\n" OFF_LOG
                "write_file_replace(/data/dial-modes,42 tel\\n)\n"
                "ims_dca_write(mode=tel,domain=)\n"
                "ims_dca_push\n"
                "log [BBE] DCA_FAILED: VoLTE off\n"
                "ims_service_stop\n"
                "status[idle] <Switched automatically>\n");
    CHECK(dial_state_voice_off());
}

static void voice_off_blocks_reconnects_asked_for_by_the_app(void)
{
    /* Once off, a restart request is refused (the app must turn VoLTE on first). */
    setup("auto-ti", NULL, NULL);
    call_ends('t', 1, 503);
    trace_clear();
    do_request("action=restart");
    CHECK_TRACE("status[error] <VoLTE is off. Choose Automatic or a format and tap Apply to turn it on>\n");
}

static void refusal_of_another_mode_is_ignored(void)
{
    setup(NULL, NULL, NULL); /* tel */
    call_ends('i', 1, 503);
    CHECK_TRACE("sleep(1)\n");
    CHECK_STR(dial_format_name(dial_state_format()), "tel");
    CHECK_ST("last_result", "no call seen"); /* nothing wrote the status */
    do_request("");
    CHECK_ST("last_result", "503 (1:223)");
    /* It was not counted as a failure either: tel is still the first. */
    trace_clear();
    call_ends('t', 2, 503);
    CHECK_FILE("/data/dial-auto", "42 auto-t\n");
}

static void connected_call_of_another_mode_does_not_confirm(void)
{
    setup(NULL, NULL, NULL); /* tel */
    call_ends('i', 1, 1);
    CHECK_TRACE("sleep(1)\n");
    CHECK_ST("auto_state", "testing");
    CHECK_FILE("/data/dial-auto", NULL);
}

static void call_of_unknown_address_is_ignored(void)
{
    /* An R-URI the log parser cannot read a domain from. */
    setup(NULL, NULL, NULL);
    g_log[0] = '\0';
    snprintf(g_log, sizeof(g_log),
             "10:00:01 createOutDialog(): R-URI: sip:+491000\n"
             "onDialogStateChange() 0 => 4\n"
             "onDialogEnded(): call-id x, reason 5, code 503\n");
    g_slog = g_log;
    app_requests_phone_changed();
    app_requests_poll();
    CHECK_TRACE("sleep(1)\n");
    CHECK_ST("last_result", "no call seen");
    do_request("");
    CHECK_ST("last_uri_domain", "");
    CHECK_ST("last_result", "failed (503)");
}

static void failures_that_are_not_a_refusal_do_not_switch(void)
{
    static const int codes[] = {486, 404, 487, 580, 403, 484, 480, 500, 408};
    size_t i;

    setup(NULL, NULL, NULL);
    for (i = 0; i < sizeof(codes) / sizeof(codes[0]); i++)
    {
        call_ends('t', (int)i + 1, codes[i]);
        CHECK_TRACE("sleep(1)\nstatus[idle] <>\n");
        trace_clear();
    }
    CHECK_STR(dial_format_name(dial_state_format()), "tel");
    CHECK_ST("auto_state", "testing");
    CHECK_FILE("/data/dial-auto", NULL);
    CHECK_ST("last_result", "failed (408)");
}

static void the_failed_call_is_shown_even_when_ignored(void)
{
    setup(NULL, NULL, NULL);
    call_ends('t', 1, 486);
    CHECK_ST("last_result", "failed (486)");
    CHECK_ST("last_uri_domain", "tel:");
}

static void call_still_in_progress_is_ignored_until_it_ends(void)
{
    setup(NULL, NULL, NULL);
    call_ends('t', 1, 0);
    CHECK_TRACE("sleep(1)\n");
    CHECK_ST("last_result", "no call seen"); /* nothing wrote the status */
    do_request("");
    CHECK_ST("last_result", "in progress");
    trace_clear();
    /* The same call, now over: it counts. */
    call_ends('t', 1, 503);
    CHECK_TRACE("sleep(1)\n"
                "write_file_replace(/data/dial-auto,42 auto-t\\n)\n"
                "log [BBE] DIAL_AUTO: Network refused a call with 503 using tel; switched to "
                "sip-imsi\n"
                "write_file_replace(/data/dial-modes,42 sip-imsi\\n)\n"
                "ims_dca_write(mode=sip-imsi,domain=)\n"
                "ims_dca_push\n" SWITCH_TAIL);
}

static void same_call_is_never_evaluated_twice(void)
{
    setup("ok", NULL, NULL);
    call_ends('t', 1, 1);
    CHECK_TRACE("sleep(1)\nstatus[idle] <>\n");
    trace_clear();
    app_requests_phone_changed();
    app_requests_poll();
    CHECK_TRACE("sleep(1)\n");
}

static void refused_call_is_not_judged_again_after_the_switch(void)
{
    setup(NULL, NULL, NULL);
    call_ends('t', 1, 503);
    CHECK_STR(dial_format_name(dial_state_format()), "sip-imsi");
    trace_clear();
    app_requests_phone_changed();
    app_requests_poll();
    CHECK_TRACE("sleep(1)\n");
    CHECK_STR(dial_format_name(dial_state_format()), "sip-imsi");
    CHECK_FILE("/data/dial-auto", "42 auto-t\n");
}

static void call_from_before_init_is_never_evaluated(void)
{
    char slog[512];

    env_default();
    slog_call(slog, sizeof(slog), 't', 1, 503);
    g_slog = slog;
    boot();
    app_requests_phone_changed();
    app_requests_poll();
    CHECK_TRACE("sleep(1)\n");
    CHECK_STR(dial_format_name(dial_state_format()), "tel");
    CHECK_FILE("/data/dial-auto", NULL);
    CHECK_ST("last_result", "503 (1:223)");
    /* A later call is. */
    trace_clear();
    call_ends('t', 2, 503);
    CHECK_FILE("/data/dial-auto", "42 auto-t\n");
}

static void call_in_progress_at_init_is_not_evaluated_when_it_ends(void)
{
    char slog[512];

    env_default();
    slog_call(slog, sizeof(slog), 't', 1, 0);
    g_slog = slog;
    boot();
    slog_call(slog, sizeof(slog), 't', 1, 503);
    app_requests_phone_changed();
    app_requests_poll();
    CHECK_TRACE("sleep(1)\n");
    CHECK_FILE("/data/dial-auto", NULL);
}

static void a_log_without_a_call_is_nothing(void)
{
    setup(NULL, NULL, NULL);
    g_slog = "some other log line\n";
    app_requests_phone_changed();
    app_requests_poll();
    CHECK_TRACE("sleep(1)\n");
}

static void no_call_check_without_a_phone_change(void)
{
    char slog[512];

    setup(NULL, NULL, NULL);
    slog_call(slog, sizeof(slog), 't', 1, 503);
    g_slog = slog;
    app_requests_poll();
    CHECK_TRACE("");
    CHECK(g_capture_n == 1); /* init's only */
    CHECK_STR(dial_format_name(dial_state_format()), "tel");
}

static void no_call_check_while_the_call_is_active(void)
{
    setup(NULL, NULL, NULL);
    slog_call(g_log, sizeof(g_log), 't', 1, 503);
    g_slog = g_log;
    set_call(1);
    app_requests_phone_changed();
    app_requests_poll();
    CHECK_TRACE("");
    CHECK(g_capture_n == 1);
    /* The change stays pending until the call is over. */
    set_call(0);
    app_requests_poll();
    CHECK_TRACE("sleep(1)\n"
                "write_file_replace(/data/dial-auto,42 auto-t\\n)\n"
                "log [BBE] DIAL_AUTO: Network refused a call with 503 using tel; switched to "
                "sip-imsi\n"
                "write_file_replace(/data/dial-modes,42 sip-imsi\\n)\n"
                "ims_dca_write(mode=sip-imsi,domain=)\n"
                "ims_dca_push\n" SWITCH_TAIL);
}

static void phone_change_is_checked_once(void)
{
    setup(NULL, NULL, NULL);
    app_requests_phone_changed();
    app_requests_poll();
    CHECK_TRACE("sleep(1)\n");
    trace_clear();
    app_requests_poll();
    CHECK_TRACE("");
}

static void phone_change_before_init_is_not_checked(void)
{
    env_default();
    app_requests_phone_changed();
    app_requests_poll();
    CHECK_TRACE("");
    boot();
    app_requests_poll();
    CHECK_TRACE("sleep(1)\n"); /* the flag was kept until init */
}

static void manual_selection_never_switches(void)
{
    setup("manual", NULL, NULL);
    call_ends('t', 1, 503);
    CHECK_TRACE("sleep(1)\nstatus[idle] <>\n");
    CHECK_STR(dial_format_name(dial_state_format()), "tel");
    CHECK_FILE("/data/dial-auto", "42 manual\n");
    CHECK(!dial_state_voice_off());
    trace_clear();
    call_ends('t', 2, 1);
    CHECK_TRACE("sleep(1)\nstatus[idle] <>\n");
    CHECK_ST("auto_state", "testing");
}

static void manual_selection_from_the_app_never_switches(void)
{
    setup(NULL, NULL, "ims.telekom.de");
    do_request("mode=sip-imsi");
    trace_clear();
    call_ends('i', 1, 503);
    CHECK_TRACE("sleep(1)\nstatus[idle] <Applied>\n");
    CHECK_STR(dial_format_name(dial_state_format()), "sip-imsi");
}

static void forced_off_selection_never_switches(void)
{
    setup("forced", NULL, NULL);
    call_ends('t', 1, 503);
    CHECK_TRACE("sleep(1)\nstatus[idle] <>\n");
    CHECK(dial_state_voice_off());
    CHECK_FILE("/data/dial-auto", "42 forced\n");
}

static void connected_call_while_off_by_the_network_changes_nothing(void)
{
    /* ims_rrm is stopped while off, so a connected call in the log is stale: VoLTE stays off. */
    setup("auto-ti", NULL, NULL);
    call_ends('t', 1, 503);
    CHECK(dial_state_voice_off());
    trace_clear();
    call_ends('t', 2, 1);
    CHECK_TRACE("sleep(1)\nstatus[idle] <>\n");
    CHECK(dial_state_voice_off());
    CHECK_FILE("/data/dial-auto", "42 off\n");
}

static void refused_call_while_off_by_the_network_changes_nothing(void)
{
    setup("off", NULL, NULL);
    call_ends('t', 1, 503);
    CHECK_TRACE("sleep(1)\nstatus[idle] <>\n");
    CHECK(dial_state_voice_off());
    CHECK_FILE("/data/dial-auto", "42 off\n");
}

static void request_in_the_same_poll_runs_after_the_check(void)
{
    setup(NULL, NULL, NULL);
    slog_call(g_log, sizeof(g_log), 't', 1, 503);
    g_slog = g_log;
    app_requests_phone_changed();
    put_request("");
    app_requests_poll();
    CHECK_TRACE("sleep(1)\n"
                "write_file_replace(/data/dial-auto,42 auto-t\\n)\n"
                "log [BBE] DIAL_AUTO: Network refused a call with 503 using tel; switched to "
                "sip-imsi\n"
                "write_file_replace(/data/dial-modes,42 sip-imsi\\n)\n"
                "ims_dca_write(mode=sip-imsi,domain=)\n"
                "ims_dca_push\n" SWITCH_TAIL
                "status[idle] <>\n");
}

static void status_shows_the_call_of_another_mode_after_the_next_write(void)
{
    setup(NULL, NULL, "ims.telekom.de");
    call_ends('l', 1, 503); /* tel is in use: ignored, no status write */
    CHECK_ST("last_uri_domain", "");
    do_request("");
    CHECK_ST("last_result", "503 (1:223)");
    CHECK_ST("last_uri_domain", "ims.telekom.de");
}

static void auto_switch_after_mode_auto_starts_over(void)
{
    /* Apply "Automatic" after a failure forgets the failed formats. */
    setup(NULL, NULL, NULL);
    call_ends('t', 1, 503);
    CHECK_FILE("/data/dial-auto", "42 auto-t\n");
    do_request("mode=auto");
    CHECK_FILE("/data/dial-auto", "42 auto\n");
    CHECK_STR(dial_format_name(dial_state_format()), "sip-imsi"); /* the format stays until a refusal */
    call_ends('i', 2, 503);
    CHECK_FILE("/data/dial-auto", "42 auto-i\n");
    CHECK_STR(dial_format_name(dial_state_format()), "tel");
}

int main(void)
{
    RUN(mode_stored_tel);
    RUN(mode_stored_sip_imsi);
    RUN(mode_stored_sip_learned);
    RUN(mode_stored_sip_learned_without_learned_domain);
    RUN(mode_stored_sip_learned_equal_to_imsi_domain);
    RUN(mode_from_home_domains);
    RUN(mode_from_home_domains_replaces_learned_domain);
    RUN(mode_from_home_domains_equal_to_imsi_domain);
    RUN(mode_stored_beats_home_domains);
    RUN(mode_home_domains_of_another_carrier);
    RUN(mode_nothing_stored);
    RUN(mode_unknown_carrier_reads_nothing);
    RUN(mode_other_carriers_lines_are_ignored);
    RUN(mode_last_line_of_the_carrier_wins);
    RUN(mode_value_with_tabs_and_crlf);
    RUN(mode_unknown_stored_word_means_no_stored_mode);
    RUN(mode_too_long_word_is_dropped);
    RUN(imsi_domain_two_digit_mnc);
    RUN(imsi_domain_three_digit_mnc);
    RUN(imsi_domain_one_digit_and_leading_zero_mnc);
    RUN(imsi_domain_zero_mnc);
    RUN(imsi_domain_is_the_sip_imsi_comparison);

    RUN(learned_domain_found_at_init);
    RUN(learned_domain_found_at_init_leaves_a_stored_sip_learned_alone);
    RUN(learned_domain_same_as_stored_is_not_rewritten);
    RUN(learned_domain_replaces_the_stored_one_and_keeps_other_lines);
    RUN(learned_domain_with_unknown_carrier_is_not_stored);
    RUN(learned_domain_found_on_a_request);
    RUN(learned_domain_makes_sip_learned_selectable);
    RUN(learned_domain_imsi_only_log_keeps_an_operator_domain);
    RUN(learned_domain_log_without_one_keeps_it);

    RUN_ROWS(token_loads, TOKEN_ROWS);
    RUN(token_of_another_carrier_is_not_read);
    RUN(token_last_line_wins);
    RUN(token_save_keeps_other_carriers);
    RUN(token_failed_letters_are_loaded);
    RUN(token_failed_letters_truncate_to_three);

    RUN(saved_ok);
    RUN(saved_off_without_sim);
    RUN(saved_off_with_sim_hash);
    RUN(saved_off_with_small_sim_hash_is_zero_padded);
    RUN(saved_failed_letters);
    RUN(saved_forced_wins_over_confirmed);
    RUN(saved_nothing_without_carrier_id);

    RUN(sim_off_without_hash_records_it);
    RUN(sim_done_token_records_the_hash_too);
    RUN(sim_changed_turns_voice_back_on);
    RUN(sim_changed_forgets_the_failed_letters);
    RUN(sim_same_stays_off);
    RUN(sim_unknown_leaves_off_alone);
    RUN(sim_unknown_and_no_hash_stays_off);
    RUN(sim_change_does_not_touch_manual_or_forced_or_testing);
    RUN(sim_change_without_carrier_id_does_nothing);

    RUN(call_confirms_the_mode);
    RUN(call_confirms_sip_imsi);
    RUN(call_confirms_sip_learned);
    RUN(second_connected_call_changes_nothing);
    RUN(confirmed_mode_does_not_switch_on_a_refusal);
    RUN(refused_call_moves_tel_to_sip_imsi);
    RUN(refused_call_moves_tel_to_sip_learned_when_it_differs);
    RUN(refused_sip_learned_moves_to_sip_imsi);
    RUN(refused_sip_imsi_first_moves_to_tel);
    RUN(learned_format_is_skipped_when_it_is_the_imsi_one);
    RUN(learned_format_is_tried_when_it_differs);
    RUN(learned_domain_found_in_the_same_log_is_tried);
    RUN(switch_push_fails);
    RUN(switch_reconnect_fails);
    RUN(refusal_over_wifi_keeps_the_format);
    RUN(switch_without_carrier_id_stores_nothing);
    RUN(every_format_refused_turns_voice_off);
    RUN(every_format_refused_with_the_sim_hash);
    RUN(every_format_refused_restores_the_first_format_tried);
    RUN(every_format_refused_when_already_on_the_first_format);
    RUN(every_format_refused_dca_fails);
    RUN(voice_off_blocks_reconnects_asked_for_by_the_app);
    RUN(refusal_of_another_mode_is_ignored);
    RUN(connected_call_of_another_mode_does_not_confirm);
    RUN(call_of_unknown_address_is_ignored);
    RUN(failures_that_are_not_a_refusal_do_not_switch);
    RUN(the_failed_call_is_shown_even_when_ignored);
    RUN(call_still_in_progress_is_ignored_until_it_ends);
    RUN(same_call_is_never_evaluated_twice);
    RUN(refused_call_is_not_judged_again_after_the_switch);
    RUN(call_from_before_init_is_never_evaluated);
    RUN(call_in_progress_at_init_is_not_evaluated_when_it_ends);
    RUN(a_log_without_a_call_is_nothing);
    RUN(no_call_check_without_a_phone_change);
    RUN(no_call_check_while_the_call_is_active);
    RUN(phone_change_is_checked_once);
    RUN(phone_change_before_init_is_not_checked);
    RUN(manual_selection_never_switches);
    RUN(manual_selection_from_the_app_never_switches);
    RUN(forced_off_selection_never_switches);
    RUN(connected_call_while_off_by_the_network_changes_nothing);
    RUN(refused_call_while_off_by_the_network_changes_nothing);
    RUN(request_in_the_same_poll_runs_after_the_check);
    RUN(status_shows_the_call_of_another_mode_after_the_next_write);
    RUN(auto_switch_after_mode_auto_starts_over);

    return finish("test_dial_selection");
}
