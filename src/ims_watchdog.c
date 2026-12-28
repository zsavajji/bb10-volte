#include "ims_watchdog.h"
#include "dial_state.h"
#include "ims_status.h"
#include "platform_clock.h"
#include "platform_file.h"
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

#define IMS_RRM_STUCK_SEC 5

#ifndef PPS_SMS
#define PPS_SMS "/pps/services/cellular/sms/status"
#endif
#define SMS_STUCK_SEC 35 /* after SIP's own 32 s, before the 45 s at which qct_rrm forgets the message */

typedef struct
{
    const char *what; /* NULL when thread 1 is not waiting for another thread */
    unsigned long object; /* the thread or the mutex it waits for */
} main_wait_t;

static main_wait_t main_thread_wait(pid_t pid)
{
    main_wait_t wait = {NULL, 0};
#ifdef __QNXNTO__
    char path[32];
    snprintf(path, sizeof(path), "/proc/%d/as", (int)pid);
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return wait;

    /* DCMD_PROC_TIDSTATUS answers with the next higher thread if tid 1 is gone. */
    procfs_status st;
    memset(&st, 0, sizeof(st));
    st.tid = 1;
    if (devctl(fd, DCMD_PROC_TIDSTATUS, &st, sizeof(st), NULL) == EOK && st.tid == 1)
    {
        if (st.state == STATE_JOIN)
            wait = (main_wait_t){"joining", (unsigned long)st.blocked.join.tid};
        else if (st.state == STATE_MUTEX)
            wait = (main_wait_t){"locked out", (unsigned long)st.blocked.sync.sync};
    }
    close(fd);
#else
    (void)pid;
#endif
    return wait;
}

/* ims_rrm hangs up a call by joining its mic thread, and io-audio sometimes never answers that read. Or io-audio
   never answers while a thread opens the mic or the speaker: that thread keeps the audio lock, and the main thread
   waits for it at the next hangup (MegaFon, 2026-12-20). The phone is then never told the call ended, and the dialer
   hangs with it. Killing ims_rrm clears the call and it starts again. A normal teardown takes about 20 ms, so 5 s of
   waiting for the same thread or mutex is not normal. SIGKILL: the stuck main thread cannot run a clean shutdown. */
void ims_watchdog_check(void)
{
    static pid_t stuck_pid = 0;
    static main_wait_t stuck;
    static time_t since = 0;

    pid_t pid = find_pid_by_name("ims_rrm", 0);
    main_wait_t wait = {NULL, 0};
    if (pid > 0)
        wait = main_thread_wait(pid);
    if (!wait.what)
    {
        stuck_pid = 0;
        return;
    }

    time_t now = monotonic_sec();
    if (pid != stuck_pid || wait.what != stuck.what || wait.object != stuck.object)
    {
        stuck_pid = pid;
        stuck = wait;
        since = now;
        return;
    }

    if (now - since >= IMS_RRM_STUCK_SEC)
    {
        log_msg("[BBE] IMS_RRM_STUCK: main thread %s for %lds, killing pid %d", wait.what, (long)(now - since), (int)pid);
        kill(pid, SIGKILL);
        stuck_pid = 0;
    }
}

/* A text sent over IMS that never gets its answer blocks every later one until a reboot (Bouygues, 2026-12-28). Either
   the network acknowledges the SIP message and never sends the RP-ACK: qct_rrm forgets the text after 45 s without
   telling the phone. Or the connection changes under the SIP message: qct_rrm waits for its result with no timer at all.
   While it still remembers the text, losing ims_rrm makes it report a failed send, which frees the queue. So kill
   ims_rrm in time; the health check starts it again. Every message changes an attribute of the object (messageId, the
   counters), so a long run of texts never looks like one stuck text. Once per message: a second kill cannot help. */
static char g_sms_pending[1024]; /* the object as it was when the current message was first seen; "" when idle */

int ims_watchdog_sms_pending(void)
{
    return g_sms_pending[0] != '\0';
}

void ims_watchdog_check_sms(void)
{
    static time_t since = 0;
    static int done = 0;
    char now_text[sizeof(g_sms_pending)] = "";

    if (read_file(PPS_SMS, now_text, sizeof(now_text)) <= 0 || !strstr(now_text, "smsServiceBusy:b:true"))
    {
        g_sms_pending[0] = '\0';
        return;
    }
    time_t now = monotonic_sec();
    if (strcmp(now_text, g_sms_pending) != 0)
    {
        strcpy(g_sms_pending, now_text);
        since = now;
        done = 0;
        return;
    }
    if (done || now - since < SMS_STUCK_SEC || dial_call_active() || !ims_status_registered())
        return;

    pid_t pid = find_pid_by_name("ims_rrm", 0);
    if (pid <= 0)
        return;
    log_msg("[BBE] SMS_STUCK: no answer for %lds, restarting ims_rrm (pid %d)", (long)(now - since), (int)pid);
    kill(pid, SIGKILL);
    done = 1;
}
