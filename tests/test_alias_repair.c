/* Run with `make test`. Builds wifi_alias.c against a fake ifconfig. */
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* The real header needs QNX's slog2. */
#define PLATFORM_PATHS_H
#define PLATFORM_LOG_H
int run_cmd_spawn(char *const argv[], const char *log_path);
int run_cmd_capture(const char *cmd, char *out, size_t max_len);
void log_msg(const char *fmt, ...);
#define sleep(seconds) 0

#include "../src/wifi_alias.c"

#undef sleep

/* As the Passport printed it: alias0 kept its input after the tunnel went down. */
static const char k_broken[] =
    "msm2: flags=8890<POINTOPOINT,NOARP,SIMPLEX,MULTICAST> mtu 1514\n"
    "\taddress: 02:00:00:00:00:02\n"
    "\tmedia: Ethernet autoselect\n"
    "\tinput: 0 packets, 0 bytes\n"
    "\toutput: 0 packets, 0 bytes\n"
    "alias3: flags=0\n"
    "\tinput: 0 packets, 0 bytes\n"
    "\toutput: 0 packets, 0 bytes\n"
    "alias0: flags=0\n"
    "\tinput iface:\tmsm0\n"
    "\tinput: 52 packets, 0 bytes\n"
    "\toutput: 5 packets, 2148 bytes, 1 error\n";

static const char k_healthy[] =
    "alias3: flags=0\n"
    "\tinput: 0 packets, 0 bytes\n"
    "alias0: flags=0\n"
    "\tinput iface:\tmsm0\n"
    "\toutput iface:\tmsm0\n"
    "\tinput: 52 packets, 0 bytes\n";

static const char *g_captures[2];
static int g_ncaptures;
static int g_capture_fail;
static char g_calls[48][128];
static const char *g_fib[16]; /* getfib output per alias; NULL: the command fails */
static int g_ncalls;

int run_cmd_capture(const char *cmd, char *out, size_t max_len)
{
    unsigned unit;
    if (sscanf(cmd, "ifconfig alias%u getfib", &unit) == 1)
    {
        if (unit >= 16 || !g_fib[unit])
            return -1;
        snprintf(out, max_len, "%s", g_fib[unit]);
        return (int)strlen(out);
    }
    if (g_capture_fail || g_ncaptures >= 2)
        return g_capture_fail;
    snprintf(out, max_len, "%s", g_captures[g_ncaptures++]);
    return (int)strlen(out);
}

int run_cmd_spawn(char *const argv[], const char *log_path)
{
    assert(log_path == NULL);
    char *out = g_calls[g_ncalls++];
    out[0] = '\0';
    for (int i = 0; argv[i]; i++)
        snprintf(out + strlen(out), 128 - strlen(out), "%s%s", i ? " " : "", argv[i]);
    return 0;
}

void log_msg(const char *fmt, ...)
{
    (void)fmt;
}

static unsigned g_up;
static int scan(const char *text, unsigned *present, struct alias_fault *f)
{
    return wifi_alias_scan(text, present, &g_up, f, 8);
}

static void start(const char *first, const char *second, int fail)
{
    g_captures[0] = first;
    g_captures[1] = second;
    g_ncaptures = g_ncalls = 0;
    g_capture_fail = fail;
}

int main(void)
{
    struct alias_fault f[8];
    unsigned present;

    assert(scan(k_broken, &present, f) == 1);
    assert(present == ((1u << 0) | (1u << 3)));
    assert(g_up == 0);

    /* IFF_UP is bit 0 of the hex flags. */
    assert(scan("alias2: flags=8843<UP,BROADCAST>\nalias4: flags=8842<BROADCAST>\nalias6: flags=1<UP>\n", &present, f) == 0);
    assert(g_up == ((1u << 2) | (1u << 6)));
    assert(strcmp(f[0].alias, "alias0") == 0 && strcmp(f[0].input, "msm0") == 0);

    /* A bound alias, the output line before or after the input. */
    assert(scan(k_healthy, &present, f) == 0);
    assert(scan("alias0: flags=0\n\toutput iface:\tmsm0\n\tinput iface:\tmsm0\n", &present, f) == 0);
    assert(present == 1u);

    /* Two inputs, on two lines or on one. */
    assert(scan("alias2: flags=0\n\tinput iface:\tmsm0\n\tinput iface:\tmsm1\n", &present, f) == 2);
    assert(strcmp(f[0].input, "msm0") == 0 && strcmp(f[1].input, "msm1") == 0);
    assert(scan("alias2: flags=0\n\tinput iface:\tmsm0\tmsm1\n", &present, f) == 2);
    assert(strcmp(f[1].alias, "alias2") == 0 && strcmp(f[1].input, "msm1") == 0);

    /* Only an output is fine. Units past 15, other names and other interfaces don't count. */
    assert(scan("alias1: flags=0\n\toutput iface:\tmsm0\n", &present, f) == 0 && present == 2u);
    assert(scan("alias16: flags=0\n\tinput iface:\tmsm0\n"
                "aliasX: flags=0\n\tinput iface:\tmsm0\n"
                "alias03: flags=0\n\tinput iface:\tmsm0\n"
                "msm0: flags=0\n\tinput iface:\tmsm1\n",
                &present, f) == 0);
    assert(present == 0);

    /* No newline at the end, and a name too long to be an interface. */
    assert(scan("alias5: flags=0\n\tinput iface:\tmsm0", &present, f) == 1 && present == 32u);
    assert(scan("alias5: flags=0\n\tinput iface:\tabcdefghijklmnopq msm1", &present, f) == 1);
    assert(strcmp(f[0].input, "msm1") == 0);
    assert(scan("averyveryverylongname0: flags=0\n\tinput iface:\tmsm0\n", &present, f) == 0);
    assert(scan("", &present, f) == 0 && present == 0);

    /* Every missing unit is created and added to FIB 15, every alias is marked up, then the fault both scans
       saw is cleared. */
    start(k_broken, k_broken, 0);
    assert(wifi_alias_repair() == 1);
    assert(g_ncalls == 28 + 16 + 1);
    assert(strcmp(g_calls[0], "ifconfig alias1 create") == 0);
    assert(strcmp(g_calls[1], "ifconfig alias1 addfib 15") == 0);
    assert(strcmp(g_calls[2], "ifconfig alias2 create") == 0);
    assert(strcmp(g_calls[4], "ifconfig alias4 create") == 0);
    assert(strcmp(g_calls[26], "ifconfig alias15 create") == 0);
    assert(strcmp(g_calls[27], "ifconfig alias15 addfib 15") == 0);
    assert(strcmp(g_calls[28], "ifconfig alias0 up") == 0);
    assert(strcmp(g_calls[43], "ifconfig alias15 up") == 0);
    assert(strcmp(g_calls[44], "ifconfig alias0 -aliasif msm0 in") == 0);

    /* A bind caught halfway: gone on the second look, so nothing is dropped. */
    start(k_broken, k_healthy, 0);
    assert(wifi_alias_repair() == 0);
    assert(g_ncalls == 28 + 16);
    for (int i = 0; i < g_ncalls; i++)
        assert(strstr(g_calls[i], "-aliasif") == NULL);

    /* An alias already up is left alone. */
    start("alias0: flags=1<UP>\n\toutput iface:\tmsm0\n", "", 0);
    assert(wifi_alias_repair() == 0);
    for (int i = 0; i < g_ncalls; i++)
        assert(strcmp(g_calls[i], "ifconfig alias0 up") != 0);
    assert(g_ncalls == 30 + 15);

    /* FIB 15: only aliases whose mask lacks bit 15 are added; unreadable ones are left alone. */
    for (int i = 0; i < 16; i++)
        g_fib[i] = "\talias fibmask = 8001\n";
    g_fib[0] = "\talias0 fibmask = 1\n";     /* fresh: FIB 0 only */
    g_fib[3] = "\talias3 fibmask = 8011\n";  /* as msm0 */
    g_fib[5] = NULL;                          /* getfib failed */
    g_fib[7] = "garbage\n";
    g_fib[9] = "\talias9 fibmask = 7fff\n";  /* every FIB but 15 */
    g_ncalls = 0;
    assert(wifi_alias_add_fib() == 2);
    assert(g_ncalls == 2);
    assert(strcmp(g_calls[0], "ifconfig alias0 addfib 15") == 0);
    assert(strcmp(g_calls[1], "ifconfig alias9 addfib 15") == 0);

    /* After a reload: only aliases that exist and are down are raised; nothing created, nothing dropped. */
    start(k_broken, k_broken, 0);
    assert(wifi_alias_raise() == 2);
    assert(g_ncalls == 2);
    assert(strcmp(g_calls[0], "ifconfig alias0 up") == 0);
    assert(strcmp(g_calls[1], "ifconfig alias3 up") == 0);
    start("alias0: flags=1<UP>\n\toutput iface:\tmsm0\n", "", 0);
    assert(wifi_alias_raise() == 0 && g_ncalls == 0);
    start(k_broken, k_broken, -1);
    assert(wifi_alias_raise() == 0 && g_ncalls == 0);

    /* No scan, no change. */
    start(k_broken, k_broken, -1);
    assert(wifi_alias_repair() == 0 && g_ncalls == 0);
    start(k_broken, k_broken, 0);
    g_captures[0] = "";
    assert(wifi_alias_repair() == 0 && g_ncalls == 0);

    puts("alias repair tests passed");
    return 0;
}
