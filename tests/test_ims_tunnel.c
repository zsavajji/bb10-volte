/* Host test for ims_tunnel.c: Wi-Fi goes off only for a tunnel and always comes back on. */
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>

#define PLATFORM_LOG_H
static void log_msg(const char *fmt, ...) { (void)fmt; }

static int g_marker, g_marker_fails, g_polls_to_close; /* polls until the tunnel is gone, -1 never, 0 none up */
static int g_ms;
static char g_sent[256];
static int fake_access(const char *p, int m) { (void)m; assert(strcmp(p, "/data/wifi-off") == 0); return g_marker ? 0 : -1; }
static int fake_unlink(const char *p) { assert(strcmp(p, "/data/wifi-off") == 0); g_marker = 0; return 0; }
static int fake_usleep(unsigned us) { g_ms += us / 1000; if (g_polls_to_close > 0) g_polls_to_close--; return 0; }
static unsigned fake_sleep(unsigned s) { g_ms += s * 1000; return 0; }

#include <unistd.h>
#define access fake_access
#define unlink fake_unlink
#define usleep fake_usleep
#define sleep fake_sleep
#include "../src/ims_tunnel.c"

char g_data_path[512] = "/data";
int ims_routes_tunnel_up(void) { return g_polls_to_close != 0; }
int write_file(const char *p, const char *c, mode_t m)
{
    (void)c; (void)m;
    assert(strcmp(p, "/data/wifi-off") == 0);
    assert(!g_sent[0]); /* noted before Wi-Fi goes off */
    g_marker = !g_marker_fails;
    return g_marker_fails ? -1 : 0;
}
int append_file(const char *p, const char *c)
{
    assert(strcmp(p, "/pps/services/wifi/control") == 0);
    strcat(g_sent, c);
    return 0;
}

#define OFF "msg::wifi_power\nid::volte\ndat::off\n"
#define ON "msg::wifi_power\nid::volte\ndat::on\n"
static void sent(const char *want) { assert(strcmp(g_sent, want) == 0); g_sent[0] = '\0'; }

int main(void)
{
    /* No tunnel: Wi-Fi is never touched, on or off. */
    ims_tunnel_close();
    ims_tunnel_restore_wifi();
    sent("");

    /* The tunnel goes after 0.9 s: one more second, then the caller stops ims_rrm. */
    g_polls_to_close = 9;
    ims_tunnel_close();
    sent(OFF);
    assert(g_ms == 1900 && g_marker);
    ims_tunnel_close(); /* the start closes it and ims_service_stop() asks again */
    sent("");
    ims_tunnel_restore_wifi();
    sent(ON);
    assert(!g_marker);
    ims_tunnel_restore_wifi();
    sent("");

    /* It never goes: 10 s at most, and Wi-Fi still comes back. */
    g_ms = 0;
    g_polls_to_close = -1;
    ims_tunnel_close();
    sent(OFF);
    assert(g_ms == 10000);
    g_polls_to_close = 0;
    ims_tunnel_restore_wifi();
    sent(ON);

    /* Killed with Wi-Fi off: the next daemon finds the marker. */
    g_marker = 1;
    ims_tunnel_restore_wifi();
    sent(ON);
    assert(!g_marker);

    /* No room for the marker: this process still remembers. */
    g_marker_fails = 1;
    g_polls_to_close = 1;
    ims_tunnel_close();
    sent(OFF);
    ims_tunnel_restore_wifi();
    sent(ON);

    printf("ims tunnel tests passed\n");
    return 0;
}
