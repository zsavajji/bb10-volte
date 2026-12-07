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
static char g_calls[32][128];
static int g_ncalls;

int run_cmd_capture(const char *cmd, char *out, size_t max_len)
{
    (void)cmd;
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

static int scan(const char *text, unsigned *present, struct alias_fault *f)
{
    return wifi_alias_scan(text, present, f, 8);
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

    /* Every missing unit is created, then the fault both scans saw is cleared. */
    start(k_broken, k_broken, 0);
    assert(wifi_alias_repair() == 1);
    assert(g_ncalls == 15);
    assert(strcmp(g_calls[0], "ifconfig alias1 create") == 0);
    assert(strcmp(g_calls[1], "ifconfig alias2 create") == 0);
    assert(strcmp(g_calls[2], "ifconfig alias4 create") == 0);
    assert(strcmp(g_calls[13], "ifconfig alias15 create") == 0);
    assert(strcmp(g_calls[14], "ifconfig alias0 -aliasif msm0 in") == 0);

    /* A bind caught halfway: gone on the second look, so nothing is dropped. */
    start(k_broken, k_healthy, 0);
    assert(wifi_alias_repair() == 0);
    assert(g_ncalls == 14);
    for (int i = 0; i < g_ncalls; i++)
        assert(strstr(g_calls[i], "-aliasif") == NULL);

    /* No scan, no change. */
    start(k_broken, k_broken, -1);
    assert(wifi_alias_repair() == 0 && g_ncalls == 0);
    start(k_broken, k_broken, 0);
    g_captures[0] = "";
    assert(wifi_alias_repair() == 0 && g_ncalls == 0);

    puts("alias repair tests passed");
    return 0;
}
