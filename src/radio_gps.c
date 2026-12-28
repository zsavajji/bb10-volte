#include "radio_gps.h"
#include "platform_clock.h"
#include "platform_file.h"
#include "platform_log.h"
#include "platform_pps.h"
#include "switches.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* After a modem reset, qct_rrm replays its last GPS request ("GPS modem reset recovery: replaying last gps request"),
 * also one that was cancelled before. location_manager no longer knows about it, throws away every fix ("received
 * position when provider was in IDLE state") and never sends the stop. Seen on the Classic, 2026-12-27: GPS ran for 26
 * hours and took the screen-off drain from 2.5 to 4.2 % an hour. Reproduced there with a GPS request, its cancel and a
 * modem reset 9 s later.
 *
 * A new GNSS request makes qct_rrm take over the running session, and ending that request sends the stop. qct_rrm acts
 * on it 60 s later (its linger timer). Next to an app's own request ours changes nothing, so it goes out after every
 * reset: no status object shows the session reliably. provider_stats said "tracking" on 2026-12-27, but "idle" in the
 * reproduction. */

#define PPS_MODEM_RESET "/pps/services/radioctrl/modem0/ssr/ssr_status?delta" /* published at every modem reset */
#define PPS_GPS_CONTROL "/pps/services/geolocation/control"
#define PPS_PHONE "/pps/services/phone/public/status"

#define SETTLE_SEC 60     /* after the last sign of a reset: the replay comes with the modem, about 10 s in */
#define GPS_REQUEST_SEC 5 /* how long our own request lasts */

/* 0 when the request and its cancel were both sent. */
static int request_and_cancel(void)
{
    static const char request[] =
        "msg::location\nid::bbe_gps_release\n"
        "dat:json:{\"period\":1,\"accuracy\":0,\"response_time\":0,\"provider\":\"gnss\","
        "\"fix_type\":\"gps_autonomous\",\"background\":true,\"show_icon\":false}\n";
    static const char cancel[] = "msg::cancel\nid::bbe_gps_release\n";

    int fd = open(PPS_GPS_CONTROL, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return -1;
    int rc = write_all(fd, request, strlen(request));
    if (rc == 0)
    {
        sleep(GPS_REQUEST_SEC);
        rc = write_all(fd, cancel, strlen(cancel));
    }
    int err = errno;
    close(fd); /* location_manager also ends the request here, whatever happened above */
    errno = err;
    return rc;
}

/* 1 when the reset object was published since the last look. What it held at the first look does not count. */
static int modem_was_reset(void)
{
    static int fd = -1;
    char buf[256];
    int first = fd < 0, published = 0;

    if (first)
        fd = open(PPS_MODEM_RESET, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    for (int i = 0; fd >= 0 && i < 32 && read(fd, buf, sizeof(buf)) > 0; i++)
        published = 1;
    return published && !first;
}

void radio_gps_check(void)
{
    static time_t due; /* when to act on the last reset, 0 when done */
    time_t now = monotonic_sec();

    if (!switch_on(SWITCH_GPS_RELEASE, 0))
        return;
    if (modem_was_reset())
        due = now + SETTLE_SEC;
    /* an emergency call runs its own GPS session */
    if (!due || now < due || !pps_attr_contains(PPS_PHONE, "phone_state", "idle"))
        return;

    due = 0;
    if (request_and_cancel() == 0)
        log_msg("[BBE] GPS_RELEASE: modem reset, ended the GPS session it may have left running");
    else
        log_msg("[BBE] GPS_RELEASE_FAILED: %s", strerror(errno));
}
