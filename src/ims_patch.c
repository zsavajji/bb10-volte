#include "ims_patch.h"
#include "sys_utils.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/pathmgr.h>

#define SYSTEM_PATH "/radio/bin/ims_rrm"
#define IMS_RRM_SIZE 4787852 /* size of ims_rrm on the only rooted build, patched or not */
#define PATH_BUF (512 + 16)

/* The home-domain site is only wanted when a carrier uses its own learned domain (sip-learned).
   With this off it is reverted to the stock bytes. */
int g_ims_patch_home_domain = 0;

/* The RTCP-bandwidth site is only wanted for carriers that ship data/rtcp-bw-<id>; otherwise it is reverted to the stock bytes. */
int g_ims_patch_rtcp_bw = 0;

enum
{
    PATCH_ALWAYS,
    PATCH_HOME,   /* only with g_ims_patch_home_domain */
    PATCH_RTCP,   /* only with g_ims_patch_rtcp_bw */
    PATCH_RETIRED /* shipped by 2.34-2.37, now always reverted to stock */
};

typedef struct
{
    size_t off;
    size_t len; /* bytes at off, at most 16 */
    unsigned char from[16];
    unsigned char to[16];
    int use;
} patch_t;

static const patch_t patches[] = {
    /* SDP parser: an e= line it can't parse aborted the whole answer and hung up the call
       (Telus sends e=imsstirshaken@telus.com, valid per RFC 4566).
       `cbnz r0` becomes `b`, so the line is skipped. */
    {0x2086ae, 2, {0x68, 0xb9}, {0x0d, 0xe0}, PATCH_ALWAYS},
    /* Remote numbers without a '+' were shown as user@host (Viettel national format).
       `beq` becomes `nop`, so the user part is always used. */
    {0xd9ffa, 2, {0x08, 0xd0}, {0x00, 0xbf}, PATCH_ALWAYS},
    /* The SDP answer carried our own AMR/AMR-WB mode-set instead of the offered one.
       Telus offers mode-set=7 in an UPDATE and rejects 0,2,4,7 with 406, killing the call.
       ims_rrm can copy the offered mode-set, gated on AMR[WB].CopyRemoteModeSet, but only
       the '3GPP' scheme sets those to 1, and onMobileTechnologyChanged renames an unknown
       scheme ('3GPP' included) to 'Vodafone' first, so the gate always read its default 0.
       `movs r1, #0` becomes `movs r1, #1`: the default for AMR-WB, then AMR. */
    {0x24c6d8, 2, {0x00, 0x21}, {0x01, 0x21}, PATCH_ALWAYS},
    {0x24c700, 2, {0x00, 0x21}, {0x01, 0x21}, PATCH_ALWAYS},
    /* Incoming calls with no audio either way (MegaFon, Passport). Before answer a session
       drops RTP while its ignore flag (MediaSession +0x5c0, setIgnoreRtpMedia at 0x1b1e58) is
       set, but that only happens once our 183 is PRACKed. An RTP packet arriving earlier made
       onPacket (0x1e0636) open the speaker while ringing, so at answer the mic opened second,
       the voice path stayed dead, and the mic thread's read later blocked hangup forever.
       In the session constructor's MT-INVITE-with-preconditions branch (two copies of the
       constructor; Require and Supported each), the "log MT INVITE has ..." check becomes
       `movs r0, #1; strb.w r0, [r4, #0x5c0]; b.n <after the log>`: the flag starts set, and
       answering clears it as before. Only that log line is lost. */
    {0x1b2576, 8, {0x00, 0xf0, 0x06, 0xfb, 0x00, 0x28, 0x2e, 0xd0},
     {0x01, 0x20, 0x84, 0xf8, 0xc0, 0x05, 0x2e, 0xe0}, PATCH_ALWAYS},
    {0x1b25bc, 8, {0x00, 0xf0, 0xe3, 0xfa, 0x60, 0xb1, 0x16, 0xa9},
     {0x01, 0x20, 0x84, 0xf8, 0xc0, 0x05, 0x0b, 0xe0}, PATCH_ALWAYS},
    {0x1b2956, 8, {0x00, 0xf0, 0x16, 0xf9, 0x00, 0x28, 0x2e, 0xd0},
     {0x01, 0x20, 0x84, 0xf8, 0xc0, 0x05, 0x2e, 0xe0}, PATCH_ALWAYS},
    {0x1b299c, 8, {0x00, 0xf0, 0xf3, 0xf8, 0x60, 0xb1, 0x14, 0xa9},
     {0x01, 0x20, 0x84, 0xf8, 0xc0, 0x05, 0x0b, 0xe0}, PATCH_ALWAYS},
    /* Incoming calls rejected as busy (Beeline). sendEarlyProgressMessage (0x1a4fc4) alerts
       the phone on every 180 it sends. Beeline sends a precondition UPDATE after our first
       180, handleOffer answers "Precondition filled, sending 180", and the second alert makes
       the phone service see a second incoming call and reject it: 486 for the whole call.
       The alert's log check becomes `ldrb.w r3, [r4, #0xa61]; cbnz r3, <"NOT calling Alert
       User" log>; movs r3, #1; strb.w r3, [r4, #0xa61]; b.n <alert>`. +0xa61 is the dialog's
       got180Ringing, set by handlePEM only on a received 180 (outgoing calls), so on an
       incoming call it now means "already alerted". Only the "Alert User" log line is lost.
       ponytail: onDialogRequest clears +0xa61 after each SDP request in state 11, so a
       second network UPDATE would alert again; needs a byte nothing else clears. */
    {0x1a5460, 14, {0x06, 0xf0, 0xfb, 0xfc, 0x70, 0xb1, 0x4a, 0xa9, 0x08, 0x23, 0xdf, 0xf8, 0xd8, 0x25},
     {0x94, 0xf8, 0x61, 0x3a, 0xb3, 0xb9, 0x01, 0x23, 0x84, 0xf8, 0x61, 0x3a, 0x0a, 0xe0}, PATCH_ALWAYS},
    /* Outgoing calls ended as busy (Viettel, to some callees). After the first early dialog's
       AMR-WB answer and our precondition UPDATE (offering only AMR-WB), the network forks a
       second early dialog answering AMR-NB, which our INVITE did offer. handleAnswer
       (0x19ee4e) negotiates each media against the latest local SDP (the UPDATE's), fails,
       and hangs the call up with 486. A failed negotiation leaves the session's media alone.
       The failure branch (0x19f098: the "Failed to negotiate all medias" log, then
       hangUp(this, 486, 0, 1, 0)) becomes `ldr.w r0, [r4, #0x41c]; cmp r0, #0;
       bne.n <cleanup>; hangUp(...); b.n <cleanup>`. +0x41c is the media count of the remote
       SDP last accepted (+0x298, count at +0x184), so with an answer already in use the bad
       one is ignored, and the first answer of a call still hangs up as stock. That log line
       is lost; the hang-up path still logs hangUp(). Three sites, as an entry holds 16 bytes.
       Ignoring it also sets the dialog's ignore-early-RTP byte (+0xa60, the one a 180 sets
       under MediaDialog.IgnoreEarlyMediaAfter180; a successful handleAnswer clears it): the
       bne goes to 0x19f0b2, `movs r0, #1; strb.w r0, [r4, #0xa60]; b.n <cleanup>`, over the
       dead stock hang-up. See the handlePEM entry below for why. */
    {0x19f098, 16, {0x0c, 0xf0, 0xe2, 0xfe, 0x50, 0xb1, 0x04, 0x23, 0x15, 0x93, 0x58, 0x4b, 0x15, 0xa9, 0x58, 0x4a},
     {0xd4, 0xf8, 0x1c, 0x04, 0x00, 0x28, 0x08, 0xd1, 0x00, 0x22, 0x20, 0x46, 0x4f, 0xf4, 0xf3, 0x71}, PATCH_ALWAYS},
    {0x19f0a8, 10, {0x7b, 0x44, 0x7a, 0x44, 0x03, 0xf5, 0x19, 0x73, 0xe8, 0xf7},
     {0x01, 0x23, 0x00, 0x92, 0xff, 0xf7, 0x36, 0xfa, 0x53, 0xe0}, PATCH_ALWAYS},
    {0x19f0b2, 8, {0x66, 0xfe, 0x00, 0x22, 0x20, 0x46, 0x4f, 0xf4},
     {0x01, 0x20, 0x84, 0xf8, 0x60, 0x0a, 0x4f, 0xe0}, PATCH_ALWAYS},
    /* No ringback on those calls. The ignored fork is the network's ringback (P-Early-Media:
       sendrecv, AMR-NB), whose RTP the AMR-WB session drops ("Unknown payload type 117").
       handlePEM (0x19d7bc) still started early media for it, and callmgr stopped the phone's
       own ringback tone, so the caller heard silence until the answer. Its start/stop log
       (0x19dc46) becomes `ldrb.w r3, [r5, #0xa60]; cbz r3, 1f; movs r6, #0; 1: b.n 0x19dc6a`:
       with the ignore byte set, a sendrecv no longer counts as an early media start (r6), so
       the local tone plays on and the network's RTP stays ignored. The answer's own path sets
       the media live as before. That log line is lost. */
    {0x19dc46, 10, {0x0e, 0xf0, 0x08, 0xf9, 0x70, 0xb1, 0x22, 0xa9, 0x08, 0x23},
     {0x95, 0xf8, 0x60, 0x3a, 0x03, 0xb1, 0x00, 0x26, 0x0c, 0xe0}, PATCH_ALWAYS},
    /* The phone's own ringback tone only ever started on a 180 Ringing: handleCallStateChange
       (0xd4080) sends remote-ringing with tone 4 ("Sending Ring back tone") for stack state 7
       while dialling, and with tone 1 ("Stopping Ring back tone", the network plays it) for
       state 2, a 183. Viettel's forked calls send only 183s, so with the ringback fork ignored
       the caller heard silence. Now state 2 while dialling also takes the tone-4 path. Early
       media (state 3) and the answer (state 5) still stop it. The `bne` after `cmp r3, #7`
       (0xd50cc) goes to a stub at 0xd5110, `cmp r3, #2; beq <log + play>; b.n <stock>`. Its
       room comes from the second copy of the "Sending" log (0xd5102), replaced by the tone
       call itself: `mov r0, r4; ldr r1, [sp, #0x88]; movs r2, #4; mov r3, r6;
       bl 0xcc8d4; b.n <exit>`. The slog line stays. */
    {0xd50cc, 2, {0x34, 0xd1}, {0x20, 0xd1}, PATCH_ALWAYS},
    {0xd5102, 16, {0x38, 0x46, 0x18, 0xf0, 0xfe, 0xfe, 0x05, 0x21, 0x2a, 0x46, 0x33, 0x46, 0x00, 0x95, 0x01, 0x95},
     {0x20, 0x46, 0x22, 0x99, 0x04, 0x22, 0x33, 0x46, 0xf7, 0xf7, 0xe3, 0xfb, 0x22, 0xe1, 0x02, 0x2b}, PATCH_ALWAYS},
    {0xd5112, 4, {0x02, 0x95, 0xcd, 0xf8}, {0xdc, 0xd0, 0x10, 0xe0}, PATCH_ALWAYS},
    /* Answered calls with no audio either way (Viettel, after the fork fix above). When a
       dialog leaves the early state, setDialogState (0x16f744) sends a BYE ("Transaction
       completed in another fork") to every other early dialog of the call. Viettel's SBC
       keeps one session per call, so a BYE on the ringback fork ends the answered call too:
       no RTP after the 200 OK, and our later BYE gets "sbrs session not found". The branch
       into that loop (0x16f8bc, b.n 0x16f9e2) now jumps to the loop's exit (0x16f9e8):
       other early dialogs are just dropped, and the network's own CANCEL ends them. A
       hang-up during ringing still sends its BYE and CANCEL. */
    {0x16f8bc, 2, {0x91, 0xe0}, {0x94, 0xe0}, PATCH_ALWAYS},
    /* SDP b=RR/b=RS. Every SDP says b=RS:0 b=RR:0 (RTCP off); Telekom DE ends calls with
       503 (1:223) as soon as it sees our SDP, and its own offers carry b=RS:600 b=RR:2000.
       calcRtcpBandwidth (0x1d9ac8) first checks the RTCP period at this+0x608 and writes
       RR = RS = 0 when it is <= 0. The period is getInt("MediaDialog.PeriodSR", 1000) only if
       the media check at vtable +0x120 (0x1db26c) passes, else 0, and on these calls it is 0.
       `ble` becomes `nop`, so the scheme-3GPP formula always runs: RR = 3.75% and RS = 1.25%
       of AudioBandwidth * 1000. The non-3GPP branch divides by the period, so this stays
       per carrier (data/rtcp-bw-<id>), on carriers known to use scheme 3GPP. */
    {0x1d9b16, 2, {0x55, 0xdd}, {0x00, 0xbf}, PATCH_RTCP},
    /* The formula reads "Updated.MediaDialog.AudioBandwidth", 0 at offer time. The literal
       read at 0x1d9b6e is moved 8 bytes on, to the string's own suffix
       "MediaDialog.AudioBandwidth" (41 from startup), giving b=RR:1537 b=RS:512. */
    {0x1d9c1c, 2, {0xe7, 0x15}, {0xef, 0x15}, PATCH_RTCP},
    /* Per-carrier home domain. The setter (0x8d0ea) keeps the domain in the base slot +0x300
       with its source; while that source is 9 (IMSI/IMPU-derived) or 2 (@ims
       Home_network_domain_name), it only accepts a new value from source 7 or 9, so the
       carrier config always lost to the IMSI domain. `sub.w lr, r4, #9` becomes `#2`: the
       accepted pair is now 7 or 2, so the config replaces the IMSI domain whichever comes
       first and the IMSI domain can't take it back. The value stays in +0x300 with the stock
       write, so every reader agrees (the dial getter, the HomeDomain dump, registration). */
    {0x8d176, 2, {0x09, 0x0e}, {0x02, 0x0e}, PATCH_HOME},
    /* 2.34-2.37 moved source 2 into the override slot +0x320 as source 7 instead. That left
       +0x300 empty, which code reading it directly can't handle: CoopVoce logged
       `HomeDomain[0]:` and looped on `route: INVALID to CELL` with no REGISTER. */
    {0x8d218, 2, {0x07, 0x2c}, {0x02, 0x2c}, PATCH_RETIRED},
    {0x8d220, 2, {0x22, 0x46}, {0x07, 0x22}, PATCH_RETIRED},
};

#define PATCH_COUNT (sizeof(patches) / sizeof(patches[0]))

static int patch_wanted(size_t i)
{
    return patches[i].use == PATCH_ALWAYS ||
           (patches[i].use == PATCH_HOME && g_ims_patch_home_domain) ||
           (patches[i].use == PATCH_RTCP && g_ims_patch_rtcp_bw);
}

/* A site may already hold its patched bytes, since other addons copy and stack on our copy.
   Anything else at a site means a different build, and nothing is touched. */
int ims_patch_buffer(unsigned char *buf, size_t len)
{
    int changed = 0;
    size_t i;

    for (i = 0; i < PATCH_COUNT; i++)
    {
        if (patches[i].off + patches[i].len > len ||
            (memcmp(buf + patches[i].off, patches[i].from, patches[i].len) != 0 &&
             memcmp(buf + patches[i].off, patches[i].to, patches[i].len) != 0))
            return -1;
    }

    for (i = 0; i < PATCH_COUNT; i++)
    {
        int want_to = patch_wanted(i);
        const unsigned char *target = want_to ? patches[i].to : patches[i].from;
        const unsigned char *other = want_to ? patches[i].from : patches[i].to;

        if (memcmp(buf + patches[i].off, target, patches[i].len) != 0 &&
            memcmp(buf + patches[i].off, other, patches[i].len) == 0)
        {
            memcpy(buf + patches[i].off, target, patches[i].len);
            changed = 1;
        }
    }

    return changed;
}

/* The whole file in memory, or NULL unless it is exactly IMS_RRM_SIZE bytes. */
static unsigned char *read_exact(const char *path)
{
    unsigned char *buf = malloc(IMS_RRM_SIZE + 1);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    size_t len = 0;
    ssize_t n = 0;

    if (!buf || fd < 0)
    {
        free(buf);
        if (fd >= 0)
            close(fd);
        return NULL;
    }

    /* One byte more than expected, so a longer file shows up as a size mismatch. */
    while (len <= IMS_RRM_SIZE)
    {
        n = read(fd, buf + len, IMS_RRM_SIZE + 1 - len);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        len += n;
    }
    close(fd);

    if (n < 0 || len != IMS_RRM_SIZE)
    {
        free(buf);
        return NULL;
    }
    return buf;
}

/* Writes <dst>.tmp, then renames it over dst, so dst is never half written. */
static int write_replace(const char *dst, const unsigned char *buf, size_t len)
{
    char tmp[PATH_BUF];
    size_t done = 0;
    int ok;
    int fd;

    if (snprintf(tmp, sizeof(tmp), "%s.tmp", dst) >= (int)sizeof(tmp))
        return -1;

    fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0755);
    if (fd < 0)
        return -1;

    while (done < len)
    {
        ssize_t n = write(fd, buf + done, len - done);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        done += n;
    }

    ok = (close(fd) == 0 && done == len && rename(tmp, dst) == 0);
    if (!ok)
        unlink(tmp);
    return ok ? 0 : -1;
}

/* src and dst may be the same file: src is read fully first and dst is replaced by a rename. */
int ims_patch_file(const char *src, const char *dst)
{
    unsigned char *buf = read_exact(src);
    int rc;

    if (!buf)
        return -1;

    rc = ims_patch_buffer(buf, IMS_RRM_SIZE);
    if (rc == 1 && write_replace(dst, buf, IMS_RRM_SIZE) != 0)
        rc = -1;

    free(buf);
    return rc;
}

/* The installer links SYSTEM_PATH to <init>/ims_rrm at boot, and another addon installed later can
   link its own patched copy over ours. A reinstall copies the file onto itself, which leaves it
   empty (or stale, if ims_rrm was running). So check whatever SYSTEM_PATH resolves to before each
   start and rebuild our copy if it is unusable. */
const char *ims_rrm_binary(void)
{
    static char path[PATH_BUF];
    char trust[PATH_BUF + 1];
    int rc;

    snprintf(path, sizeof(path), "%s/ims_rrm", g_init_path);

    rc = ims_patch_file(SYSTEM_PATH, path);
    if (rc < 0)
    {
        /* Drops a link to a broken copy. The real file on the read-only rcfs can't be deleted. */
        unlink(SYSTEM_PATH);
        rc = ims_patch_file(SYSTEM_PATH, path);
    }
    if (rc < 0)
    {
        log_msg("[BBE] IMS_RRM: unpatched (unknown build)");
        return SYSTEM_PATH;
    }

    /* Already carries our bytes, maybe in another addon's copy stacked on ours. */
    if (rc == 0)
    {
        log_msg("[BBE] IMS_RRM: patched");
        return SYSTEM_PATH;
    }

    /* Files written at runtime are untrusted and can't be executed.
       The addon installer trusts its own files the same way. */
    snprintf(trust, sizeof(trust), "!%s", path);
    char *argv[] = {"/proc/boot/pathtrust", trust, NULL};
    if (run_cmd_spawn(argv, NULL) != 0)
    {
        log_msg("[BBE] IMS_RRM: unpatched (trust failed)");
        return SYSTEM_PATH;
    }

    /* Same link the installer makes at boot. */
    unlink(SYSTEM_PATH);
    if (pathmgr_symlink(path, SYSTEM_PATH) != 0)
    {
        log_msg("[BBE] IMS_RRM: link failed: %s", strerror(errno));
        return path;
    }

    log_msg("[BBE] IMS_RRM: repaired");
    return SYSTEM_PATH;
}
