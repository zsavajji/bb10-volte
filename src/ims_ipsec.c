/* io-pkt holds at most 32 IPsec SAs, and each IMS registration of ims_rrm makes 4 transport-mode ones through
   vpn_pps. A vpn_pps restart and some re-registrations over Wi-Fi leave theirs in the kernel with their
   policies; once the table is full a registration gets 2 of its 4 and calls stop arriving over IMS. Tunnel-mode
   entries belong to a Wi-Fi calling or VPN tunnel and are left alone. */
#include "ims_ipsec.h"
#include "platform_file.h"
#include "platform_log.h"
#include "platform_paths.h"
#include "platform_proc.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define SETKEY "/sbin/setkey"
#define WORD_MAX 80
#define LINE_SIZE 256
/* What an address, a port or an upper protocol is made of: nothing setkey would read as syntax. */
#define WORD_CHARS "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789:.[]/%-"

/* Startup and the monitor (or reconnect) thread never run these at the same time, as with vpn_pps_drop_epdg().
   A full SAD of 32 SAs prints about 20 KB. setkey's output holds the keys: it is never logged. */
static char g_sad[32768];

static int indented(const char *line)
{
    return *line == ' ' || *line == '\t';
}

/* Copies the next line of *text into line and moves past it; 0 at the end. A line too long for line becomes
   "\t" or "!": still a detail line or a header, but one that matches nothing. */
static int next_line(const char **text, char line[LINE_SIZE])
{
    const char *s = *text;
    size_t len = strcspn(s, "\n");

    if (!*s)
        return 0;
    *text = s + len + (s[len] == '\n');
    if (len >= LINE_SIZE)
        strcpy(line, indented(s) ? "\t" : "!");
    else
    {
        memcpy(line, s, len);
        line[len] = '\0';
    }
    return 1;
}

/* The next blank-separated word of *s into word, moving past it. 0 when there is none, or it is longer than
   WORD_MAX or has a character outside allowed. */
static int take_word(const char **s, char word[WORD_MAX + 1], const char *allowed)
{
    const char *p = *s + strspn(*s, " \t");
    size_t len = strcspn(p, " \t");

    *s = p + len;
    if (len == 0 || len > WORD_MAX || strspn(p, allowed) < len)
        return 0;
    memcpy(word, p, len);
    word[len] = '\0';
    return 1;
}

typedef struct
{
    char *out;
    size_t size, used;
    int count, full;
} cmds_t;

static void add_cmd(cmds_t *c, const char *fmt, ...)
{
    va_list ap;
    int len;

    if (c->full)
        return;
    va_start(ap, fmt);
    len = vsnprintf(c->out + c->used, c->size - c->used, fmt, ap);
    va_end(ap);
    if (len < 0 || (size_t)len >= c->size - c->used)
        c->full = 1;
    else
    {
        c->used += (size_t)len;
        c->count++;
    }
}

/* An SA is a header "<src> <dst> " and, on the first detail line, "<proto> mode=<mode> spi=<dec>(0x<hex>) ...". */
static void sad_deletes(const char *sad, cmds_t *c)
{
    char line[LINE_SIZE], src[WORD_MAX + 1], dst[WORD_MAX + 1], proto[WORD_MAX + 1];
    int header = 0; /* a valid header waits for its SA line */

    while (next_line(&sad, line))
    {
        const char *p = line;
        if (!indented(line))
        {
            header = *line && take_word(&p, src, WORD_CHARS) && take_word(&p, dst, WORD_CHARS);
            continue;
        }
        if (!header)
            continue;
        header = 0;

        const char *spi = strstr(line, "spi=");
        if (!take_word(&p, proto, "abcdefghijklmnopqrstuvwxyz-") || !strstr(line, "mode=transport") || !spi)
            continue;
        spi += 4 + strspn(spi + 4, "0123456789");
        size_t hex = strncmp(spi, "(0x", 3) == 0 ? strspn(spi + 3, "0123456789abcdefABCDEF") : 0;
        if (hex >= 1 && hex <= 8 && spi[3 + hex] == ')')
            add_cmd(c, "delete %s %s %s 0x%.*s;\n", src, dst, proto, (int)hex, spi + 3);
    }
}

/* A policy is a header "<src> <dst> <upper>", a first detail line "<dir> <policy>", then its requests
   "<proto>/<mode>/<endpoints>/<level>". */
static void spd_deletes(const char *spd, cmds_t *c)
{
    char line[LINE_SIZE], src[WORD_MAX + 1], dst[WORD_MAX + 1], upper[WORD_MAX + 1], dir[WORD_MAX + 1];
    int entry = 0; /* 1: a valid header; 2: and its direction; 3: and a transport-mode request */

    for (;;)
    {
        int more = next_line(&spd, line);
        const char *p = line;

        if (!more || !indented(line))
        {
            if (entry == 3)
                add_cmd(c, "spddelete %s %s %s -P %s;\n", src, dst, upper, dir);
            if (!more)
                return;
            entry = *line && take_word(&p, src, WORD_CHARS) && take_word(&p, dst, WORD_CHARS) &&
                    take_word(&p, upper, WORD_CHARS);
        }
        else if (entry == 1)
        {
            int ok = take_word(&p, dir, WORD_CHARS) && (!strcmp(dir, "in") || !strcmp(dir, "out") || !strcmp(dir, "fwd"));
            entry = ok ? 2 : 0;
        }
        else if (entry == 2 && strstr(line, "/transport/"))
            entry = 3;
    }
}

int ims_ipsec_build_delete(const char *sad, const char *spd, char *out, size_t n)
{
    cmds_t c = {out, n, 0, 0, 0};

    if (n == 0)
        return -1;
    out[0] = '\0';
    sad_deletes(sad, &c);
    spd_deletes(spd, &c);
    if (c.full)
    {
        out[0] = '\0';
        return -1;
    }
    return c.count;
}

/* Every SA, tunnel-mode ones too: the kernel's limit is on all of them. */
static int count_sas(const char *sad)
{
    char line[LINE_SIZE];
    int count = 0;

    while (next_line(&sad, line))
        count += indented(line) && strstr(line, " mode=");
    return count;
}

int ims_ipsec_sa_count(void)
{
    if (run_cmd_capture(SETKEY " -D 2>/dev/null", g_sad, sizeof(g_sad)) < 0)
        return -1;
    return count_sas(g_sad);
}

int ims_ipsec_clear(void)
{
    static char spd[16384], cmds[16384];
    char path[512];
    char *args[] = {SETKEY, "-f", path, NULL};
    int count, rc;

    if (run_cmd_capture(SETKEY " -D 2>/dev/null", g_sad, sizeof(g_sad)) < 0)
        return -1;
    if (run_cmd_capture(SETKEY " -DP 2>/dev/null", spd, sizeof(spd)) < 0)
        spd[0] = '\0';
    count = ims_ipsec_build_delete(g_sad, spd, cmds, sizeof(cmds));
    if (count < 0)
        log_msg("[BBE] IPSEC_SA: too many entries to remove");
    if (count <= 0)
        return count;

    snprintf(path, sizeof(path), "%s/ipsec-clear.txt", RUN_PATH);
    rc = write_file(path, cmds, 0600) == 0 ? run_cmd_spawn(args, NULL) : -1;
    unlink(path);
    if (rc != 0)
    {
        log_msg("[BBE] IPSEC_SA: could not remove stale entries");
        return -1;
    }
    log_msg("[BBE] IPSEC_SA: %d stale entries removed", count);
    return count;
}
