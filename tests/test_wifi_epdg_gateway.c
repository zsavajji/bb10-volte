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

/* The fake DNS: answers with g_answer (space separated) after g_delay_ms, or fails when it is NULL; g_alt_host
   gets g_alt_answer instead. Every name asked is added to g_asked_all. */
static const char *g_answer, *g_alt_host, *g_alt_answer;
static int g_delay_ms;
static char g_asked[128], g_asked_all[1024];

static int fake_getaddrinfo(const char *host, const char *service, const struct addrinfo *hints,
                            struct addrinfo **res)
{
    (void)service;
    assert(hints->ai_family == AF_INET);
    snprintf(g_asked, sizeof(g_asked), "%s", host);
    strncat(g_asked_all, host, sizeof(g_asked_all) - strlen(g_asked_all) - 2);
    strcat(g_asked_all, "\n");
    usleep((useconds_t)g_delay_ms * 1000);
    const char *answer = g_alt_host && strcmp(host, g_alt_host) == 0 ? g_alt_answer : g_answer;
    if (!answer)
        return EAI_NONAME;

    struct addrinfo *head = NULL, **tail = &head;
    char list[256], *save = NULL;
    snprintf(list, sizeof(list), "%s", answer);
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
static char g_log[512], g_logs[2048]; /* the last line, and every line since g_logs was cleared */

void log_msg(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_log, sizeof(g_log), fmt, ap);
    va_end(ap);
    strncat(g_logs, g_log, sizeof(g_logs) - strlen(g_logs) - 2);
    strcat(g_logs, "\n");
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

/* data/epdg-networks: a network's own gateway name, tried only when the standard one gives no address, and PFS. */
static void test_network_list(void)
{
    char path[600];

    assert(wifi_epdg_gateway_pfs("302", "220") == 0); /* no list */
    snprintf(path, sizeof(path), "%s/epdg-networks", g_data_path);
    write_file(path, "# test list\n"
                     "302220 - pfs\n"
                     "22210 epdg.example.net\n"
                     "22288 epdg.other.example pfs\n"
                     "22201 -\n"
                     "* epdg.star.example pfs\n", 0644);

    /* The standard name answers: the list name is never asked. */
    g_answer = "203.0.113.5";
    g_alt_host = "epdg.example.net";
    g_alt_answer = "198.51.100.9";
    g_asked_all[0] = '\0';
    assert(wifi_epdg_gateway_refresh("222", "10") == 1);
    assert(strcmp(g_asked_all, "epdg.epc.mnc010.mcc222.pub.3gppnetwork.org\n") == 0);
    assert(strcmp(cache_text("epdg-gw-222-010"), "203.0.113.5\n") == 0);

    /* The standard name gives nothing: the list's name is asked, logged after it, and cached. */
    g_answer = NULL;
    g_alt_host = "epdg.other.example";
    g_alt_answer = "198.51.100.21 198.51.100.20";
    g_asked_all[0] = g_logs[0] = '\0';
    assert(wifi_epdg_gateway_refresh("222", "88") == 2);
    assert(strcmp(g_asked_all, "epdg.epc.mnc088.mcc222.pub.3gppnetwork.org\nepdg.other.example\n") == 0);
    assert(strcmp(g_logs, "[BBE] EPDG_GW: epdg.epc.mnc088.mcc222.pub.3gppnetwork.org -> none (kept 0 cached)\n"
                          "[BBE] EPDG_GW: epdg.other.example -> 198.51.100.20 198.51.100.21\n") == 0);
    assert(strcmp(cache_text("epdg-gw-222-088"), "198.51.100.20\n198.51.100.21\n") == 0);

    /* Neither answers: the cache stays. */
    g_alt_answer = NULL;
    g_logs[0] = '\0';
    assert(wifi_epdg_gateway_refresh("222", "88") == 2);
    assert(strstr(g_logs, "[BBE] EPDG_GW: epdg.other.example -> none (kept 2 cached)\n"));

    /* A "-" line, no line (the * line means nothing here), or no list: only the standard name is asked. */
    const char *const alone[][2] = {{"222", "01"}, {"222", "99"}};
    for (size_t i = 0; i < 2; i++)
    {
        g_asked_all[0] = '\0';
        assert(wifi_epdg_gateway_refresh(alone[i][0], alone[i][1]) == 0);
        assert(strchr(g_asked_all, '\n') == g_asked_all + strlen(g_asked_all) - 1);
        assert(strstr(g_asked_all, "epdg.epc."));
    }

    /* PFS: the word pfs after the name on the network's own line. */
    assert(wifi_epdg_gateway_pfs("302", "220") == 1);
    assert(wifi_epdg_gateway_pfs("222", "88") == 1);
    assert(wifi_epdg_gateway_pfs("222", "10") == 0);
    assert(wifi_epdg_gateway_pfs("222", "99") == 0); /* only the * line, which has pfs */
    assert(wifi_epdg_gateway_pfs("", "") == 0);

    /* pfs and imei are words after the name, in any order, whole words only. */
    write_file(path, "20201 - pfs imei\n20202 - imei pfs\n20203 epdg.example.net imei\n20204 - pfsx\n20205 - imei2\n20208 - imei ipv4\n20209 - ipv42\n20210 - pfs imeisv\n20211 - imeisv2\n"
                     "20206 pfs\n* - pfs imei\n", 0644);
    assert(wifi_epdg_gateway_pfs("202", "01") == 1 && wifi_epdg_gateway_imei("202", "01") == 1);
    assert(wifi_epdg_gateway_ipv4("202", "01") == 0 && wifi_epdg_gateway_ipv4("202", "07") == 0);
    assert(wifi_epdg_gateway_ipv4("202", "08") == 1 && wifi_epdg_gateway_imei("202", "08") == 1);
    assert(wifi_epdg_gateway_ipv4("202", "09") == 0);
    assert(wifi_epdg_gateway_imei("202", "10") == 2 && wifi_epdg_gateway_imei("202", "11") == 0);
    assert(wifi_epdg_gateway_pfs("202", "02") == 1 && wifi_epdg_gateway_imei("202", "02") == 1);
    assert(wifi_epdg_gateway_pfs("202", "03") == 0 && wifi_epdg_gateway_imei("202", "03") == 1);
    assert(wifi_epdg_gateway_pfs("202", "04") == 0 && wifi_epdg_gateway_imei("202", "04") == 0);
    assert(wifi_epdg_gateway_pfs("202", "05") == 0 && wifi_epdg_gateway_imei("202", "05") == 0);
    assert(wifi_epdg_gateway_pfs("202", "06") == 0); /* "pfs" is the name here */
    assert(wifi_epdg_gateway_pfs("202", "07") == 0 && wifi_epdg_gateway_imei("202", "07") == 0); /* no line, only * */

    unlink(path);
    g_asked_all[0] = '\0';
    assert(wifi_epdg_gateway_refresh("222", "77") == 0);
    assert(strcmp(g_asked_all, "epdg.epc.mnc077.mcc222.pub.3gppnetwork.org\n") == 0);
    assert(wifi_epdg_gateway_pfs("302", "220") == 0);
    assert(wifi_epdg_gateway_imei("202", "01") == 0);
    g_alt_host = NULL;
}

/* The shipped list (run from the repo root): "<5-6 digits> <name> [pfs] [imei]" with single spaces and the flags in
   any order, name "-" or 1 to 63 characters of [A-Za-z0-9.-], "-" only with a flag, no network twice, no * line;
   Telus with pfs, Beeline RU and T-Mobile PL with imei. */
static void test_shipped_network_list(void)
{
    FILE *f = fopen("pkg/data/epdg-networks", "r");
    static char keys[400][8];
    char line[256];
    size_t nkeys = 0;
    int telus = 0, beeline = 0, megafon = 0, mts = 0, tmobile = 0;

    assert(f);
    while (fgets(line, sizeof(line), f))
    {
        assert(strchr(line, '\n'));
        line[strcspn(line, "\r\n")] = '\0';
        if (line[0] == '#' || line[0] == '\0')
            continue;
        assert(line[0] != ' ' && line[strlen(line) - 1] != ' ' && !strstr(line, "  ")); /* single spaces */
        char *save = NULL, *key = strtok_r(line, " ", &save), *name = strtok_r(NULL, " ", &save);
        int pfs = 0, imei = 0, imeisv = 0, ipv4 = 0;
        assert(key && name);
        for (char *w = strtok_r(NULL, " ", &save); w; w = strtok_r(NULL, " ", &save))
        {
            int *flag = strcmp(w, "pfs") == 0 ? &pfs : strcmp(w, "imei") == 0 ? &imei : strcmp(w, "imeisv") == 0 ? &imeisv
                       : strcmp(w, "ipv4") == 0 ? &ipv4 : NULL;
            assert(flag && !*flag); /* a known flag, once */
            *flag = 1;
        }
        assert(!(imei && imeisv));
        size_t n = strlen(key), len = strlen(name);
        assert((n == 5 || n == 6) && strspn(key, "0123456789") == n);
        assert(strcmp(name, "-") == 0 ? pfs || imei || imeisv || ipv4
                                       : len >= 1 && len <= 63 &&
                                             strspn(name, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789.-") == len);
        for (size_t i = 0; i < nkeys; i++)
            assert(strcmp(keys[i], key) != 0);
        assert(nkeys < sizeof(keys) / sizeof(keys[0]));
        memcpy(keys[nkeys++], key, n + 1);
        telus += strcmp(key, "302220") == 0 && pfs;
        beeline += strcmp(key, "25099") == 0 && imei && ipv4;
        megafon += strcmp(key, "25002") == 0 && imei && ipv4;
        mts += strcmp(key, "25001") == 0 && pfs;
        tmobile += strcmp(key, "26002") == 0 && imeisv;
    }
    fclose(f);
    assert(telus == 1 && beeline == 1 && megafon == 1 && mts == 1 && tmobile == 1);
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
    test_network_list();
    test_shipped_network_list();

    char cmd[600];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", tmpl);
    assert(system(cmd) == 0);
    printf("test_wifi_epdg_gateway: all passed\n");
    return 0;
}
