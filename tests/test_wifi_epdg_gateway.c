/* Host test for src/wifi_epdg_gateway.c: the FQDN, the cache merge, the cache file and the lookup with its
   timeout, against a real temp directory and a fake getaddrinfo. */
#include <arpa/inet.h>
#include <assert.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

/* The real header needs QNX's slog2. */
#define PLATFORM_LOG_H
void log_msg(const char *fmt, ...);

/* The fake DNS: answers with g_answer (space separated) after g_delay_ms, or fails when it is NULL. */
static const char *g_answer;
static int g_delay_ms;
static char g_asked[128];

static int fake_getaddrinfo(const char *host, const char *service, const struct addrinfo *hints,
                            struct addrinfo **res)
{
    (void)service;
    assert(hints->ai_family == AF_INET);
    snprintf(g_asked, sizeof(g_asked), "%s", host);
    usleep((useconds_t)g_delay_ms * 1000);
    if (!g_answer)
        return EAI_NONAME;

    struct addrinfo *head = NULL, **tail = &head;
    char list[256], *save = NULL;
    snprintf(list, sizeof(list), "%s", g_answer);
    for (char *ip = strtok_r(list, " ", &save); ip; ip = strtok_r(NULL, " ", &save))
    {
        struct addrinfo *ai = calloc(1, sizeof(*ai));
        struct sockaddr_in *sin = calloc(1, sizeof(*sin));
        sin->sin_family = AF_INET;
        assert(inet_pton(AF_INET, ip, &sin->sin_addr) == 1);
        ai->ai_family = AF_INET;
        ai->ai_addr = (struct sockaddr *)sin;
        ai->ai_addrlen = sizeof(*sin);
        *tail = ai;
        tail = &ai->ai_next;
    }
    *res = head;
    return 0;
}

static void fake_freeaddrinfo(struct addrinfo *ai)
{
    while (ai)
    {
        struct addrinfo *next = ai->ai_next;
        free(ai->ai_addr);
        free(ai);
        ai = next;
    }
}

#define getaddrinfo fake_getaddrinfo
#define freeaddrinfo fake_freeaddrinfo
#define LOOKUP_TIMEOUT_SEC 1
#include "../src/wifi_epdg_gateway.c"
#undef getaddrinfo
#undef freeaddrinfo

char g_data_path[512];
static char g_log[512];

void log_msg(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_log, sizeof(g_log), fmt, ap);
    va_end(ap);
}

static const char *cache_text(const char *name)
{
    static char buf[256];
    char path[600];
    snprintf(path, sizeof(path), "%s/%s", g_data_path, name);
    return read_file(path, buf, sizeof(buf)) > 0 ? buf : NULL;
}

static void test_fqdn(void)
{
    char out[128];

    assert(wifi_epdg_gateway_fqdn("302", "220", out, sizeof(out)) == 0);
    assert(strcmp(out, "epdg.epc.mnc220.mcc302.pub.3gppnetwork.org") == 0);
    assert(wifi_epdg_gateway_fqdn("255", "01", out, sizeof(out)) == 0);
    assert(strcmp(out, "epdg.epc.mnc001.mcc255.pub.3gppnetwork.org") == 0);
    assert(wifi_epdg_gateway_fqdn("222", "10", out, sizeof(out)) == 0);
    assert(strcmp(out, "epdg.epc.mnc010.mcc222.pub.3gppnetwork.org") == 0);
    assert(wifi_epdg_gateway_fqdn("", "01", out, sizeof(out)) == -1);
    assert(wifi_epdg_gateway_fqdn("302", "", out, sizeof(out)) == -1);
    assert(wifi_epdg_gateway_fqdn(NULL, "01", out, sizeof(out)) == -1);
    assert(wifi_epdg_gateway_fqdn("30a", "01", out, sizeof(out)) == -1);
    assert(wifi_epdg_gateway_fqdn("3022", "01", out, sizeof(out)) == -1);
}

static void test_merge(void)
{
    epdg_ip_t cached[EPDG_GW_MAX] = {"10.0.0.2", "10.0.0.1"};

    /* Any overlap keeps the cache as it is, order included. */
    epdg_ip_t overlap[] = {"10.0.0.9", "10.0.0.1"};
    assert(wifi_epdg_gateway_merge(cached, 2, overlap, 2) == 2);
    assert(strcmp(cached[0], "10.0.0.2") == 0 && strcmp(cached[1], "10.0.0.1") == 0);

    /* An empty answer keeps it too. */
    assert(wifi_epdg_gateway_merge(cached, 2, overlap, 0) == 2);
    assert(strcmp(cached[0], "10.0.0.2") == 0);

    /* No overlap: replaced, sorted. */
    epdg_ip_t other[] = {"10.0.1.2", "10.0.1.10", "10.0.1.1"};
    assert(wifi_epdg_gateway_merge(cached, 2, other, 3) == 3);
    assert(strcmp(cached[0], "10.0.1.1") == 0 && strcmp(cached[1], "10.0.1.10") == 0 &&
           strcmp(cached[2], "10.0.1.2") == 0);

    /* Sorted before the cut to EPDG_GW_MAX. */
    epdg_ip_t many[] = {"10.0.2.6", "10.0.2.5", "10.0.2.4", "10.0.2.3", "10.0.2.2", "10.0.2.1"};
    assert(wifi_epdg_gateway_merge(cached, 3, many, 6) == 4);
    assert(strcmp(cached[0], "10.0.2.1") == 0 && strcmp(cached[3], "10.0.2.4") == 0);

    /* An empty cache takes the answer. */
    epdg_ip_t one[] = {"10.0.3.1"};
    assert(wifi_epdg_gateway_merge(cached, 0, one, 1) == 1);
    assert(strcmp(cached[0], "10.0.3.1") == 0);
}

static void test_load(void)
{
    epdg_ip_t ips[EPDG_GW_MAX];
    char path[600];

    assert(wifi_epdg_gateway_load("302", "220", ips) == 0);
    assert(wifi_epdg_gateway_load("", "220", ips) == 0);

    /* Only IPv4 lines count, at most EPDG_GW_MAX of them. */
    snprintf(path, sizeof(path), "%s/epdg-gw-255-001", g_data_path);
    write_file(path, "10.1.0.1\n2001:db8::1\nbogus\n10.1.0.2\r\n10.1.0.3\n10.1.0.4\n10.1.0.5\n", 0644);
    assert(wifi_epdg_gateway_load("255", "01", ips) == 4);
    assert(strcmp(ips[0], "10.1.0.1") == 0 && strcmp(ips[1], "10.1.0.2") == 0 && strcmp(ips[3], "10.1.0.4") == 0);

    /* A placeholder address cached by an older build is no gateway. */
    write_file(path, "127.0.0.1\n0.0.0.0\n10.1.0.9\n", 0644);
    assert(wifi_epdg_gateway_load("255", "01", ips) == 1 && strcmp(ips[0], "10.1.0.9") == 0);
    write_file(path, "127.0.0.1\n", 0644);
    assert(wifi_epdg_gateway_load("255", "01", ips) == 0);
    unlink(path);
}

static void test_refresh(void)
{
    epdg_ip_t ips[EPDG_GW_MAX];

    /* First answer: stored sorted, and every address is logged. */
    g_answer = "203.0.113.9 203.0.113.10";
    assert(wifi_epdg_gateway_refresh("302", "220") == 2);
    assert(strcmp(g_asked, "epdg.epc.mnc220.mcc302.pub.3gppnetwork.org") == 0);
    assert(strcmp(cache_text("epdg-gw-302-220"), "203.0.113.10\n203.0.113.9\n") == 0);
    assert(strstr(g_log, "[BBE] EPDG_GW: epdg.epc.mnc220.mcc302.pub.3gppnetwork.org -> 203.0.113.10 203.0.113.9"));

    /* A different subset of the same pool leaves the cache file alone. */
    char path[600];
    snprintf(path, sizeof(path), "%s/epdg-gw-302-220", g_data_path);
    write_file(path, "203.0.113.9\n203.0.113.10\n", 0644); /* unsorted on purpose: a rewrite would sort it */
    g_answer = "203.0.113.9 203.0.113.77";
    assert(wifi_epdg_gateway_refresh("302", "220") == 2);
    assert(strcmp(cache_text("epdg-gw-302-220"), "203.0.113.9\n203.0.113.10\n") == 0);

    /* A failed lookup keeps the cache. */
    g_answer = NULL;
    assert(wifi_epdg_gateway_refresh("302", "220") == 2);
    assert(strstr(g_log, "-> none (kept 2 cached)"));
    assert(wifi_epdg_gateway_load("302", "220", ips) == 2);

    /* A slow lookup is abandoned; the thread frees its request when it finishes. */
    g_answer = "198.51.100.1";
    g_delay_ms = 1500;
    assert(wifi_epdg_gateway_refresh("302", "220") == 2);
    assert(strstr(g_log, "-> none (kept 2 cached)"));

    /* While that thread still runs, the next refresh uses the cache without asking DNS again. */
    g_asked[0] = '\0';
    assert(wifi_epdg_gateway_refresh("302", "220") == 2);
    assert(g_asked[0] == '\0');
    usleep(1000 * 1000);
    g_delay_ms = 0;

    /* A new pool replaces the cache. */
    g_answer = "198.51.100.1";
    assert(wifi_epdg_gateway_refresh("302", "220") == 1);
    assert(strcmp(cache_text("epdg-gw-302-220"), "198.51.100.1\n") == 0);

    /* A name that resolves to a placeholder (CoopVoce's gives 127.0.0.1) is no gateway: nothing cached. */
    g_answer = "127.0.0.1";
    assert(wifi_epdg_gateway_refresh("222", "53") == 0);
    assert(strstr(g_log, "epdg.epc.mnc053.mcc222.pub.3gppnetwork.org -> none (kept 0 cached)"));
    assert(cache_text("epdg-gw-222-053") == NULL);
    g_answer = "127.0.0.1 198.51.100.7 0.0.0.0";
    assert(wifi_epdg_gateway_refresh("222", "53") == 1);
    assert(strcmp(cache_text("epdg-gw-222-053"), "198.51.100.7\n") == 0);

    /* No lookup and no cache for a SIM with no network yet. */
    g_log[0] = '\0';
    assert(wifi_epdg_gateway_refresh("", "") == 0);
    assert(g_log[0] == '\0');

    /* Nothing found and nothing cached. */
    g_answer = NULL;
    assert(wifi_epdg_gateway_refresh("222", "10") == 0);
    assert(strstr(g_log, "epdg.epc.mnc010.mcc222.pub.3gppnetwork.org -> none (kept 0 cached)"));
    assert(cache_text("epdg-gw-222-010") == NULL);
}

int main(void)
{
    char tmpl[] = "/tmp/epdg-gw-test-XXXXXX";
    assert(mkdtemp(tmpl));
    snprintf(g_data_path, sizeof(g_data_path), "%s", tmpl);

    test_fqdn();
    test_merge();
    test_load();
    test_refresh();

    char cmd[600];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", tmpl);
    assert(system(cmd) == 0);
    printf("test_wifi_epdg_gateway: all passed\n");
    return 0;
}
