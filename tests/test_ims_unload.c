/* Host test for daemon_ims_unload.c: the unload of "ims" is sent twice while the SIM is out, never with a SIM, with
   an unreadable SIM state or with Wi-Fi calling off, and its bytes are what cellular-control parses. */
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

#define PLATFORM_LOG_H
static void log_msg(const char *fmt, ...) { (void)fmt; }
#define PLATFORM_CLOCK_H
static time_t g_now = 1000;
static time_t monotonic_sec(void) { return g_now; }

static int g_opens, g_sends, g_closes, g_open_fails;
static int fake_open(const char *path, int flags)
{
    assert(strcmp(path, "/dev/radio/cds/cnice/.raw") == 0 && (flags & 3) == 2 /* read and write */);
    g_opens++;
    return g_open_fails ? -1 : 7;
}
#include "../src/platform_pps.h"
#include <devctl.h>
#include <fcntl.h>
#include <sys/neutrino.h>
#include <unistd.h>
#define open fake_open
#define close(fd) (assert((fd) == 7), g_closes++)
#ifndef _NTO_TIMEOUT_SEND
#define _NTO_TIMEOUT_SEND 1
#define _NTO_TIMEOUT_REPLY 2
#endif
static int g_timeouts;
#define TimerTimeout(clock, flags, ev, ns, left) (assert(*(ns) == 3000000000ULL), g_timeouts++)
#include "../src/daemon_ims_unload.c"

int g_wifi_calling = 1;
#define UICC(state) "{\"state\":\"" state "\",\"add_info\":0}"
static const char *g_uicc = UICC("READY"); /* NULL: unreadable */
int pps_attr_contains(const char *path, const char *attr, const char *want)
{
    assert(strcmp(path, PPS_UICC_PATH) == 0 && strcmp(attr, "uicc_state") == 0);
    return g_uicc && strstr(g_uicc, want) != NULL;
}
int devctl(int fd, int dcmd, void *data, size_t n, int *info)
{
    const unsigned char *m = data;
    assert(fd == 7 && (unsigned)dcmd == 0xc0040501u && !info && g_timeouts == g_sends + 1);
    /* Header: command, words that follow. Value: type, words, name. */
    assert(n == 12 && (m[0] | m[1] << 8) == 0x403 && (size_t)(m[2] | m[3] << 8) * 4 == n - 4);
    assert((m[4] | m[5] << 8) == 0x401 && (size_t)(m[6] | m[7] << 8) * 4 == n - 8 && strcmp((const char *)m + 8, "ims") == 0);
    g_sends++;
    return 0;
}
static void tick(int sec) { g_now += sec; daemon_ims_unload_check(); }

int main(void)
{
    tick(0);
    tick(600);
    assert(g_opens == 0);

    /* The state cannot be read, or is one between out and ready (PIN): nothing. */
    g_uicc = NULL;
    tick(5);
    g_uicc = UICC("CHV_REQUESTED");
    tick(5);
    assert(g_opens == 0);

    /* SIM out: at once, again 5 s later, then no more. */
    g_uicc = UICC("NOT_READY");
    tick(1);
    assert(g_sends == 1);
    tick(4);
    assert(g_sends == 1);
    tick(1);
    assert(g_sends == 2 && g_closes == 2);
    tick(3600);
    assert(g_sends == 2);

    /* A failed read in between is no new removal; a SIM that came back is. */
    g_uicc = NULL;
    tick(5);
    g_uicc = UICC("NOT_READY");
    tick(5);
    assert(g_sends == 2);
    g_uicc = UICC("READY");
    tick(5);
    g_uicc = UICC("NOT_READY");
    tick(5);
    assert(g_sends == 3);

    /* No device: logged, nothing closed. */
    g_open_fails = 1;
    tick(5);
    assert(g_sends == 3 && g_closes == 3 && g_opens == 4);

    /* Wi-Fi calling off: the service cannot get stuck this way. */
    g_uicc = UICC("READY");
    tick(5);
    g_open_fails = g_wifi_calling = 0;
    g_uicc = UICC("NOT_READY");
    tick(5);
    assert(g_opens == 4);
    printf("test_ims_unload: ok\n");
    return 0;
}
