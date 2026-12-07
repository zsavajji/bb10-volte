#include "ims_watchdog.h"
#include "platform_clock.h"
#include "platform_log.h"
#include "platform_proc.h"

#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#ifdef __QNXNTO__
#include <devctl.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/neutrino.h>
#include <sys/procfs.h>
#endif

#define IMS_RRM_JOIN_STUCK_SEC 5

static int main_thread_joining(pid_t pid)
{
#ifdef __QNXNTO__
    char path[32];
    snprintf(path, sizeof(path), "/proc/%d/as", (int)pid);
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return 0;

    /* DCMD_PROC_TIDSTATUS answers with the next higher thread if tid 1 is gone. */
    procfs_status st;
    memset(&st, 0, sizeof(st));
    st.tid = 1;
    int joining = devctl(fd, DCMD_PROC_TIDSTATUS, &st, sizeof(st), NULL) == EOK &&
                  st.tid == 1 && st.state == STATE_JOIN;
    close(fd);
    return joining;
#else
    (void)pid;
    return 0;
#endif
}

/* ims_rrm hangs up a call by joining its mic thread. io-audio sometimes never answers
 * that thread's read (seen on a Passport), so the main thread waits forever, the phone
 * is never told the call ended and the dialer shows "ending". Killing ims_rrm clears
 * the call, and it is started again (cellular-restarter or ims_registration_check_health). A normal
 * teardown joins in about 20 ms, so 5 s of JOIN is never normal. SIGKILL, because the
 * stuck main thread cannot run a clean shutdown. */
void ims_watchdog_check(void)
{
    static pid_t join_pid = 0;
    static time_t join_since = 0;

    pid_t pid = find_pid_by_name("ims_rrm", 0);
    if (pid <= 0 || !main_thread_joining(pid))
    {
        join_pid = 0;
        join_since = 0;
        return;
    }

    time_t now = monotonic_sec();
    if (pid != join_pid)
    {
        join_pid = pid;
        join_since = now;
        return;
    }

    if (now - join_since >= IMS_RRM_JOIN_STUCK_SEC)
    {
        log_msg("[BBE] IMS_RRM_STUCK: main thread joining for %lds, killing pid %d",
                (long)(now - join_since), (int)pid);
        kill(pid, SIGKILL);
        join_pid = 0;
        join_since = 0;
    }
}
