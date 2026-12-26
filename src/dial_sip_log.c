#include "dial_sip_log.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>

/* First URI in the line. *is_3gpp says whether its domain is the IMSI-derived one. */
static int domain_from_line(const char *line, char *out, size_t out_len, int *is_3gpp)
{
    const char *p = strstr(line, "sip:");

    while (p)
    {
        const char *at = strchr(p, '@');
        if (at)
        {
            const char *d = at + 1;
            size_t n = strcspn(d, ">;\"' \t\r\n");
            if (n > 3 && n < out_len)
            {
                if (n == 17 && strncmp(d, "anonymous.invalid", 17) == 0)
                    ;
                else
                {
                    memcpy(out, d, n);
                    out[n] = '\0';
                    *is_3gpp = n > 16 && strncmp(d + n - 16, ".3gppnetwork.org", 16) == 0;
                    return 1;
                }
            }
        }
        p = strstr(p + 4, "sip:");
    }
    return 0;
}

int dial_sip_log_learned_domain(const char *slog, char *out, size_t out_len)
{
    char *copy, *line, *save = NULL;
    char fallback[256] = "";
    int found = 0;

    if (!slog || !out || out_len == 0)
        return 0;
    out[0] = '\0';

    copy = strdup(slog);
    if (!copy)
        return 0;

    for (line = strtok_r(copy, "\n", &save); line; line = strtok_r(NULL, "\n", &save))
    {
        char cand[256];
        int is_3gpp = 0;

        /* Only our own identity: P-Associated-Uri (the spelling ims_rrm logs) and the reginfo aor. From/To carry
           the other party on incoming calls and reginfo <uri> holds contact IPs, which would poison the domain. */
        if (!(strstr(line, "P-Associated-URI") || strstr(line, "P-Associated-Uri") ||
              strstr(line, "aor=\"sip:")))
            continue;
        if (!domain_from_line(line, cand, sizeof(cand), &is_3gpp))
            continue;

        /* slog wraps the reginfo body, so a line can end inside the aor ("...3gppnetwork." with "org" on the
           next line). A domain that runs to the end of its line is not a whole one. */
        const char *at = strstr(line, cand);
        if (at && at[strlen(cand)] == '\0')
            continue;

        if (!is_3gpp)
        {
            /* The operator's own domain wins over the IMSI-derived one. */
            snprintf(out, out_len, "%s", cand);
            found = 1;
            break;
        }
        if (fallback[0] == '\0')
            snprintf(fallback, sizeof(fallback), "%s", cand);
    }

    /* No operator domain in the log: the IMPU uses the IMSI domain, which is still a valid learned domain. */
    if (!found && fallback[0])
    {
        snprintf(out, out_len, "%s", fallback);
        found = 1;
    }

    free(copy);
    return found;
}

static void uri_domain(const char *line, char *out, size_t out_len)
{
    const char *r = strstr(line, "R-URI: ");
    if (!r)
        return;
    r += 7;

    if (strncmp(r, "tel:", 4) == 0 || strncmp(r, "Tel:", 4) == 0)
    {
        snprintf(out, out_len, "tel:");
        return;
    }

    int is_3gpp = 0;
    domain_from_line(r, out, out_len, &is_3gpp);
}

void dial_sip_log_last_call(const char *slog, dial_call_t *call)
{
    char *copy, *line, *save = NULL;
    int have_call = 0;
    int detail_1223 = 0;
    int reg_subscribe = 0;

    memset(call, 0, sizeof(*call));
    if (!slog)
        return;

    copy = strdup(slog);
    if (!copy)
        return;

    for (line = strtok_r(copy, "\n", &save); line; line = strtok_r(NULL, "\n", &save))
    {
        /* After each registration ims_rrm subscribes to its own reg event, and that SUBSCRIBE logs the same
           createOutDialog line as a call: skip the one that follows it. */
        if (strstr(line, "SubscribeToRegInfo("))
        {
            reg_subscribe = 1;
        }
        else if (strstr(line, "createOutDialog(): R-URI:") && reg_subscribe)
        {
            reg_subscribe = 0;
        }
        else if (strstr(line, "createOutDialog(): R-URI:"))
        {
            const char *c;

            have_call = 1;
            call->connected = 0;
            call->in_progress = 1;
            call->code = 0;
            call->no_bearer = 0;
            call->uri[0] = '\0';
            uri_domain(line, call->uri, sizeof(call->uri));

            /* djb2 of the line, which holds the number: only the hash leaves this function, so a repeated log
               yields the same id and a new call a new one. */
            call->id = 5381;
            for (c = line; *c; c++)
                call->id = call->id * 33 + (unsigned char)*c;
        }
        else if (strstr(line, "Service Unavailable (1:223)"))
        {
            detail_1223 = 1;
        }
        else if (strstr(line, "INSUFFICIENT_BEARER_RESOURCES") ||
                 strstr(line, "INDICATION_OF_FAILED_RESOURCES_ALLOCATION") ||
                 strstr(line, "ASR: BEARER_RELEASED"))
        {
            call->no_bearer = 1;
        }
        /* State 2 is the answered call. State 4 is the end, which a refused call reaches straight from 0. */
        else if (strstr(line, "onDialogStateChange") && strstr(line, "=> 2"))
        {
            call->connected = 1;
            call->in_progress = 0;
        }
        else if (strstr(line, "onDialogEnded"))
        {
            const char *c = strstr(line, "code ");
            if (c)
                call->code = atoi(c + 5);
            call->in_progress = 0;
        }
    }

    if (!have_call)
        snprintf(call->result, sizeof(call->result), "no call seen");
    else if (call->in_progress)
        snprintf(call->result, sizeof(call->result), "in progress");
    else if (call->connected)
        snprintf(call->result, sizeof(call->result), "connected");
    else if (call->code == 503 && detail_1223)
        snprintf(call->result, sizeof(call->result), "503 (1:223)");
    else if (call->code == 503 && call->no_bearer)
        snprintf(call->result, sizeof(call->result), "503 (no voice bearer)");
    else if (call->code)
        snprintf(call->result, sizeof(call->result), "failed (%d)", call->code);
    else
        snprintf(call->result, sizeof(call->result), "unknown");

    free(copy);
}

int dial_call_refused(const dial_call_t *call)
{
    return !call->connected && call->code == 503 && !call->no_bearer;
}

bool dial_call_format(const dial_call_t *call, const char *imsi_domain, dial_format_t *format)
{
    if (call->uri[0] == '\0')
        return false;
    if (strcmp(call->uri, "tel:") == 0)
        *format = DIAL_TEL;
    else if (imsi_domain && strcmp(call->uri, imsi_domain) == 0)
        *format = DIAL_SIP_IMSI;
    else
        *format = DIAL_SIP_LEARNED;
    return true;
}
