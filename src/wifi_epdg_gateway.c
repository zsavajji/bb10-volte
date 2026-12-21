#include "wifi_epdg_gateway.h"
#include "platform_paths.h"
#include "platform_log.h"
#include "platform_file.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>

#ifndef LOOKUP_TIMEOUT_SEC /* the host test shortens it */
#define LOOKUP_TIMEOUT_SEC 5
#endif
#define LOOKUP_MAX 16 /* addresses kept from one answer, before sorting and cutting to EPDG_GW_MAX */

static int plmn_part(const char *s)
{
    size_t len = s ? strlen(s) : 0;
    return len > 0 && len <= 3 && strspn(s, "0123456789") == len ? atoi(s) : -1;
}

int wifi_epdg_gateway_fqdn(const char *mcc, const char *mnc, char *out, size_t len)
{
    int c = plmn_part(mcc), n = plmn_part(mnc);
    if (c < 0 || n < 0)
        return -1;
    snprintf(out, len, "epdg.epc.mnc%03d.mcc%03d.pub.3gppnetwork.org", n, c);
    return 0;
}

static int cache_path(const char *mcc, const char *mnc, char *out, size_t len)
{
    int c = plmn_part(mcc), n = plmn_part(mnc);
    if (c < 0 || n < 0)
        return -1;
    snprintf(out, len, "%s/epdg-gw-%03d-%03d", g_data_path, c, n);
    return 0;
}

/* Some networks publish the ePDG name with a placeholder: CoopVoce's (222/53) resolves to 127.0.0.1. Such an
   answer is no gateway, and counting it would offer Wi-Fi calling where there is none. */
static int usable_gateway(struct in_addr addr)
{
    unsigned first = ntohl(addr.s_addr) >> 24;
    return first != 0 && first != 127;
}

int wifi_epdg_gateway_load(const char *mcc, const char *mnc, epdg_ip_t ips[EPDG_GW_MAX])
{
    char path[600], buf[256], *save = NULL;
    struct in_addr addr;
    int n = 0;

    if (cache_path(mcc, mnc, path, sizeof(path)) != 0 || read_file(path, buf, sizeof(buf)) <= 0)
        return 0;

    /* Only plain IPv4 addresses reach the profile: cellular-control's gwIp holds at most 31 characters. */
    for (char *line = strtok_r(buf, "\r\n", &save); line && n < EPDG_GW_MAX; line = strtok_r(NULL, "\r\n", &save))
    {
        if (strlen(line) < sizeof(epdg_ip_t) && inet_pton(AF_INET, line, &addr) == 1 && usable_gateway(addr))
            snprintf(ips[n++], sizeof(epdg_ip_t), "%s", line);
    }
    return n;
}

static int compare_ip(const void *a, const void *b)
{
    return strcmp((const char *)a, (const char *)b);
}

int wifi_epdg_gateway_merge(epdg_ip_t cached[EPDG_GW_MAX], int n_cached, epdg_ip_t fresh[], int n_fresh)
{
    if (n_fresh <= 0)
        return n_cached;

    for (int i = 0; i < n_fresh; i++)
    {
        for (int j = 0; j < n_cached; j++)
        {
            if (strcmp(fresh[i], cached[j]) == 0)
                return n_cached;
        }
    }

    /* Sorted before the cut, so the same answer in another order gives the same list. */
    qsort(fresh, (size_t)n_fresh, sizeof(epdg_ip_t), compare_ip);
    int n = n_fresh < EPDG_GW_MAX ? n_fresh : EPDG_GW_MAX;
    memcpy(cached, fresh, (size_t)n * sizeof(epdg_ip_t));
    return n;
}

struct lookup
{
    pthread_mutex_t lock;
    pthread_cond_t cond;
    int done;
    int abandoned;
    char host[128];
    epdg_ip_t ips[LOOKUP_MAX];
    int n;
};

/* Lookups still running after their caller gave up: while one is, the next caller uses the cache instead of
   waiting another LOOKUP_TIMEOUT_SEC behind the same dead DNS and piling up threads. */
static pthread_mutex_t g_stuck_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_stuck;

static void lookup_free(struct lookup *l)
{
    pthread_cond_destroy(&l->cond);
    pthread_mutex_destroy(&l->lock);
    free(l);
}

static void *lookup_thread(void *arg)
{
    struct lookup *l = arg;
    struct addrinfo hints, *res = NULL;
    epdg_ip_t ips[LOOKUP_MAX];
    int n = 0;

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(l->host, NULL, &hints, &res) == 0)
    {
        for (struct addrinfo *ai = res; ai && n < LOOKUP_MAX; ai = ai->ai_next)
        {
            int dup = 0;
            if (ai->ai_family != AF_INET || !usable_gateway(((struct sockaddr_in *)ai->ai_addr)->sin_addr) ||
                !inet_ntop(AF_INET, &((struct sockaddr_in *)ai->ai_addr)->sin_addr, ips[n], sizeof(epdg_ip_t)))
                continue;
            for (int i = 0; i < n && !dup; i++)
                dup = strcmp(ips[i], ips[n]) == 0;
            n += !dup;
        }
        freeaddrinfo(res);
    }

    pthread_mutex_lock(&l->lock);
    memcpy(l->ips, ips, sizeof(ips));
    l->n = n;
    l->done = 1;
    int abandoned = l->abandoned;
    pthread_cond_signal(&l->cond);
    pthread_mutex_unlock(&l->lock);
    if (abandoned)
    {
        lookup_free(l);
        pthread_mutex_lock(&g_stuck_lock);
        g_stuck--;
        pthread_mutex_unlock(&g_stuck_lock);
    }
    return NULL;
}

/* getaddrinfo has no timeout of its own, and with no reachable DNS server it can block for a minute, so it
   runs on its own thread and the caller stops waiting after LOOKUP_TIMEOUT_SEC. Returns the answer's count. */
static int resolve_ipv4(const char *host, epdg_ip_t out[LOOKUP_MAX])
{
    struct lookup *l = calloc(1, sizeof(*l));
    pthread_t thread;
    pthread_attr_t attr;
    struct timespec deadline;
    int n = 0, rc = 0;

    pthread_mutex_lock(&g_stuck_lock);
    int stuck = g_stuck;
    pthread_mutex_unlock(&g_stuck_lock);
    if (stuck > 0 || !l)
    {
        free(l);
        return 0;
    }
    pthread_mutex_init(&l->lock, NULL);
    pthread_cond_init(&l->cond, NULL);
    snprintf(l->host, sizeof(l->host), "%s", host);

    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    int started = pthread_create(&thread, &attr, lookup_thread, l) == 0;
    pthread_attr_destroy(&attr);
    if (!started)
    {
        lookup_free(l);
        return 0;
    }

    /* Ownership: whichever side finishes last (the thread after done, or the caller after a timeout) frees l. */
    /* ponytail: realtime clock, so a clock change during the wait shortens or stretches it; macOS has no
       pthread_condattr_setclock for a monotonic one. */
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += LOOKUP_TIMEOUT_SEC;
    pthread_mutex_lock(&l->lock);
    while (!l->done && rc != ETIMEDOUT)
        rc = pthread_cond_timedwait(&l->cond, &l->lock, &deadline);
    int done = l->done;
    if (done)
    {
        n = l->n;
        memcpy(out, l->ips, (size_t)n * sizeof(epdg_ip_t));
    }
    else
    {
        l->abandoned = 1;
        pthread_mutex_lock(&g_stuck_lock);
        g_stuck++;
        pthread_mutex_unlock(&g_stuck_lock);
    }
    pthread_mutex_unlock(&l->lock);
    if (done)
        lookup_free(l);
    return n;
}

/* This network's line of data/epdg-networks ("<name> [pfs] [imei]"), or 0. The * line means nothing here. */
static int network_line(const char *mcc, const char *mnc, char *out, size_t len)
{
    char path[600], key[8];

    snprintf(path, sizeof(path), "%s/epdg-networks", g_data_path);
    snprintf(key, sizeof(key), "%s%s", mcc ? mcc : "", mnc ? mnc : "");
    return list_file_find(path, key, out, len) == 1;
}

/* 1 when this network's line has word after its name, as a whole word. */
static int network_flag(const char *mcc, const char *mnc, const char *word)
{
    char text[128], *save = NULL;

    if (!network_line(mcc, mnc, text, sizeof(text)) || !strtok_r(text, " ", &save))
        return 0;
    for (char *w = strtok_r(NULL, " ", &save); w; w = strtok_r(NULL, " ", &save))
        if (strcmp(w, word) == 0)
            return 1;
    return 0;
}

int wifi_epdg_gateway_pfs(const char *mcc, const char *mnc)
{
    return network_flag(mcc, mnc, "pfs");
}

int wifi_epdg_gateway_imei(const char *mcc, const char *mnc)
{
    return network_flag(mcc, mnc, "imeisv") ? 2 : network_flag(mcc, mnc, "imei");
}

int wifi_epdg_gateway_ipv4(const char *mcc, const char *mnc)
{
    return network_flag(mcc, mnc, "ipv4");
}

int wifi_epdg_gateway_refresh(const char *mcc, const char *mnc)
{
    char fqdn[128], path[600], text[EPDG_GW_MAX * sizeof(epdg_ip_t) + 1] = "", line[128];
    epdg_ip_t cached[EPDG_GW_MAX], old[EPDG_GW_MAX], fresh[LOOKUP_MAX];
    const char *asked = fqdn;

    if (wifi_epdg_gateway_fqdn(mcc, mnc, fqdn, sizeof(fqdn)) != 0 || cache_path(mcc, mnc, path, sizeof(path)) != 0)
        return 0;

    int n_old = wifi_epdg_gateway_load(mcc, mnc, cached);
    memcpy(old, cached, sizeof(old));
    int n_fresh = resolve_ipv4(fqdn, fresh);
    /* The standard name first: some names of the list are wrong, and the operator's own one is the safer. */
    if (n_fresh == 0 && network_line(mcc, mnc, line, sizeof(line)))
    {
        line[strcspn(line, " ")] = '\0';
        if (line[0] && strcmp(line, "-") != 0)
        {
            log_msg("[BBE] EPDG_GW: %s -> none (kept %d cached)", fqdn, n_old);
            asked = line;
            n_fresh = resolve_ipv4(line, fresh);
        }
    }
    int n = wifi_epdg_gateway_merge(cached, n_old, fresh, n_fresh);

    int changed = n != n_old;
    for (int i = 0; i < n; i++)
    {
        changed = changed || strcmp(old[i], cached[i]) != 0;
        strcat(text, cached[i]);
        strcat(text, "\n");
    }
    if (changed)
        write_file_replace(path, text, 0644); /* rename: a cut-short file could hold a wrong address */

    if (n_fresh > 0)
    {
        char answer[LOOKUP_MAX * sizeof(epdg_ip_t)] = "";
        for (int i = 0; i < n_fresh; i++)
        {
            strcat(answer, i ? " " : "");
            strcat(answer, fresh[i]);
        }
        log_msg("[BBE] EPDG_GW: %s -> %s", asked, answer);
    }
    else
    {
        log_msg("[BBE] EPDG_GW: %s -> none (kept %d cached)", asked, n);
    }
    return n;
}
