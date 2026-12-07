#include "app_parse.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *trim(char *s)
{
    char *end;
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '"')
        s++;
    end = s + strlen(s);
    while (end > s && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '"'))
        *--end = '\0';
    return s;
}

int volte_settings_parse_request(const char *text, char *mode, size_t mode_len,
                                 char *request, size_t request_len, int *refresh, int *debug,
                                 char *knob, size_t knob_len, char *action, size_t action_len)
{
    char *copy, *line, *save = NULL;
    int have_request = 0;

    if (mode_len)
        mode[0] = '\0';
    if (request_len)
        request[0] = '\0';
    if (knob_len)
        knob[0] = '\0';
    if (action_len)
        action[0] = '\0';
    if (refresh)
        *refresh = 0;
    if (debug)
        *debug = 0;
    if (!text)
        return 0;

    copy = strdup(text);
    if (!copy)
        return 0;

    for (line = strtok_r(copy, "\n", &save); line; line = strtok_r(NULL, "\n", &save))
    {
        char *eq = strchr(line, '=');
        char *key, *value;

        if (!eq)
            continue;
        *eq = '\0';
        key = trim(line);
        value = trim(eq + 1);

        if (strcmp(key, "mode") == 0)
            snprintf(mode, mode_len, "%s", value);
        else if (strcmp(key, "knob") == 0 && knob_len)
            snprintf(knob, knob_len, "%s", value);
        else if (strcmp(key, "action") == 0 && action_len)
            snprintf(action, action_len, "%s", value);
        else if (strcmp(key, "request") == 0)
        {
            snprintf(request, request_len, "%s", value);
            have_request = 1;
        }
        else if (strcmp(key, "refresh") == 0 && refresh)
            *refresh = atoi(value) != 0;
        else if (strcmp(key, "debug") == 0 && debug)
            *debug = atoi(value) != 0;
    }

    free(copy);
    return have_request;
}

int volte_settings_parse_apn(const char *xml, const char *service, char *out, size_t out_len)
{
    char name[96];
    const char *p, *end, *apn, *stop;
    int n;
    size_t len;

    if (!out || out_len == 0)
        return 0;
    out[0] = '\0';
    if (!xml || !service)
        return 0;
    n = snprintf(name, sizeof(name), "<Name>%s</Name>", service);
    if (n < 0 || (size_t)n >= sizeof(name) || !(p = strstr(xml, name)))
        return 0;
    p += n;

    /* Only this service's block: a service without an APN must not take the next one's. */
    end = strstr(p, "</ServiceConfiguration>");
    if (!end)
        end = p + strlen(p);
    apn = strstr(p, "<APN>");
    if (!apn || apn >= end)
        return 0;
    apn += 5;
    stop = strstr(apn, "</APN>");
    if (!stop)
        return 0;

    while (apn < stop && isspace((unsigned char)*apn))
        apn++;
    while (stop > apn && isspace((unsigned char)stop[-1]))
        stop--;
    len = (size_t)(stop - apn);
    if (len == 0 || len >= out_len || memchr(apn, '\n', len) || memchr(apn, '<', len))
        return 0;
    memcpy(out, apn, len);
    out[len] = '\0';
    return 1;
}
