#include "dial_state.h"
#include "dial_sip_log.h"
#include "carrier_ims_config.h"
#include "sim_identity.h"
#include "platform_paths.h"
#include "platform_log.h"
#include "platform_file.h"
#include "platform_proc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdbool.h>

#define LOG_MAX (768u * 1024u)

dial_state_t g_dial = {
    .carrier_id = -1,
    .mode = DIAL_TEL,
    .selection = DIAL_SELECT_AUTO,
    .auto_state = DIAL_AUTO_TESTING,
    .call = {"no call seen"},
};

static int read_kv(const char *path, int id, char *out, size_t out_len)
{
    char buf[16384];
    char *line, *save = NULL;
    int found = 0;

    if (read_file(path, buf, sizeof(buf)) < 0)
        return -1;

    for (line = strtok_r(buf, "\n", &save); line; line = strtok_r(NULL, "\n", &save))
    {
        char *sp;
        size_t n;

        if (atoi(line) != id)
            continue;
        sp = strpbrk(line, " \t");
        if (!sp)
            continue;
        while (*sp == ' ' || *sp == '\t')
            sp++;
        n = strcspn(sp, " \t\r\n");
        if (n == 0 || n >= out_len)
            continue;
        memcpy(out, sp, n);
        out[n] = '\0';
        found = 1;
    }
    return found ? 0 : -1;
}

static int write_kv(const char *path, int id, const char *value)
{
    char in[16384];
    char out[16384];
    size_t used = 0;

    in[0] = '\0';
    read_file(path, in, sizeof(in));

    char *line, *save = NULL;
    for (line = strtok_r(in, "\n", &save); line; line = strtok_r(NULL, "\n", &save))
    {
        if (atoi(line) == id)
            continue;
        int n = snprintf(out + used, sizeof(out) - used, "%s\n", line);
        if (n < 0 || (size_t)n >= sizeof(out) - used)
            return -1;
        used += (size_t)n;
    }
    int n = snprintf(out + used, sizeof(out) - used, "%d %s\n", id, value);
    if (n < 0 || (size_t)n >= sizeof(out) - used)
        return -1;
    used += (size_t)n;
    /* Replaced whole: the file holds every carrier's line, and a write cut short would lose them all. */
    return write_file_replace(path, out, 0644);
}

/* dial-auto holds "<carrier_id> <token>": manual | forced (VoLTE turned off by the user) | ok (confirmed) |
   off or off-<SIM hash> (VoLTE off) | auto | auto-<failed letters> (testing). */

void dial_state_save_auto(void)
{
    char path[512], tok[16];

    if (g_dial.carrier_id <= 0)
        return;
    if (g_dial.selection == DIAL_SELECT_OFF)
        snprintf(tok, sizeof(tok), "forced");
    else if (g_dial.selection == DIAL_SELECT_MANUAL)
        snprintf(tok, sizeof(tok), "manual");
    else if (g_dial.auto_state == DIAL_AUTO_CONFIRMED)
        snprintf(tok, sizeof(tok), "ok");
    else if (g_dial.auto_state == DIAL_AUTO_OFF && g_dial.off_sim)
        snprintf(tok, sizeof(tok), "off-%08lx", g_dial.off_sim);
    else if (g_dial.auto_state == DIAL_AUTO_OFF)
        snprintf(tok, sizeof(tok), "off");
    else if (g_dial.failed[0])
        snprintf(tok, sizeof(tok), "auto-%s", g_dial.failed);
    else
        snprintf(tok, sizeof(tok), "auto");
    snprintf(path, sizeof(path), "%s/dial-auto", g_data_path);
    write_kv(path, g_dial.carrier_id, tok);
}

/* A missing or unknown token means automatic, nothing tried yet. */
static void load_auto(const char *tok)
{
    g_dial.selection = DIAL_SELECT_AUTO;
    g_dial.auto_state = DIAL_AUTO_TESTING;
    g_dial.failed[0] = '\0';
    g_dial.off_sim = 0;

    if (strcmp(tok, "manual") == 0)
        g_dial.selection = DIAL_SELECT_MANUAL;
    else if (strcmp(tok, "forced") == 0)
        g_dial.selection = DIAL_SELECT_OFF;
    else if (strcmp(tok, "ok") == 0)
        g_dial.auto_state = DIAL_AUTO_CONFIRMED;
    else if (strcmp(tok, "off") == 0 || strcmp(tok, "done") == 0)
        g_dial.auto_state = DIAL_AUTO_OFF;
    else if (strncmp(tok, "off-", 4) == 0)
    {
        g_dial.auto_state = DIAL_AUTO_OFF;
        g_dial.off_sim = strtoul(tok + 4, NULL, 16);
    }
    else if (strncmp(tok, "auto-", 5) == 0)
        snprintf(g_dial.failed, sizeof(g_dial.failed), "%s", tok + 5);
}

/* Writes the current mode to the dial-modes file of the carrier. */
void dial_state_save_mode(void)
{
    if (g_dial.carrier_id > 0)
    {
        char path[512];
        snprintf(path, sizeof(path), "%s/dial-modes", g_data_path);
        write_kv(path, g_dial.carrier_id, dial_format_name(g_dial.mode));
    }
}

/* The stored state of a carrier at the start: mode, learned domain and the automatic token. */
void dial_state_load(int carrier_id)
{
    char tok[16];
    char stored[16];
    bool have_mode = false;

    g_dial.carrier_id = carrier_id;

    snprintf(g_dial.imsi, sizeof(g_dial.imsi), "ims.mnc%03d.mcc%s.3gppnetwork.org", atoi(g_sim.mnc), g_sim.mcc);

    g_dial.learned[0] = '\0';
    if (g_dial.carrier_id > 0)
    {
        char path[512];
        snprintf(path, sizeof(path), "%s/dial-modes", g_data_path);
        /* A word that is not a format name counts as no stored mode. */
        have_mode = read_kv(path, g_dial.carrier_id, stored, sizeof(stored)) == 0 &&
                    dial_format_from_name(stored, &g_dial.mode);
        snprintf(path, sizeof(path), "%s/learned-domains", g_data_path);
        read_kv(path, g_dial.carrier_id, g_dial.learned, sizeof(g_dial.learned));
        snprintf(path, sizeof(path), "%s/dial-auto", g_data_path);
        tok[0] = '\0';
        read_kv(path, g_dial.carrier_id, tok, sizeof(tok));
        load_auto(tok);

        /* Another SIM of the same carrier may be on a contract that allows VoLTE. */
        if (g_sim.id && g_dial.selection == DIAL_SELECT_AUTO && g_dial.auto_state == DIAL_AUTO_OFF)
        {
            if (g_dial.off_sim == 0)
            {
                g_dial.off_sim = g_sim.id;
                dial_state_save_auto();
            }
            else if (g_dial.off_sim != g_sim.id)
            {
                g_dial.failed[0] = '\0';
                g_dial.off_sim = 0;
                g_dial.auto_state = DIAL_AUTO_TESTING;
                snprintf(g_dial.auto_note, sizeof(g_dial.auto_note), "New SIM: trying VoLTE again");
                dial_state_save_auto();
                log_msg("[BBE] DIAL_AUTO: new SIM, VoLTE back on");
            }
        }
    }

    if (!have_mode)
    {
        char domain[128];
        if (g_dial.carrier_id > 0 &&
            carrier_home_domain(g_data_path, g_dial.carrier_id, domain, sizeof(domain)) == 0)
        {
            g_dial.mode = DIAL_SIP_LEARNED;
            snprintf(g_dial.learned, sizeof(g_dial.learned), "%s", domain);
        }
        else
        {
            g_dial.mode = DIAL_TEL;
        }
    }

    /* The IMSI-derived domain is always known from the SIM, so it is the initial learned domain: the toggle
       then works on carriers whose IMPU lives in 3gppnetwork.org. A scan that finds the operator's domain replaces it. */
    if (g_dial.learned[0] == '\0' && g_dial.imsi[0] != '\0')
        snprintf(g_dial.learned, sizeof(g_dial.learned), "%s", g_dial.imsi);

    /* sip-learned without a domain would dial an empty R-URI domain, so tel is kept until one is seen. With
       the IMSI domain it dials the same as sip-imsi. */
    if (g_dial.mode == DIAL_SIP_LEARNED && g_dial.learned[0] == '\0')
        g_dial.mode = DIAL_TEL;
    else if (g_dial.mode == DIAL_SIP_LEARNED && strcmp(g_dial.learned, g_dial.imsi) == 0)
        g_dial.mode = DIAL_SIP_IMSI;
}

int dial_call_active(void)
{
    char buf[2048];
    if (read_file(PHONE_STATUS, buf, sizeof(buf)) < 0)
        return 0;
    return strstr(buf, "phone_active:b:true") != NULL;
}

void dial_state_scan_log(void)
{
    char *buf = malloc(LOG_MAX);
    const char *cmd;
    int n;

    if (!buf)
        return;

    cmd = access("/usr/bin/slog2info", X_OK) == 0 ? "/usr/bin/slog2info -b ims_rrm"
                                                  : "slog2info -b ims_rrm";
    n = run_cmd_capture(cmd, buf, LOG_MAX);
    if (n > 0)
    {
        char domain[128];

        if (dial_sip_log_learned_domain(buf, domain, sizeof(domain)))
        {
            /* A log with only the IMSI domain must not replace an operator domain learned before. */
            int imsi_over_learned = strcmp(domain, g_dial.imsi) == 0 && g_dial.learned[0] &&
                                    strcmp(g_dial.learned, g_dial.imsi) != 0;
            if (!imsi_over_learned && strcmp(domain, g_dial.learned) != 0)
            {
                snprintf(g_dial.learned, sizeof(g_dial.learned), "%s", domain);
                if (g_dial.carrier_id > 0)
                {
                    char path[512];
                    snprintf(path, sizeof(path), "%s/learned-domains", g_data_path);
                    write_kv(path, g_dial.carrier_id, domain);
                }
            }
        }
        dial_sip_log_last_call(buf, &g_dial.call);
    }
    free(buf);
}

dial_format_t dial_state_format(void)
{
    return g_dial.mode;
}

const char *dial_state_home_domain(void)
{
    return g_dial.mode == DIAL_SIP_LEARNED ? g_dial.learned : "";
}

int dial_state_voice_off(void)
{
    return g_dial.selection == DIAL_SELECT_OFF ||
           (g_dial.selection == DIAL_SELECT_AUTO && g_dial.auto_state == DIAL_AUTO_OFF);
}

dial_selection_t dial_state_selection(void)
{
    return g_dial.selection;
}
