/* Host test for src/switches.c: the registry of flag files, against a real temp directory. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The real header needs QNX's slog2. */
#define PLATFORM_LOG_H
#define LOG_VERBOSE(...) ((void)0)

#include "../src/switches.c"

char g_data_path[512];

static const char *g_names[SWITCH_COUNT] = {
    "force-ims-voice", "rtcp-bw",       "no-cs",     "data-reattach", "ims-without-data",
    "sms-over-ims",    "wifi-calling",  "ims-signalling", "gps-release", "ims-ipv6", "sip-udp",
    "crypto-iv",       "no-sip-instance", "default-fgi"};
static const bool g_per_carrier[SWITCH_COUNT] = {false, true, true, false, false, false, false, true, false, true, false,
                                                 false, true, true};

static void test_names(void)
{
    int i;
    switch_id_t id;

    assert(SWITCH_COUNT == 14 && SWITCH_APP_COUNT == 9);
    for (i = 0; i < SWITCH_COUNT; i++)
    {
        assert(strcmp(switch_name((switch_id_t)i), g_names[i]) == 0);
        assert(switch_per_carrier((switch_id_t)i) == g_per_carrier[i]);
        assert(switch_from_name(g_names[i], &id) && id == (switch_id_t)i);
    }
    assert(!switch_from_name("bogus", &id));
    assert(!switch_from_name("", &id));
    assert(!switch_from_name("no-cs-70", &id));
    assert(!switch_from_name("RTCP-BW", &id));
}

static void test_paths(void)
{
    char p[600], tiny[8];

    snprintf(g_data_path, sizeof(g_data_path), "/d");
    assert(switch_path(SWITCH_DATA_REATTACH, 0, p, sizeof(p)) == 0 && strcmp(p, "/d/data-reattach") == 0);
    /* a global switch ignores the carrier id */
    assert(switch_path(SWITCH_DATA_REATTACH, 42, p, sizeof(p)) == 0 && strcmp(p, "/d/data-reattach") == 0);
    assert(switch_path(SWITCH_NO_CS, 42, p, sizeof(p)) == 0 && strcmp(p, "/d/no-cs-42") == 0);
    assert(switch_path(SWITCH_NO_CS, 0, p, sizeof(p)) == -1);
    assert(switch_path(SWITCH_NO_CS, -1, p, sizeof(p)) == -1);
    assert(!switch_on(SWITCH_NO_CS, 0) && !switch_on(SWITCH_NO_CS, -1));
    assert(switch_set(SWITCH_NO_CS, 0, true) == -1);
    assert(switch_path(SWITCH_NO_CS, 42, tiny, sizeof(tiny)) == -1);
    assert(switch_path(SWITCH_SIP_UDP, 0, tiny, sizeof(tiny)) == -1);
}

static void test_set(void)
{
    char dir[] = "/tmp/bb10-switches-XXXXXX";
    char p[600], buf[16];
    FILE *f;

    umask(022);
    assert(mkdtemp(dir));
    snprintf(g_data_path, sizeof(g_data_path), "%s", dir);

    assert(!switch_on(SWITCH_RTCP_BW, 7) && !switch_on(SWITCH_WIFI_CALLING, 0));
    assert(switch_set(SWITCH_RTCP_BW, 7, true) == 0);
    assert(switch_on(SWITCH_RTCP_BW, 7) && !switch_on(SWITCH_RTCP_BW, 8));
    snprintf(p, sizeof(p), "%s/rtcp-bw-7", dir);
    f = fopen(p, "r");
    assert(f && fgets(buf, sizeof(buf), f) && strcmp(buf, "on\n") == 0);
    fclose(f);
    {
        struct stat st;
        assert(stat(p, &st) == 0 && (st.st_mode & 0777) == 0644);
    }
    assert(switch_set(SWITCH_RTCP_BW, 7, false) == 0);
    assert(!switch_on(SWITCH_RTCP_BW, 7) && access(p, F_OK) != 0);
    assert(switch_set(SWITCH_RTCP_BW, 7, false) != 0); /* already gone */

    assert(switch_set(SWITCH_WIFI_CALLING, 0, true) == 0 && switch_on(SWITCH_WIFI_CALLING, 99));
    snprintf(p, sizeof(p), "%s/wifi-calling", dir);
    assert(access(p, F_OK) == 0);
    assert(switch_set(SWITCH_WIFI_CALLING, 0, false) == 0 && !switch_on(SWITCH_WIFI_CALLING, 0));

    rmdir(dir);
}

int main(void)
{
    test_names();
    test_paths();
    test_set();
    printf("test_switches: OK\n");
    return 0;
}
