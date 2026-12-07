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

#define LOG_MAX (768u * 1024u)

dial_state_t g_dial = {
    .carrier_id = -1,
    .mode = "tel",
    .selection = "auto",
    .auto_state = "testing",
    .call = {"no call seen"},
};

/* --- per-carrier data files (dial-modes / learned-domains) --- */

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
    return write_file(path, out, 0644);
}

/* --- automatic selection state, <carrier_id> <token> in dial-auto ---
   Tokens: manual | forced (VoLTE turned off by the user) | ok (confirmed) |
   off or off-<SIM hash> (VoLTE off, once "done") | auto | auto-<failed letters> (testing). */

void dial_state_save_auto(void)
{
    char path[512], tok[16];

    if (g_dial.carrier_id <= 0)
        return;
    if (strcmp(g_dial.selection, "off") == 0)
        snprintf(tok, sizeof(tok), "forced");
    else if (strcmp(g_dial.selection, "manual") == 0)
        snprintf(tok, sizeof(tok), "manual");
    else if (strcmp(g_dial.auto_state, "confirmed") == 0)
        snprintf(tok, sizeof(tok), "ok");
    else if (strcmp(g_dial.auto_state, "off") == 0 && g_dial.off_sim)
        snprintf(tok, sizeof(tok), "off-%08lx", g_dial.off_sim);
    else if (strcmp(g_dial.auto_state, "off") == 0)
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
    snprintf(g_dial.selection, sizeof(g_dial.selection), "auto");
    snprintf(g_dial.auto_state, sizeof(g_dial.auto_state), "testing");
    g_dial.failed[0] = '\0';
    g_dial.off_sim = 0;

    if (strcmp(tok, "manual") == 0)
        snprintf(g_dial.selection, sizeof(g_dial.selection), "manual");
    else if (strcmp(tok, "forced") == 0)
        snprintf(g_dial.selection, sizeof(g_dial.selection), "off");
    else if (strcmp(tok, "ok") == 0)
        snprintf(g_dial.auto_state, sizeof(g_dial.auto_state), "confirmed");
    else if (strcmp(tok, "off") == 0 || strcmp(tok, "done") == 0)
        snprintf(g_dial.auto_state, sizeof(g_dial.auto_state), "off");
    else if (strncmp(tok, "off-", 4) == 0)
    {
        snprintf(g_dial.auto_state, sizeof(g_dial.auto_state), "off");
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
        write_kv(path, g_dial.carrier_id, g_dial.mode);
    }
}

/* The stored state of a carrier at the start: mode, learned domain and the automatic token. */
void dial_state_load(int carrier_id)
{
    char tok[16];

    g_dial.carrier_id = carrier_id;

    snprintf(g_dial.imsi, sizeof(g_dial.imsi), "ims.mnc%03d.mcc%s.3gppnetwork.org", atoi(g_sim.mnc), g_sim.mcc);

    g_dial.mode[0] = '\0';
    g_dial.learned[0] = '\0';
    if (g_dial.carrier_id > 0)
    {
        char path[512];
        snprintf(path, sizeof(path), "%s/dial-modes", g_data_path);
        read_kv(path, g_dial.carrier_id, g_dial.mode, sizeof(g_dial.mode));
        snprintf(path, sizeof(path), "%s/learned-domains", g_data_path);
        read_kv(path, g_dial.carrier_id, g_dial.learned, sizeof(g_dial.learned));
        snprintf(path, sizeof(path), "%s/dial-auto", g_data_path);
        tok[0] = '\0';
        read_kv(path, g_dial.carrier_id, tok, sizeof(tok));
        load_auto(tok);

        /* Another SIM of the same carrier may be on a contract that allows VoLTE. */
        if (g_sim.id && strcmp(g_dial.selection, "auto") == 0 && strcmp(g_dial.auto_state, "off") == 0)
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
                snprintf(g_dial.auto_state, sizeof(g_dial.auto_state), "testing");
                snprintf(g_dial.auto_note, sizeof(g_dial.auto_note), "New SIM: trying VoLTE again");
                dial_state_save_auto();
                log_msg("[BBE] DIAL_AUTO: new SIM, VoLTE back on");
            }
        }
    }

    if (g_dial.mode[0] == '\0')
    {
        char domain[128];
        if (g_dial.carrier_id > 0 &&
            ims_lookup_home_domain(g_data_path, g_dial.carrier_id, domain, sizeof(domain)) == 0)
        {
            snprintf(g_dial.mode, sizeof(g_dial.mode), "sip-learned");
            snprintf(g_dial.learned, sizeof(g_dial.learned), "%s", domain);
        }
        else
        {
            snprintf(g_dial.mode, sizeof(g_dial.mode), "tel");
        }
    }

    /* The IMSI-derived domain is always known from the SIM: use it as the initial learned
       domain so the toggle is available on carriers whose IMPU lives in 3gppnetwork.org.
       A scan that finds the operator's own domain replaces it. */
    if (g_dial.learned[0] == '\0' && g_dial.imsi[0] != '\0')
        snprintf(g_dial.learned, sizeof(g_dial.learned), "%s", g_dial.imsi);

    /* sip-learned without a domain would dial an empty R-URI domain: keep tel until one is seen.
       With the IMSI domain it dials the same as sip-imsi, only through the patched setter. */
    if (strcmp(g_dial.mode, "sip-learned") == 0 && g_dial.learned[0] == '\0')
        snprintf(g_dial.mode, sizeof(g_dial.mode), "tel");
    else if (strcmp(g_dial.mode, "sip-learned") == 0 && strcmp(g_dial.learned, g_dial.imsi) == 0)
        snprintf(g_dial.mode, sizeof(g_dial.mode), "sip-imsi");
}

int dial_call_active(void)
{
    char buf[2048];
    if (read_file(PHONE_STATUS, buf, sizeof(buf)) < 0)
        return 0;
    return strstr(buf, "phone_active:b:true") != NULL;
}

/* --- sip log, read only when the app asks --- */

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

        if (volte_settings_parse_learned_domain(buf, domain, sizeof(domain)))
        {
            if (strcmp(domain, g_dial.learned) != 0)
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
        volte_settings_parse_last_call(buf, &g_dial.call);
    }
    free(buf);
}

const char *volte_settings_mode(void)
{
    return g_dial.mode;
}

const char *volte_settings_domain(void)
{
    return strcmp(g_dial.mode, "sip-learned") == 0 ? g_dial.learned : "";
}

int volte_settings_voice_off(void)
{
    return strcmp(g_dial.selection, "off") == 0 ||
           (strcmp(g_dial.selection, "auto") == 0 && strcmp(g_dial.auto_state, "off") == 0);
}

const char *volte_settings_selection(void)
{
    return g_dial.selection;
}
