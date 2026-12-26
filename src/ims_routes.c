#include "ims_routes.h"
#include "platform_paths.h"
#include "platform_log.h"
#include "platform_proc.h"
#include "ims_status.h"

#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <time.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

/* Each field runs to the next space and ends in a colon, which an IPv6 address cannot be told apart from. */
static int take_address(char *field)
{
    size_t len = strlen(field);
    if (len < 2 || field[len - 1] != ':')
        return 0;
    field[--len] = '\0';
    return strspn(field, "0123456789abcdefABCDEF:.") == len;
}

/* ims_rrm's failed route command prints "add host <host>: gateway <gateway>: Permission denied". */
int ims_routes_parse_failure(const char *line, char *host, char *gateway)
{
    int end = 0;
    if (sscanf(line, "add host %63s gateway %63s Permission denied%n", host, gateway, &end) != 2 || end == 0)
        return 0;
    return take_address(host) && take_address(gateway);
}

/* route reads an IPv6 address only after -inet6, and rejects it as "bad value" otherwise. */
static int run_route(const char *verb, const char *host, const char *gateway, const char *log_path)
{
    char *args[7];
    int n = 0;
    args[n++] = "route";
    args[n++] = (char *)verb;
    if (strchr(host, ':'))
        args[n++] = "-inet6";
    args[n++] = "-host";
    args[n++] = (char *)host;
    if (gateway)
        args[n++] = (char *)gateway;
    args[n] = NULL;
    return run_cmd_spawn(args, log_path);
}

/* ims_rrm cannot add its P-CSCF routes without root. Without them, replies to connections from the P-CSCF
   leave on the default route, so the phone never receives a BYE sent over TCP. */
static char g_route_gateway[64] = "";
static long g_log_offset = 0; /* how far add_requested_routes() has read ims-start.log */
static char g_route_ifname[16] = ""; /* the interface that held the gateway address when the routes were added */

static int address_is_local(const char *address)
{
    struct sockaddr_in v4;
    struct sockaddr_in6 v6;
    struct sockaddr *sa;
    socklen_t len;
    memset(&v4, 0, sizeof(v4));
    memset(&v6, 0, sizeof(v6));

    if (inet_pton(AF_INET, address, &v4.sin_addr) == 1)
    {
        v4.sin_family = AF_INET;
        sa = (struct sockaddr *)&v4;
        len = sizeof(v4);
    }
    else if (inet_pton(AF_INET6, address, &v6.sin6_addr) == 1)
    {
        v6.sin6_family = AF_INET6;
        sa = (struct sockaddr *)&v6;
        len = sizeof(v6);
    }
    else
        return 1;

    int fd = socket(sa->sa_family, SOCK_DGRAM, 0);
    if (fd < 0)
        return 1;

    int gone = bind(fd, sa, len) != 0 && errno == EADDRNOTAVAIL;
    close(fd);
    return !gone;
}

/* The first interface that holds the address, in the kernel's order, or "" when none does. */
static void address_owner(const char *address, char *ifname, size_t size)
{
    int family = strchr(address, ':') ? AF_INET6 : AF_INET;
    size_t len = family == AF_INET6 ? 16 : 4;
    unsigned char want[16];
    struct ifaddrs *list;

    ifname[0] = '\0';
    if (inet_pton(family, address, want) != 1 || getifaddrs(&list) != 0)
        return;

    for (struct ifaddrs *ifa = list; ifa; ifa = ifa->ifa_next)
    {
        if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != family)
            continue;
        const void *have = family == AF_INET6 ? (const void *)&((struct sockaddr_in6 *)ifa->ifa_addr)->sin6_addr
                                              : (const void *)&((struct sockaddr_in *)ifa->ifa_addr)->sin_addr;
        if (memcmp(have, want, len) == 0)
        {
            snprintf(ifname, size, "%s", ifa->ifa_name);
            break;
        }
    }
    freeifaddrs(list);
}

/* Only the /48: it identifies the operator's gateway pool, not the user. Never log more. */
void ims_routes_format_prefix48(const unsigned char addr[16], char *out, size_t size)
{
    snprintf(out, size, "%x:%x:%x", addr[0] << 8 | addr[1], addr[2] << 8 | addr[3], addr[4] << 8 | addr[5]);
}

/* Logs which gateway each cellular PDN (msm*) landed on, when that changes. */
void ims_routes_log_pdn_prefixes(void)
{
    static char last[256] = "";
    char now[256] = "";
    struct ifaddrs *list;

    if (getifaddrs(&list) != 0)
        return;

    for (struct ifaddrs *ifa = list; ifa; ifa = ifa->ifa_next)
    {
        if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET6 || strncmp(ifa->ifa_name, "msm", 3) != 0)
            continue;

        const unsigned char *a = ((struct sockaddr_in6 *)ifa->ifa_addr)->sin6_addr.s6_addr;
        if (a[0] == 0xfe && (a[1] & 0xc0) == 0x80)
            continue;

        char prefix[16];
        size_t len = strlen(now);
        ims_routes_format_prefix48(a, prefix, sizeof(prefix));
        snprintf(now + len, sizeof(now) - len, "%s%s=%s", len ? " " : "", ifa->ifa_name, prefix);
    }
    freeifaddrs(list);

    if (now[0] == '\0')
        snprintf(now, sizeof(now), "none");
    if (strcmp(now, last) != 0)
    {
        snprintf(last, sizeof(last), "%s", now);
        log_msg("[BBE] PDN: %s", now);
    }
}

int ims_routes_tunnel_up(void)
{
    struct ifaddrs *list;
    int up = 0;

    if (getifaddrs(&list) != 0)
        return 0;
    for (struct ifaddrs *ifa = list; ifa && !up; ifa = ifa->ifa_next)
    {
        if (!ifa->ifa_addr || strncmp(ifa->ifa_name, "ipsec", 5) != 0 || !(ifa->ifa_flags & IFF_UP))
            continue;
        if (ifa->ifa_addr->sa_family == AF_INET)
            up = 1;
        else if (ifa->ifa_addr->sa_family == AF_INET6)
        {
            const unsigned char *a = ((struct sockaddr_in6 *)ifa->ifa_addr)->sin6_addr.s6_addr;
            up = !(a[0] == 0xfe && (a[1] & 0xc0) == 0x80);
        }
    }
    freeifaddrs(list);
    return up;
}

/* The route to the P-CSCF in use over a tunnel with an IPv4 inner address. ims_rrm asks for its routes once, for the
   P-CSCF of the LTE PDN. The tunnel's own P-CSCF comes later and no request follows, so the phone's SYN-ACKs to that
   P-CSCF's connections left on the default route, which is Wi-Fi's: outgoing calls worked, and every incoming call came
   over 2G (Beeline RU, 2026-12-19). The address is the peer of ims_rrm's own SIP connection. IPv4 only: netstat cuts
   IPv6 addresses short.
   The route exists only while IMS is registered. Every tunnel login gets a new inner address, and a route through the
   old one makes the next REGISTER fail with "Can't assign requested address", which ims_rrm does not retry. The host is
   also kept in a file, for the next daemon to clear what this one left (3.0.0-19 did not). */
#define PEER_ROUTE_CHECK_SEC 60
#define PEER_ROUTE_FILE RUN_PATH "/tunnel-route"
static char g_peer_host[64] = "";
static char g_peer_gateway[64] = "";
static char g_peer_ifname[16] = "";
static time_t g_peer_next_check = 0;

static void peer_route_drop(void)
{
    char route_log[512];

    g_peer_next_check = 0;
    if (g_peer_host[0] == '\0')
        return;
    snprintf(route_log, sizeof(route_log), "%s/route.log", RUN_PATH);
    run_route("delete", g_peer_host, NULL, route_log);
    remove(PEER_ROUTE_FILE);
    log_msg("[BBE] IMS_ROUTE_CLEARED: %s (tunnel)", g_peer_host);
    g_peer_host[0] = '\0';
}

/* The route of an earlier daemon. */
static void peer_route_load(void)
{
    struct in_addr addr;
    FILE *f = g_peer_host[0] == '\0' ? fopen(PEER_ROUTE_FILE, "r") : NULL;

    if (!f)
        return;
    if (fscanf(f, "%63s", g_peer_host) != 1 || inet_pton(AF_INET, g_peer_host, &addr) != 1)
        g_peer_host[0] = '\0';
    fclose(f);
}

static void peer_route_save(void)
{
    FILE *f = fopen(PEER_ROUTE_FILE, "w");

    if (!f)
        return;
    fprintf(f, "%s\n", g_peer_host);
    fclose(f);
}

/* Same reasons as for ims_rrm's routes: the address is gone, or moved to another interface. */
static void peer_route_drop_stale(void)
{
    char owner[sizeof(g_peer_ifname)];

    if (g_peer_host[0] == '\0')
        return;
    address_owner(g_peer_gateway, owner, sizeof(owner));
    if (strcmp(owner, g_peer_ifname) != 0)
        peer_route_drop();
}

static int tunnel_ipv4(char *out, size_t size)
{
    struct ifaddrs *list;
    int found = 0;

    if (getifaddrs(&list) != 0)
        return 0;
    for (struct ifaddrs *ifa = list; ifa && !found; ifa = ifa->ifa_next)
    {
        if (ifa->ifa_addr && ifa->ifa_addr->sa_family == AF_INET && (ifa->ifa_flags & IFF_UP) &&
            strncmp(ifa->ifa_name, "ipsec", 5) == 0)
            found = inet_ntop(AF_INET, &((struct sockaddr_in *)ifa->ifa_addr)->sin_addr, out, size) != NULL;
    }
    freeifaddrs(list);
    return found;
}

/* "tcp 0 0 203.0.113.129.50004 192.0.2.90.9900 ESTABLISHED": netstat writes the port as a fifth number. */
int ims_routes_parse_peer(const char *line, const char *local, char *host, size_t size)
{
    char ours[64], theirs[64], state[32];
    struct in_addr addr;

    if (sscanf(line, "tcp %*s %*s %63s %63s %31s", ours, theirs, state) != 3 || strcmp(state, "ESTABLISHED") != 0)
        return 0;
    char *our_port = strrchr(ours, '.');
    char *their_port = strrchr(theirs, '.');
    if (!our_port || !their_port)
        return 0;
    *our_port = *their_port = '\0';
    if (strcmp(ours, local) != 0 || inet_pton(AF_INET, theirs, &addr) != 1)
        return 0;
    snprintf(host, size, "%s", theirs);
    return 1;
}

static void peer_route_sync(void)
{
    char gateway[64];
    char host[64] = "";
    char route_log[512];
    char buf[4096];
    time_t now = time(NULL);

    if (!ims_status_registered())
    {
        peer_route_drop();
        return;
    }
    if (now < g_peer_next_check || !tunnel_ipv4(gateway, sizeof(gateway)))
        return;
    g_peer_next_check = now + PEER_ROUTE_CHECK_SEC;

    if (run_cmd_capture(SIP_SOCKETS_CMD, buf, sizeof(buf)) <= 0)
        buf[0] = '\0';
    for (char *save = NULL, *line = strtok_r(buf, "\n", &save); line && host[0] == '\0'; line = strtok_r(NULL, "\n", &save))
        ims_routes_parse_peer(line, gateway, host, sizeof(host));
    if (host[0] == '\0')
    {
        g_peer_next_check = 0; /* no SIP connection yet: look again on the next pass */
        return;
    }

    snprintf(route_log, sizeof(route_log), "%s/route.log", RUN_PATH);
    if (strcmp(host, g_peer_host) != 0 || strcmp(gateway, g_peer_gateway) != 0)
    {
        peer_route_drop();
        g_peer_next_check = now + PEER_ROUTE_CHECK_SEC;
        run_route("delete", host, NULL, route_log); /* one left by an earlier daemon */
        snprintf(g_peer_host, sizeof(g_peer_host), "%s", host);
        peer_route_save(); /* before the route exists, so that one is never left without its file */
    }
    /* Fails when the route is still there, which is the usual case after the first time. */
    if (run_route("add", host, gateway, route_log) == 0)
        log_msg("[BBE] IMS_ROUTE: %s via %s (tunnel)", host, gateway);
    snprintf(g_peer_gateway, sizeof(g_peer_gateway), "%s", gateway);
    address_owner(gateway, g_peer_ifname, sizeof(g_peer_ifname));
}

/* These static routes outlive an IP change: a carrier reload or a new bearer gives the IMS PDN a new address,
   and a route through the old one makes ims_rrm's next REGISTER fail with "Can't assign requested address",
   which it does not retry (CoopVoce, 2026-12-09: about a minute lost after each reload). Without a route that
   REGISTER works, and ims_rrm asks for the route again. So every ims_rrm start clears the routes its last run
   asked for, and a monitor pass clears them once their address is gone. */
void ims_routes_clear(void)
{
    char path[512];
    char route_log[512];
    char line[256];

    g_route_gateway[0] = '\0';
    /* The next ims_rrm starts the log over. Its length does not tell: it can pass the old offset before the next read.
       Reading an old log again does no harm, as lines whose gateway is gone are skipped. */
    g_log_offset = 0;
    peer_route_load();
    peer_route_drop();
    snprintf(path, sizeof(path), "%s/ims-start.log", RUN_PATH);
    snprintf(route_log, sizeof(route_log), "%s/route.log", RUN_PATH);

    FILE *f = fopen(path, "r");
    if (!f)
        return;

    while (fgets(line, sizeof(line), f))
    {
        char host[64];
        char gateway[64];

        if (!ims_routes_parse_failure(line, host, gateway))
            continue;

        if (run_route("delete", host, NULL, route_log) == 0)
            log_msg("[BBE] IMS_ROUTE_CLEARED: %s", host);
    }

    fclose(f);
}

void ims_routes_delete_stale(void)
{
    peer_route_drop_stale();
    if (g_route_gateway[0] == '\0' || address_is_local(g_route_gateway))
        return;
    ims_routes_clear();
}

static void add_requested_routes(void)
{
    char path[512];
    char line[256];

    ims_routes_log_pdn_prefixes();
    ims_routes_delete_stale();

    /* A route is bound to the interface that held the gateway address when it was added. A handover between LTE
       and Wi-Fi keeps the address and moves it to another interface (msm to the alias, or back), and ims_rrm
       does not ask for its routes again, so they stay on the old one. Seen on Koodo over Wi-Fi with the routes
       still on msm0: the P-CSCF's own TCP connections were reset or went silent, and an incoming call never
       arrived. Adding the routes again binds them to the interface that holds the address now. */
    char owner[sizeof(g_route_ifname)];
    if (g_route_gateway[0] != '\0')
    {
        address_owner(g_route_gateway, owner, sizeof(owner));
        if (owner[0] != '\0' && strcmp(owner, g_route_ifname) != 0)
        {
            log_msg("[BBE] IMS_ROUTE_MOVED: %s to %s", g_route_ifname, owner);
            ims_routes_clear();
        }
    }

    snprintf(path, sizeof(path), "%s/ims-start.log", RUN_PATH);
    FILE *f = fopen(path, "r");
    if (!f)
        return;

    fseek(f, 0, SEEK_END);
    if (ftell(f) < g_log_offset)
        g_log_offset = 0;
    fseek(f, g_log_offset, SEEK_SET);

    while (fgets(line, sizeof(line), f))
    {
        char host[64];
        char gateway[64];

        /* A line from before an address change would bring the stale route back. */
        if (!ims_routes_parse_failure(line, host, gateway) || !address_is_local(gateway))
            continue;

        char route_log[512];
        snprintf(route_log, sizeof(route_log), "%s/route.log", RUN_PATH);

        /* A route through the old address makes every connection to the P-CSCF fail with "Can't assign requested address". */
        int del_status = run_route("delete", host, NULL, route_log);
        int add_status = run_route("add", host, gateway, route_log);
        log_msg("[BBE] IMS_ROUTE: %s via %s (del %d, add %d)", host, gateway, del_status, add_status);
        snprintf(g_route_gateway, sizeof(g_route_gateway), "%s", gateway);
        address_owner(gateway, g_route_ifname, sizeof(g_route_ifname));
    }

    g_log_offset = ftell(f);
    fclose(f);
}

void ims_routes_add_missing(void)
{
    add_requested_routes();
    peer_route_sync();
}
