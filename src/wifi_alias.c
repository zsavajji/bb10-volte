#include "wifi_alias.h"
#include "platform_log.h"
#include "platform_proc.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define ALIAS_FIB 15 /* cellular-control's FIB: msm0, msm1 and bcm0 read fibmask 8011 (0, 4 and 15) */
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

/* "input: 52 packets" is a counter, so only "input iface:" and "output iface:" match. Every name
   after the colon counts, on one line or many. */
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

int wifi_alias_scan(const char *text, unsigned *present, unsigned *up, struct alias_fault *faults, int max)
{
    char inputs[ALIAS_MAX_INPUTS][16];
    int unit = -1;
    int has_output = 0;
    int ninputs = 0;
    int nfaults = 0;
    const char *line = text;

    *present = 0;
    *up = 0;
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
            {
                *present |= 1u << unit;
                /* "aliasN: flags=8843<UP,...>": the flags are hex, IFF_UP is bit 0. */
                if (strtoul(strstr(line, ": flags=") + 8, NULL, 16) & 1)
                    *up |= 1u << unit;
            }
        }
        else if (unit >= 0)
            read_iface_line(line, len, &has_output, inputs, &ninputs);

        line = nl ? nl + 1 : line + len;
    }
}

static int scan_aliases(char *buf, size_t size, unsigned *present, unsigned *up, struct alias_fault *faults)
{
    int n = run_cmd_capture("ifconfig -v -a 2>/dev/null", buf, size);
    /* A full buffer may have cut a block before its output line. */
    if (n <= 0 || (size_t)n >= size - 1)
        return -1;
    return wifi_alias_scan(buf, present, up, faults, ALIAS_MAX_FAULTS);
}

static int fault_listed(const struct alias_fault *f, const struct alias_fault *list, int n)
{
    for (int i = 0; i < n; i++)
        if (strcmp(f->alias, list[i].alias) == 0 && strcmp(f->input, list[i].input) == 0)
            return 1;
    return 0;
}

/* cellular-control never marks an alias up, but ims_rrm's getLocalAddress (file 0x256746) takes the local
   address from getifaddrs() and skips interfaces without IFF_UP. On a down alias it found none, built the
   IPsec SAs with garbage (68.129.0.92 instead of 10.115.8.8, CoopVoce 2026-12-09) and the protected
   REGISTER was never sent. ims_rrm does not recover from that by itself: it stays in Registering until a
   restart, so an alias raised too late does not help (see the 0x25692a entry in ims_patch.c). */
static int raise_aliases(unsigned units)
{
    int raised = 0;
    for (int unit = 0; unit < ALIAS_UNITS; unit++)
    {
        char name[16];
        snprintf(name, sizeof(name), "alias%d", unit);
        char *args[] = {"ifconfig", name, "up", NULL};
        if ((units & (1u << unit)) && run_cmd_spawn(args, NULL) == 0)
            raised++;
    }
    if (raised > 0)
        log_msg("[BBE] ALIAS_UP: %d", raised);
    return raised;
}

int wifi_alias_raise(void)
{
    static char buf[16384];
    struct alias_fault faults[ALIAS_MAX_FAULTS];
    unsigned present;
    unsigned up;
    if (scan_aliases(buf, sizeof(buf), &present, &up, faults) < 0)
        return 0;
    return raise_aliases(present & ~up);
}

/* Works around three cellular-control faults. A tunnel teardown can leave an alias with an input and no
   output, which makes every bind of msm0 to it fail with "File exists". And it cannot use an alias it
   just created, so the first attempt after boot fails on all 16 (see wifi_alias_add_fib). */
int wifi_alias_repair(void)
{
    static char buf[16384];
    struct alias_fault first[ALIAS_MAX_FAULTS];
    struct alias_fault again[ALIAS_MAX_FAULTS];
    unsigned present;
    unsigned up;
    int created = 0;
    int repaired = 0;

    int nfirst = scan_aliases(buf, sizeof(buf), &present, &up, first);
    if (nfirst < 0)
        return 0;

    for (int unit = 0; unit < ALIAS_UNITS; unit++)
    {
        char name[16];
        if (present & (1u << unit))
            continue;
        snprintf(name, sizeof(name), "alias%d", unit);
        char *args[] = {"ifconfig", name, "create", NULL};
        char *fib[] = {"ifconfig", name, "addfib", "15", NULL};
        if (run_cmd_spawn(args, NULL) == 0)
        {
            created++;
            run_cmd_spawn(fib, NULL);
        }
    }
    if (created > 0)
        log_msg("[BBE] ALIAS_CREATED: %d", created);

    /* The units created just now were not up either. */
    raise_aliases(~up);

    if (nfirst == 0)
        return 0;

    /* ifconfig reads the output and the inputs with separate calls, so one snapshot taken during
       a bind can look broken. Act only on what two scans agree on. */
    sleep(1);
    int nagain = scan_aliases(buf, sizeof(buf), &present, &up, again);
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

/* createInterworkingIf (cellular-control file 0x3f138) reads the index of a new alias with if_nametoindex() before
   its net_enable adds the alias to FIB 15, so an alias outside FIB 15 gets index 0 ("Get interworking IFN(aliasN)
   index failed") and all 16 fail, even when the interface exists (2.51-44 created them with ifconfig). Its failed
   attempt leaves them in FIB 15, and the next attempt works. Seen 4 of 4 fresh starts: Vodafone IT x2, Koodo,
   Vodafone UA. That cellular-control looks up in FIB 15 is inferred from that order, not read. */
static int alias_in_fib(const char *name)
{
    char cmd[64];
    char out[128];
    snprintf(cmd, sizeof(cmd), "ifconfig %s getfib 2>/dev/null", name);
    if (run_cmd_capture(cmd, out, sizeof(out)) <= 0)
        return -1;
    const char *p = strstr(out, "fibmask = ");
    if (!p)
        return -1;
    return (int)((strtoul(p + 10, NULL, 16) >> ALIAS_FIB) & 1);
}

int wifi_alias_add_fib(void)
{
    int added = 0;
    for (int unit = 0; unit < ALIAS_UNITS; unit++)
    {
        char name[16];
        snprintf(name, sizeof(name), "alias%d", unit);
        char *args[] = {"ifconfig", name, "addfib", "15", NULL};
        if (alias_in_fib(name) == 0 && run_cmd_spawn(args, NULL) == 0)
            added++;
    }
    if (added > 0)
        log_msg("[BBE] ALIAS_FIB_ADDED: %d", added);
    return added;
}
