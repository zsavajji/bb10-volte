#include "wifi_alias.h"
#include "platform_log.h"
#include "platform_proc.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define ALIAS_MAX_INPUTS 8
#define ALIAS_MAX_FAULTS 32

/* Only "aliasN: flags=" with N in 0 to 15 counts. Returns N, or -1. */
static int alias_unit(const char *line, size_t len)
{
    char name[16];
    char check[16];
    unsigned unit;
    const char *colon = memchr(line, ':', len);

    if (!colon)
        return -1;
    size_t n = (size_t)(colon - line);
    if (n == 0 || n >= sizeof(name) || (size_t)(line + len - colon) < 8 || memcmp(colon, ": flags=", 8) != 0)
        return -1;
    memcpy(name, line, n);
    name[n] = '\0';

    if (sscanf(name, "alias%u", &unit) != 1 || unit >= ALIAS_UNITS)
        return -1;
    /* sscanf also takes "alias03" or "alias+3", which are other names. */
    snprintf(check, sizeof(check), "alias%u", unit);
    return strcmp(check, name) == 0 ? (int)unit : -1;
}

/* "input: 52 packets" is a counter, so only "input iface:" and "output iface:" match. How several
   inputs are printed is not known, so every name after the colon counts, on one line or many. */
static void read_iface_line(const char *line, size_t len, int *has_output, char inputs[][16], int *ninputs)
{
    const char *p = line;
    const char *end = line + len;
    int input;

    while (p < end && (*p == ' ' || *p == '\t'))
        p++;
    if (end - p >= 12 && memcmp(p, "input iface:", 12) == 0)
    {
        input = 1;
        p += 12;
    }
    else if (end - p >= 13 && memcmp(p, "output iface:", 13) == 0)
    {
        input = 0;
        p += 13;
    }
    else
        return;

    for (;;)
    {
        while (p < end && isspace((unsigned char)*p))
            p++;
        if (p == end)
            return;
        const char *name = p;
        while (p < end && !isspace((unsigned char)*p))
            p++;
        size_t n = (size_t)(p - name);

        if (!input)
        {
            *has_output = 1;
            return;
        }
        /* A cut name would drop the wrong interface. */
        if (n < 16 && *ninputs < ALIAS_MAX_INPUTS)
        {
            memcpy(inputs[*ninputs], name, n);
            inputs[*ninputs][n] = '\0';
            (*ninputs)++;
        }
    }
}

int wifi_alias_scan(const char *text, unsigned *present, struct alias_fault *faults, int max)
{
    char inputs[ALIAS_MAX_INPUTS][16];
    int unit = -1;
    int has_output = 0;
    int ninputs = 0;
    int nfaults = 0;
    const char *line = text;

    *present = 0;
    for (;;)
    {
        const char *nl = strchr(line, '\n');
        size_t len = nl ? (size_t)(nl - line) : strlen(line);
        int at_end = *line == '\0';

        /* The output line may come after the inputs, so a block is judged only when it ends. */
        if (at_end || !isspace((unsigned char)line[0]))
        {
            for (int i = 0; unit >= 0 && !has_output && i < ninputs && nfaults < max; i++)
            {
                snprintf(faults[nfaults].alias, sizeof(faults[nfaults].alias), "alias%d", unit);
                snprintf(faults[nfaults].input, sizeof(faults[nfaults].input), "%s", inputs[i]);
                nfaults++;
            }
            if (at_end)
                return nfaults;

            has_output = 0;
            ninputs = 0;
            unit = alias_unit(line, len);
            if (unit >= 0)
                *present |= 1u << unit;
        }
        else if (unit >= 0)
            read_iface_line(line, len, &has_output, inputs, &ninputs);

        line = nl ? nl + 1 : line + len;
    }
}

static int scan_aliases(char *buf, size_t size, unsigned *present, struct alias_fault *faults)
{
    int n = run_cmd_capture("ifconfig -v -a 2>/dev/null", buf, size);
    /* A full buffer may have cut a block before its output line. */
    if (n <= 0 || (size_t)n >= size - 1)
        return -1;
    return wifi_alias_scan(buf, present, faults, ALIAS_MAX_FAULTS);
}

static int fault_listed(const struct alias_fault *f, const struct alias_fault *list, int n)
{
    for (int i = 0; i < n; i++)
        if (strcmp(f->alias, list[i].alias) == 0 && strcmp(f->input, list[i].input) == 0)
            return 1;
    return 0;
}

/*
 * Two stock bugs in how cellular-control uses the Wi-Fi calling aliases. A tunnel teardown can
 * leave an alias with an input interface and no output, and from then on every bind of msm0 to it
 * fails with "File exists": the LTE IMS bearer never connects. And cellular-control can't use an
 * alias it has just created itself, so the first attempt after boot fails on all 16.
 */
int wifi_alias_repair(void)
{
    static char buf[16384];
    struct alias_fault first[ALIAS_MAX_FAULTS];
    struct alias_fault again[ALIAS_MAX_FAULTS];
    unsigned present;
    int created = 0;
    int repaired = 0;

    int nfirst = scan_aliases(buf, sizeof(buf), &present, first);
    if (nfirst < 0)
        return 0;

    for (int unit = 0; unit < ALIAS_UNITS; unit++)
    {
        char name[16];
        if (present & (1u << unit))
            continue;
        snprintf(name, sizeof(name), "alias%d", unit);
        char *args[] = {"ifconfig", name, "create", NULL};
        if (run_cmd_spawn(args, NULL) == 0)
            created++;
    }
    if (created > 0)
        log_msg("[BBE] ALIAS_CREATED: %d", created);

    if (nfirst == 0)
        return 0;

    /* ifconfig reads the output and the inputs with separate calls, so one snapshot taken during
       a bind can look broken. Act only on what two scans agree on. */
    sleep(1);
    int nagain = scan_aliases(buf, sizeof(buf), &present, again);
    for (int i = 0; i < nfirst; i++)
    {
        if (!fault_listed(&first[i], again, nagain))
            continue;
        char *args[] = {"ifconfig", first[i].alias, "-aliasif", first[i].input, "in", NULL};
        if (run_cmd_spawn(args, NULL) == 0)
        {
            repaired++;
            log_msg("[BBE] ALIAS_REPAIRED: %s had input %s and no output", first[i].alias, first[i].input);
        }
        else
            log_msg("[BBE] ALIAS_REPAIR_FAILED: %s %s", first[i].alias, first[i].input);
    }
    return repaired;
}
