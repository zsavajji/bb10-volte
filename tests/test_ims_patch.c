/* Run with `make test`. Builds ims_patch.c without QNX's slog2 and the daemon. */
#include <assert.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The real header needs QNX's slog2. */
#define PLATFORM_LOG_H
void log_msg(const char *fmt, ...);

#include "ims_patch.c"
#include "platform_patch.c"
#include "platform_file.c"
#include "wifi_patches.c"

/* What the old ims_patch.c asked of each site: the same as the mask ims_patch_buffer() builds. */
static int patch_wanted(const patch_t *p)
{
    return p->use == PATCH_ALWAYS || (p->use == PATCH_HOME && g_ims_patch_home_domain) ||
           (p->use == PATCH_RTCP && g_ims_patch_rtcp_bw) || (p->use == PATCH_WIFI && g_wifi_calling) ||
           (p->use == PATCH_PANI && g_ims_patch_pani) || (p->use == PATCH_UA && g_ims_ua[0]);
}

int g_wifi_calling;

char g_init_path[512];
char g_data_path[512];

/* wifi_patches_iked_binary() asks these; test_patched_binaries.c runs it. */
sim_identity_t g_sim;
int wifi_epdg_gateway_imei(const char *mcc, const char *mnc)
{
    (void)mcc;
    (void)mnc;
    return 0;
}
int wifi_epdg_gateway_ipv4(const char *mcc, const char *mnc)
{
    (void)mcc;
    (void)mnc;
    return 0;
}

void log_msg(const char *fmt, ...)
{
    (void)fmt;
}

int run_cmd_spawn(char *const argv[], const char *log_path)
{
    (void)argv;
    (void)log_path;
    return 0;
}

int pathmgr_symlink(const char *path, const char *symlink)
{
    (void)path;
    (void)symlink;
    return 0;
}

#define REAL_BINARY "re/q10/ims_rrm"
#define SIZE IMS_RRM_SIZE
#define COUNT (sizeof(patches) / sizeof(patches[0]))

static void put(unsigned char *buf, size_t i, int to)
{
    memcpy(buf + patches[i].off, to ? patches[i].to : patches[i].from, patches[i].len);
}

/* The User-Agent slot is not a table site: ims_patch_buffer() writes it whole, zero padded. */
#define SAMSUNG_UA "samsung_SM-F731B_Android14_UP1A.231005.007"
#define UA_55 "0123456789012345678901234567890123456789012345678901234"
#define UA_SLOT_LEN sizeof(ua_stock)

static int slot_holds(const unsigned char *buf, const char *text)
{
    unsigned char want[UA_SLOT_LEN] = {0};

    memcpy(want, text, strlen(text));
    return memcmp(buf + UA_SLOT, want, sizeof(want)) == 0;
}

static void check_buffer(void)
{
    unsigned char *buf = calloc(1, SIZE);

    g_ims_patch_home_domain = 1;
    g_ims_patch_rtcp_bw = 1;
    g_ims_patch_pani = 1;
    snprintf(g_ims_ua, sizeof(g_ims_ua), "%s", SAMSUNG_UA);
    g_wifi_calling = 1;
    unsigned char *copy = calloc(1, SIZE);

    assert(buf && copy);

    /* Neither site matches */
    assert(ims_patch_buffer(buf, SIZE) == -1);
    assert(memcmp(buf, copy, SIZE) == 0);

    /* Only one site matches: nothing is written */
    put(buf, 0, 0);
    memcpy(copy, buf, SIZE);
    assert(ims_patch_buffer(buf, SIZE) == -1);
    assert(memcmp(buf, copy, SIZE) == 0);

    /* Too short for the second site */
    put(buf, 1, 0);
    assert(ims_patch_buffer(buf, 0xd9ffa + 1) == -1);

    /* All match */
    for (size_t i = 2; i < COUNT; i++)
        put(buf, i, 0);
    buf[IMS_SMS_REPLY_OFFSET] = 0xff;
    memcpy(copy, buf, SIZE);
    assert(ims_patch_buffer(buf, SIZE) == -1);
    assert(memcmp(buf, copy, SIZE) == 0);
    buf[IMS_SMS_REPLY_OFFSET] = 0;
    assert(ims_patch_buffer(buf, SIZE) == 1);
    assert(memcmp(buf + IMS_SMS_REPLY_OFFSET, ims_sms_reply_code, sizeof(ims_sms_reply_code)) == 0);
    /* The SMS code of 3.1.3-7, which jumped to a wrong mutex_init, is replaced where it is. */
    buf[IMS_SMS_REPLY_OFFSET + 0xf4] ^= 0xff;
    assert(ims_patch_buffer(buf, SIZE) == 1);
    assert(memcmp(buf + IMS_SMS_REPLY_OFFSET, ims_sms_reply_code, sizeof(ims_sms_reply_code)) == 0);
    assert(ims_patch_buffer(buf, SIZE) == 0);
    assert(memcmp(buf + 0x2086ae, "\x0d\xe0", 2) == 0);
    assert(memcmp(buf + 0xd9ffa, "\x00\xbf", 2) == 0);
    /* RECONNECT timer without a transport */
    assert(memcmp(buf + 0x152f2c, "\x72\x42", 2) == 0 && memcmp(buf + 0x152f40, "\x9e\xb1", 2) == 0);
    assert(memcmp(buf + 0x7a6e8, "\xaf\xf3\x00\x80", 4) == 0); /* USSD: refused over IMS, sent over cellular */
    assert(memcmp(buf + 0x24c6d8, "\x01\x21", 2) == 0);
    assert(memcmp(buf + 0x24c700, "\x01\x21", 2) == 0);
    assert(memcmp(buf + 0x1b2956, "\x01\x20\x84\xf8\xc0\x05\x2e\xe0", 8) == 0);
    assert(memcmp(buf + 0x3da163, "3des", 5) == 0);
    assert(memcmp(buf + 0x1a867a, "\x00\xf0\x35\xb8", 4) == 0); /* PRACK with SDP: to the helper */
    assert(memcmp(buf + 0x13c9e2, "\x04\x24\x30\xb9", 4) == 0); /* incoming call answered: state 4 before the rung marker */
    assert(memcmp(buf + 0x1ab27c, "\x02\x2d\x00\xf0\x84\x80", 6) == 0); /* handleOffer replies to all but ACK */
    assert(memcmp(buf + 0xeb2d6, "\x6f\xf7\x74\xed", 4) == 0); /* blx memcpy across the two entries */
    assert(memcmp(buf + 0x315318, "\x00\x90\x01\x97", 4) == 0); /* NAI: MNC before MCC */
    assert(memcmp(buf + 0x315292, "\x03\x46\x7a\x44\x00\x95", 6) == 0); /* ePDG gateway name: MNC before MCC */
    assert(memcmp(buf + 0x30d954, "\x03\x21", 2) == 0); /* ePDG configure: WIFI_CONNECTED too */
    assert(memcmp(buf + 0x3156da, "\x02\xe0", 2) == 0); /* Wi-Fi reconnect: always ask the VPN profile again */
    assert(memcmp(buf + 0x3138e0, "\x0a\x23\xa3\x65", 4) == 0); /* ePDG connected: retry count back to 10 */
    assert(memcmp(buf + 0xc5768, "\x00\xbf\x00\xbf", 4) == 0); /* ifcSwitch: Wi-Fi uses the same-interface compare */
    assert(memcmp(buf + 0x3179b2, "\x3c\xe0", 2) == 0); /* register_wifi_interface: no ePDG, no rove-in */
    assert(memcmp(buf + 0x25692a, "\x00\xbf", 2) == 0); /* getLocalAddress: IFF_UP not required */
    /* ePDG profile: private_ipv6_override = the request string kept in r6, never the published local_ip */
    assert(memcmp(buf + 0x314402, "\xd0\xb1", 2) == 0 && memcmp(buf + 0x31440a, "\x06\x46\xa8\xb1", 4) == 0);
    assert(memcmp(buf + 0x314414, "\x32\x46\x46\xf5\xb4\xef\x00\xbf", 8) == 0);
    assert(memcmp(buf + 0x314430, "\x32\x46\x00\xbf", 4) == 0);
    assert(memcmp(buf + 0x315360, "\xf0\xb5\x0a\x46\x01\xf1\x80\x01", 8) == 0); /* localid = base64(NAI) */
    assert(*(unsigned *)(buf + 0x316614) + 0x3261b0 == 0x1435f); /* IKE hash: sha256, not none */

    /* Again: already patched, nothing changes */
    memcpy(copy, buf, SIZE);
    assert(ims_patch_buffer(buf, SIZE) == 0);
    assert(memcmp(buf, copy, SIZE) == 0);

    /* One site already patched, the others stock */
    for (size_t i = 1; i < COUNT; i++)
        put(buf, i, 0);
    assert(ims_patch_buffer(buf, SIZE) == 1);
    for (size_t i = 0; i < COUNT; i++)
        assert(memcmp(buf + patches[i].off,
                      patches[i].use == PATCH_RETIRED ? patches[i].from : patches[i].to, patches[i].len) == 0);

    free(buf);
    free(copy);
}

static unsigned char *slurp(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    unsigned char *buf = malloc(IMS_RRM_SIZE + 1);

    assert(f && buf);
    *len = fread(buf, 1, IMS_RRM_SIZE + 1, f);
    fclose(f);
    return buf;
}

static void spit(const char *path, const unsigned char *buf, size_t len)
{
    FILE *f = fopen(path, "wb");

    assert(f && fwrite(buf, 1, len, f) == len);
    fclose(f);
}

static void check_real_binary(void)
{
    unsigned char *stock, *patched, *other, *self;
    size_t len;

    if (access(REAL_BINARY, R_OK) != 0)
    {
        printf("skipped real binary\n");
        return;
    }

    /* On: the blocks checked below are Wi-Fi calling sites. */
    g_wifi_calling = 1;

    unlink("build/ims_rrm_patched");
    unlink("build/ims_rrm_again");
    unlink("build/ims_rrm_bad");
    unlink("build/ims_rrm_empty");

    assert(ims_patch_file(REAL_BINARY, "build/ims_rrm_patched") == 1);
    assert(access("build/ims_rrm_patched", X_OK) == 0);
    {
        /* The whole ePDG-profile block after patching, checked by disassembly when the patch was made */
        static const char block[] = "\xe0\x68\x01\x21\xf9\xf7\xcf\xf8\xd0\xb1\xe0\x68\xf9\xf7\x3f\xfe\x06\x46\xa8\xb1\x85\x49\x10\xa8\x79\x44\x32\x46\x46\xf5\xb4\xef\x00\xbf\x00\xbf\x00\xbf\x00\xbf\x00\xbf\x00\xbf\x00\xbf\x00\xbf\x00\xbf\x7f\x49\x10\xa8\x32\x46\x00\xbf\x79\x44\x46\xf5\xa4\xef";
        unsigned char got[64];
        FILE *f = fopen("build/ims_rrm_patched", "rb");
        assert(f && fseek(f, 0x3143fa, SEEK_SET) == 0 && fread(got, 1, 64, f) == 64);
        assert(memcmp(got, block, 64) == 0);
        /* getLocalAddress: ldr r3,[r5,#8]; lsls r3,r3,#31; nop (was bpl: skip an interface without IFF_UP) */
        assert(fseek(f, 0x256926, SEEK_SET) == 0 && fread(got, 1, 6, f) == 6);
        fclose(f);
        assert(memcmp(got, "\xab\x68\xdb\x07\x00\xbf", 6) == 0);

        /* The two network-monitor helpers, as run in an ARM emulator when they were written: "is this reader usable"
           at 0x3153c8 and "which access is this P-CSCF list for" at 0x3153e4, and the calls to them. */
        static const char helpers[] =
            "\x10\xb5\x04\x46\xe5\xf5\x27\xfb\x38\xb9\x94\xf8\x6c\x00\x94\xf8\x6d\x10\x08\x43\x0c\xbf\x01\x20\x00\x20\x10\xbd"
            "\x85\x6a\x3d\xb1\x23\x68\x59\x06\x48\xbf\x4f\xf4\x00\x15\x19\x06\x48\xbf\x02\x25\x29\x46\x70\x47";
        /* The handler for a closed SIP connection, emulated too: an unanswered REGISTER times out in 3 s. */
        static const char closed[] =
            "\x73\xb5\x84\xb0\xd4\xf8\xbc\x30\x8b\xbb\x05\x6b\x7d\xb3\xad\x68\x6d\xb3\xd5\xf8\x80\x60\x56\xb3\x02\x93\x68\x46"
            "\x31\x1d\xb6\xf5\x07\xfc\x74\x69\xa4\xb1\xa0\x68\xd0\xe9\x03\x12\x11\x43\x82\x6b\x11\x43\x0b\xd1\x80\x69\x10\x49"
            "\x79\x44\x85\xf6\xdc\xfc\x28\xb9\x02\xa8\x04\xf1\x08\x01\xe2\xf5\x11\xfa\x01\xe0\x64\x68\xe9\xe7\x68\x46\x8b\xf5"
            "\xa9\xfc\x02\x9b\x4b\xb1\x28\x46\x02\xa9\x40\xf6\xb8\x32\x01\x23\xa2\xf6\x98\xf8\x02\xa8\xe2\xf5\xf3\xf9\x04\xb0"
            "\xbd\xe8\x73\x40\xbb\xf5\xbc\xbd\x5f\x19\x00\x00";
        /* The address helper for a move while registered, in two pieces, emulated (emu_t.py). */
        static const char addr1[] =
            "\xf1\xb5\x0e\x99\x05\x46\x86\xb0\x0b\x68\x68\x46\x1b\x6f\x98\x47\x68\x46\x6f\x46\x41\xf6\x1a\xfe\x88\xb1\x63\x8b"
            "\x1b\xb1\x20\x1d\x39\x46\x6f\xf6\xa1\xf9\xac\x6d\x2c\xb1\x00\xf0\x1c\xf8\x10\xb1\x00\x23\xa4\xf8\x74\x30\xec\x6d"
            "\x0c\xb1\x00\xf0\x14\xf8\x06\xb0\xbd\xe8\xf1\x40\x00\x21\x00\x22\x20\xf7\x40\xb9";
        static const char addr2[] =
            "\x40\xb5\x23\x68\x20\x46\x9b\x69\x98\x47\x06\x46\xb2\x8a\xbb\x8a\x9a\x42\x09\xd1\x01\x3a\x12\x01\xb0\x58\xbb\x58"
            "\x98\x42\x03\xd1\x04\x3a\xf9\xdc\x00\x20\x40\xbd\x23\x68\x20\x46\x9b\x6a\x98\x47\x30\x46\x39\x46\x6f\xf6\x65\xf9"
            "\x01\x20\x40\xbd";
        /* One REGISTER per move: the test for a repeated address event, emulated (emu_once.py). */
        static const char once[] =
            "\x70\x47\x00\xbf\xf3\xb5\xa7\xb0\x04\x46\xe3\x6d\xb3\xf5\x00\x7f\x4e\xd1\x04\xf5\xcc\x70\x52\xf7\xd5\xfa\x00\x29"
            "\x48\xd1\x03\x28\x46\xd2\xa5\x6e\x25\xb3\xae\x68\x16\xb3\xb6\x6d\x06\xb3\x06\xf1\x08\x00\x04\xf5\xb6\x71\x7f\xf7"
            "\x3b\xfe\xc8\xb1\x28\x46\x1a\xf0\xf7\xf9\x38\xf0\x00\xf9\x01\x46\x91\xb1\x06\xf1\x60\x00\x7f\xf7\x2f\xfe\x68\xb1"
            "\xf0\x6d\x58\xb1\x80\x69\x48\xb1\x46\x68\x80\x23\x02\x93\x30\x46\x03\xa9\x02\xaa\x56\xf6\x64\xec\x00\xb9\x00\xe0"
            "\x1e\xe0\x90\x23\x02\x93\x02\xab\x00\x93\x30\x46\x4f\xf6\xff\x71\x4f\xf4\x00\x62\x03\xab\x57\xf6\x20\xed\x88\xb9"
            "\x0b\x49\x0c\x4a\x01\xa8\x79\x44\x7a\x44\x58\xf7\x9b\xfe\x01\x98\x03\xa9\x57\xf6\xf4\xee\x07\x46\x01\xa8\xfb\xf7"
            "\x00\xfa\x0f\xb9\x27\xb0\xf3\xbd\x27\xb0\xbd\xe8\xf3\x40\x51\xf7\x7f\xbb\x00\xbf\x21\x04\x15\x00\x32\x04\x15\x00";
        /* Cellular-Network-Info on Wi-Fi with its age, and its removal, emulated (emu_cni.py). */
        static const char cell[] =
            "\xf0\xb5\x9b\xb0\x04\x46\x0d\x46\x0a\x46\x18\x49\x79\x44\x14\xf0\x55\xf9\x17\x4e\x7e\x44\x36\x68\x2e\xb3\x02\x20"
            "\x02\xa9\x56\xf6\xcc\xec\x02\x9a\x13\x4b\x7b\x44\x30\x6c\x00\xb1\x1a\x60\x1b\x68\xcb\xb1\xd7\x1a\xbd\xb1\x2b\x78"
            "\x49\x2b\x14\xd1\xd6\xf8\x04\x31\x8b\xb1\xd6\xf8\x08\x21\x06\xf1\xf4\x03\x0f\x2a\x88\xbf\x1b\x68\x00\x97\x02\xa8"
            "\x60\x21\x08\xa2\x56\xf6\xfa\xeb\x20\x46\x0b\xa1\x02\xaa\x14\xf0\x2b\xf9\x1b\xb0\xf0\xbd\x00\xbf\x41\xf9\x18\x00"
            "\x3c\xc2\x28\x00\x02\xe4\x29\x00\x25\x73\x3b\x63\x65\x6c\x6c\x2d\x69\x6e\x66\x6f\x2d\x61\x67\x65\x3d\x25\x64\x00"
            "\x43\x65\x6c\x6c\x75\x6c\x61\x72\x2d\x4e\x65\x74\x77\x6f\x72\x6b\x2d\x49\x6e\x66\x6f\x00\x00\xbf";
        static const char uncell[] =
            "\x10\xb5\x04\x46\x0a\x46\x06\x49\x79\x44\x14\xf0\x69\xf9\x20\x46\x00\x22\x04\x49\x79\x44\xbd\xe8\x10\x40\x14\xf0"
            "\x61\xb9\x00\xbf\x31\xfa\x18\x00\x60\x01\x00\x00";
        static const struct { long off; const char *bytes; size_t len; } calls[] = {
            /* An immediate REGISTER takes the place of the retry timer, emulated (emu_timer.py): bl, two helpers. */
            {0x156450, "\xae\xf0\x1a\xfc", 4},
            {0x204c68, "\x10\xb5\xd4\xf8\xc0\x30\x2b\xb1\xe0\x6e\x04\xf1\xc0\x01\x03\x68\x5b\x6a\x98\x47\xbd\xe8\x10\x40\x20\x46\x01\x21\x4b\xf7\x52\xb9\x03\x6f\x1b\x6b\x03\xb1\x70\x47\x49\xf7\x4e\xbc", 44},
            /* The rung marker of an incoming call is never cleared, emulated (emu_rung.py). */
            {0x19dc98, "\x28\x46\xab\xf7\x78\xfc\x10\xb9\x00\x23\x85\xf8\x61\x3a\x0d\xe0", 16},
            {0x1a7b36, "\x20\x46\xa1\xf7\x29\xfd\x10\xb9\x00\x23\x84\xf8\x61\x3a\xd4\xf8\x88\x00\x0e\xe0", 20},
            /* Each thread its own PPS read buffer, emulated (emu_buf.py): branch and helper, new[17 * size], call. */
            {0x111434, "\x14\xe0\x10\xb5\x92\x46\x49\xf7\xde\xeb\x00\xf0\x0f\x00\x01\x30\x00\xfb\x0a\x66\x0a\xf1\xff\x3a\x10\xbd", 26},
            {0x111460, "\x04\xeb\x04\x10\xaf\xf3\x00\x80\xaf\xf3\x00\x80", 12},
            {0x1114f2, "\xff\xf7\xa0\xff", 4},
            /* The speaker is closed while the mic opens, emulated (emu_mic.py): helper, two calls, helper. */
            {0x81b42, "\x26\xe0\x07\xb5\xff\xf7\x79\xfe\x08\xbb\x20\x69\xf0\xb1\x63\x6b\xe3\xb9\x03\x68\x69\x46\x1b\x69\x01\xaa\x98\x47\xe0\x68\x02\xa9\x03\x68\x01\xaa\x1b\x69\x98\x47\x00\x9a\x02\x9b\x9a\x42\x0d\xd1\x23\x68\x20\x46\x9b\x6a\x98\x47\x40\xb9\x23\x68\x20\x46\xdb\x6b\x98\x47\x00\x28\x5d\xd1\x01\x23\x84\xf8\x3c\x30\x00\x20\x0e\xbd", 80},
            {0x81bb8, "\x20\x46\x00\xbf\x00\xf0\x37\xf8", 8},
            {0x81be2, "\xff\xf7\xaf\xff", 4},
            {0x81c2c, "\x11\xe0\x08\xb5\x63\x6b\x13\xb1\x23\x68\xdb\x6a\x98\x47\x23\x68\x20\x46\x1b\x6b\x98\x47\x08\xbd\x23\x68\x20\x46\xdb\x6a\x98\x47\x9f\xe7", 34},
            /* A reliable 183/180 keeps its transaction, so it leaves on the INVITE's connection (emu_reliable.py). */
            {0x236c22, "\x29\xaa", 2}, /* add r2, sp, #0xa4 */
            {0x237524, "\x14\xaa", 2}, /* add r2, sp, #0x50 */
            /* The voice bearer counts for the service of the ims bearer that names it, emulated (emu_voice_bearer.py). */
            {0x304d6a, "\x4a\xe0\x97\xf8\xea\x00\x48\xb1\x45\xb1\x95\xf8\x5a\x00\x01\x28\x04\xd0\x95\xf8\xfd\x00\x08\xb1\x00\xf0\x18\xbe\x0b\xf1\x01\x0b\x3c\xe0", 34},
            {0x304d96, "\x95\xf8\xfc\x80", 4},
            {0x304e02, "\xff\xf7\xb3\xbf", 4},
            {0x305920, "\x00\xf0\x10\xf8", 4},
            {0x305942, "\x12\xe0\x10\xb5\xdf\xf8\xf4\x16\x17\xaa\x1a\xa8\x79\x44\x55\xf5\xd8\xe9\x10\xb9\x17\x9b\x84\xf8\xfd\x30\xdf\xf8\xd4\x16\x10\xbd", 32},
            {0x3059b4, "\x11\xe0\x00\x21\xfe\xf7\x9f\xff\x38\xb1\x90\xf8\x5a\x10\x01\x29\x03\xd1\x90\xf8\xfc\x00\xff\xf7\xc9\xb9\xff\xf7\xda\xb9", 30},
            {0x30603c, "\x1e\x6d", 2},
            {0x3062b0, "\x2b\xe0\x70\xb5\x04\x46\x0d\x46\x01\xf0\x34\xfd\xc0\xb9\x20\x46\x00\x21\xfe\xf7\x1a\xfb\x98\xb1\x90\xf8\x5a\x10\x01\x29\x0f\xd1\xdf\xf8\xbc\x36\x7b\x44\x18\x68\x50\xb1\x90\xf8\xfd\x10\xa1\x42\x01\xd0\x00\x68\xf8\xe7\x90\xf8\xfc\x00\x29\x46\x01\xf0\x1a\xfd\x70\xbd", 66},
            {0x306758, "\xff\xf7\xab\xfd", 4},
            {0x306990, "\x58\x4b\x18\x00", 4},
            {0x3cc670, "\x52\x45\x4c\x41\x54\x45\x44\x5f\x42\x45\x41\x52\x45\x52\x5f\x49\x44\x00", 18},
            /* A dropped tunnel's retry takes LTE's new address, emulated (emu_retry.py): helper, bl, 5000 ms. */
            {0x315448, "\x07\xb5\x04\xf1\x5c\x00\xfd\xf7\x01\xfe\x08\xb1\x00\x20\x0e\xbd\xbd\xe8\x07\x40\xf8\xf7\x3a\xb9", 24},
            {0x3155e8, "\xff\xf7\x2e\xff", 4},
            {0x313832, "\x41\xf2\x88\x37", 4},
            /* A refused renewal logs in again, emulated (emu_renew.py): b.w, helper. */
            {0x155924, "\x7a\xf2\x40\xbc", 4},
            {0x3d01a8,
             "\x40\xf2\x91\x13\x99\x45\x16\xd1\xe3\x6d\xb3\xf5\x80\x7f\x12\xd1\xd4\xf8\xb0\x00\x38\xb1\x03\x68"
             "\x1b\x6f\x98\x47\x00\x21\x08\xa2\x03\x68\x1b\x6a\x98\x47\x07\x4b\x7b\x44\x01\x20\x18\x70\x00\x23"
             "\x0c\x93\x04\x23\x00\xe0\x05\x23\x0d\x93\x41\x25\x85\xf5\xa1\xbb\x73\x69\x70\x00\x24\x2e\x0d\x00", 72},
            /* 2.51-122: the retry's fresh UAS port and netmon's routing pass under its lock (emu_lock.py). */
            {0x1f9f2e, "\xfe\xf6\xb3\xfe", 4}, /* bl 0xf8c98 */
            {0xf8b70, "\x00\xf0\xcd\x80", 4}, /* beq.w 0xf8d0e: no route delete */
            {0xf8c78,
             "\x70\xb5\x04\x46\x0a\x48\x78\x44\x62\xf7\x6e\xe9\x05\x46\x20\x46\xff\xf7\x05\xff\x1d\xb9\x07\x48"
             "\x78\x44\x61\xf7\x28\xee\x70\xbd\x05\x4a\x7a\x44\x01\x21\x00\x23\x13\x70\x17\xf1\x33\xbb\x00\xbf"
             "\x86\x02\x39\x00\x74\x02\x39\x00\x5a\xa3\x3a\x00", 60},
            {0x45dd2c, "\x79\x8c\x0f\x00", 4}, /* vtable slots: the wrapper, Thumb */
            {0x45dd74, "\x79\x8c\x0f\x00", 4},
            /* Weak LTE: the fallback timer survives 100 Trying, emulated (emu_weak.py). */
            {0xd574a,
             "\x40\xf0\x0d\x80", 4},
            {0xd5766,
             "\x30\xe0\x94\xf8\xb8\x35\x13\xb9\x20\x46\xdd\xf7\x8a\xf8\x6e\xe0\x10\xb5\xa0\xb0\x11\x48\x78\x44"
             "\x00\x21\x85\xf7\xfe\xec\x04\x1e\x15\xdb\x69\x46\x7f\x22\x86\xf7\x24\xea\x20\xea\xe0\x70\x00\x23"
             "\x68\x44\x03\x70\x20\x46\x86\xf7\x9e\xec\x08\x49\x79\x44\x68\x46\x86\xf7\x10\xec\x20\xb1\x80\x79"
             "\x30\x38\x01\x28\x02\xd9\x00\x20\x20\xb0\x10\xbd\x01\x20\xfb\xe7\x00\xbf\xc9\xa9\x2f\x00\xe9\xa9"
             "\x2f\x00", 98},
            {0xd5fd0,
             "\xbc\xf2\x1c\xfe", 4},
            {0x392c0c,
             "\x10\xb5\x04\x46\xd0\xf8\xf0\x31\x9b\x07\x02\xd4\x42\xf5\xad\xfd\x20\xb9\x20\x46\xbd\xe8\x10\x40"
             "\x1f\xf5\x30\xbe\x10\xbd", 30},
            {0x3d0149, "/pps/services/cellular/radioctrl/status_cell_public?f=signal_strength\0bars\":", 77},
            {0x204bc4, cell, 164},
            {0x204ad8, uncell, 40},
            {0x212be0, "\xf1\xf7\x7a\xbf", 4}, /* b.w 0x204ad8 */
            /* P-CSCF replaced while registering, emulated (emu_proxy.py). */
            {0x204b7c,
             "\xe9\xb5\xe3\x6d\x64\x2b\x1b\xd1\xa5\x6e\xcd\xb1\xae\x68\xbe\xb1\xb6\x6d\xae\xb1\xb6\xf8\x74\x30"
             "\x93\xb1\x28\x46\x1a\xf0\x54\xf9\x38\xf0\x5d\xf8\x07\x46\x52\xf7\x51\xfa\x48\xb1\x39\x46\x06\xf1"
             "\x60\x00\x7f\xf7\x89\xfd\x18\xb9\x20\x46\x01\x21\x00\xf0\x56\xf8\xbd\xe8\xe9\x40\x52\xf7\x67\xba", 72},
            {0x15663c, "\xae\xf0\x9e\xfa", 4}, /* bl 0x204b7c */
            /* No wait for a voice bearer on Wi-Fi, emulated (emu_qos.py). */
            {0x204b5c,
             "\xbb\xf1\x00\x0f\x07\xd0\xe3\x69\x1b\xb1\xd3\xf8\xf0\x31\x9b\x07\x01\xd4\xea\xf6\xb7\xbb\x4f\xf0\x00\x0b\xea\xf6\xc4\xbc\x00\xbf", 32},
            {0xef2d8, "\x15\xf1\x40\xbc", 4}, /* b.w 0x204b5c */
            {0x224bf0, "\xdf\xf7\xe8\xbf", 4}, /* b.w 0x204bc4 */
            {0x204a14, once, 196},
            {0x15677e, "\xae\xf0\x4b\xf9", 4}, /* bl 0x204a18 */
            {0x3153fc, addr1, 76},
            {0x315462, addr2, 60},
            {0x2104f4, "\x04\xf1\x82\xff", 4}, /* bl 0x3153fc */
            {0x392b90, closed, 124},
            {0x461eb4, "\x91\x2b\x39\x00", 4}, /* the vtable slot: 0x392b90, Thumb */
            {0x3153c8, helpers, 52},
            {0xf9262, "\x1c\xf2\xb1\xf8", 4}, /* bl 0x3153c8 */
            {0xf3442, "\x21\xf2\xcf\xff", 4}, /* bl 0x3153e4 */
        };
        unsigned char code[256];
        f = fopen("build/ims_rrm_patched", "rb");
        assert(f);
        for (size_t i = 0; i < sizeof(calls) / sizeof(calls[0]); i++)
            assert(fseek(f, calls[i].off, SEEK_SET) == 0 && fread(code, 1, calls[i].len, f) == calls[i].len &&
                   memcmp(code, calls[i].bytes, calls[i].len) == 0);
        fclose(f);
    }

    /* Already patched: reported, dst left alone */
    assert(ims_patch_file("build/ims_rrm_patched", "build/ims_rrm_again") == 0);
    assert(access("build/ims_rrm_again", F_OK) != 0);

    /* A reinstall copied the file onto itself: src and dst are the same file, one site is stock */
    patched = slurp("build/ims_rrm_patched", &len);
    assert(len == IMS_RRM_SIZE);
    self = malloc(len);
    memcpy(self, patched, len);
    memcpy(self + patches[1].off, patches[1].from, patches[1].len);
    spit("build/ims_rrm_self", self, len);
    assert(ims_patch_file("build/ims_rrm_self", "build/ims_rrm_self") == 1);
    free(self);
    self = slurp("build/ims_rrm_self", &len);
    assert(len == IMS_RRM_SIZE && memcmp(self, patched, len) == 0);
    free(self);

    /* Another addon's patch elsewhere in the file survives ours */
    stock = slurp(REAL_BINARY, &len);
    other = malloc(len);
    memcpy(other, stock, len);
    other[0x1000] ^= 0xff;
    spit("build/ims_rrm_other", other, len);
    assert(ims_patch_file("build/ims_rrm_other", "build/ims_rrm_stacked") == 1);
    free(other);
    other = slurp("build/ims_rrm_stacked", &len);
    assert(len == IMS_RRM_SIZE && other[0x1000] == (unsigned char)(stock[0x1000] ^ 0xff));
    for (size_t i = 0; i < COUNT; i++)
        assert(memcmp(other + patches[i].off, patch_wanted(&patches[i]) ? patches[i].to : patches[i].from,
                      patches[i].len) == 0);
    free(other);
    free(stock);
    free(patched);

    /* Wi-Fi calling off: its sites keep the stock bytes, so a VoLTE-only phone runs none of them. */
    g_wifi_calling = 0;
    assert(ims_patch_file(REAL_BINARY, "build/ims_rrm_nowifi") == 1);
    stock = slurp(REAL_BINARY, &len);
    other = slurp("build/ims_rrm_nowifi", &len);
    assert(len == IMS_RRM_SIZE);
    for (size_t i = 0; i < COUNT; i++)
        if (patches[i].use == PATCH_WIFI)
            assert(memcmp(other + patches[i].off, stock + patches[i].off, patches[i].len) == 0);
    free(other);
    free(stock);
    g_wifi_calling = 1;

    /* A 55-character User-Agent fills the stock format's slot up to its NUL; "BlackBerry---" after it stays. */
    stock = slurp(REAL_BINARY, &len);
    assert(memcmp(stock + UA_SLOT, ua_stock, UA_SLOT_LEN) == 0);
    snprintf(g_ims_ua, sizeof(g_ims_ua), "%s", UA_55);
    assert(ims_patch_file(REAL_BINARY, "build/ims_rrm_ua") == 1);
    other = slurp("build/ims_rrm_ua", &len);
    assert(len == IMS_RRM_SIZE && slot_holds(other, UA_55));
    assert(memcmp(other + 0xc3804, "\xc5\x6a\x29\x00", 4) == 0);
    assert(memcmp(other + 0x359ccb, "BlackBerry---", 13) == 0);
    g_ims_ua[0] = '\0';
    free(other);
    free(stock);

    /* Not the known build, or a copy a reinstall emptied */
    assert(ims_patch_file("build/test_ims_patch", "build/ims_rrm_bad") == -1);
    assert(access("build/ims_rrm_bad", F_OK) != 0);
    assert(access("build/ims_rrm_bad.tmp", F_OK) != 0);
    spit("build/ims_rrm_empty", (const unsigned char *)"", 0);
    assert(ims_patch_file("build/ims_rrm_empty", "build/ims_rrm_bad") == -1);
    assert(access("build/ims_rrm_bad", F_OK) != 0);
}

static void check_home_toggle(void)
{
    unsigned char *buf = calloc(1, SIZE);

    assert(buf);
    for (size_t i = 0; i < COUNT; i++)
        put(buf, i, 0);

    /* A copy patched by 2.34-2.37: the retired sites go back to stock even with the mode on. */
    for (size_t i = 0; i < COUNT; i++)
        put(buf, i, patches[i].use != PATCH_HOME);

    /* Off: every switched site and the retired ones are stock, the always-on patches stay. */
    g_ims_patch_home_domain = 0;
    g_ims_patch_rtcp_bw = 0;
    g_ims_patch_pani = 0;
    g_ims_ua[0] = '\0';
    g_wifi_calling = 0;
    assert(ims_patch_buffer(buf, SIZE) == 1);
    for (size_t i = 0; i < COUNT; i++)
        assert(memcmp(buf + patches[i].off,
                      patches[i].use == PATCH_ALWAYS ? patches[i].to : patches[i].from, patches[i].len) == 0);

    /* Already in the off state: stable. */
    assert(ims_patch_buffer(buf, SIZE) == 0);

    g_ims_patch_home_domain = 1;
    g_ims_patch_rtcp_bw = 1;
    g_ims_patch_pani = 1;
    snprintf(g_ims_ua, sizeof(g_ims_ua), "%s", SAMSUNG_UA);
    g_wifi_calling = 1;
    assert(ims_patch_buffer(buf, SIZE) == 1);
    for (size_t i = 0; i < COUNT; i++)
        assert(memcmp(buf + patches[i].off,
                      patches[i].use == PATCH_RETIRED ? patches[i].from : patches[i].to, patches[i].len) == 0);
    assert(memcmp(buf + 0x8d176, "\x02\x0e", 2) == 0);
    assert(memcmp(buf + 0x1d9c1c, "\xef\x15", 2) == 0);
    assert(memcmp(buf + 0x1d9b16, "\x00\xbf", 2) == 0);

    free(buf);
}

/* Every Wi-Fi calling site follows the Wi-Fi calling switch and nothing else. */
static void check_wifi_toggle(void)
{
    unsigned char *buf = calloc(1, SIZE);

    assert(buf);
    for (size_t i = 0; i < COUNT; i++)
        put(buf, i, 0);

    g_ims_patch_home_domain = 0;
    g_ims_patch_rtcp_bw = 0;
    g_ims_patch_pani = 0;
    g_ims_ua[0] = '\0';
    g_wifi_calling = 1;
    assert(ims_patch_buffer(buf, SIZE) == 1);
    assert(memcmp(buf + 0x1fc032, "\x00\xbf", 2) == 0);
    assert(memcmp(buf + 0xf2ed4, "\x33\x43", 2) == 0);
    assert(memcmp(buf + 0x1d9b16, "\x55\xdd", 2) == 0);
    assert(ims_patch_buffer(buf, SIZE) == 0);
    for (size_t i = 0; i < COUNT; i++)
        if (patches[i].use == PATCH_WIFI)
            assert(memcmp(buf + patches[i].off, patches[i].to, patches[i].len) == 0);

    g_wifi_calling = 0;
    assert(ims_patch_buffer(buf, SIZE) == 1);
    assert(memcmp(buf + 0x1fc032, "\x53\xd1", 2) == 0);
    assert(memcmp(buf + 0xf2ed4, "\xb3\x42", 2) == 0);
    assert(memcmp(buf + 0x1f9a30, "\x0a\xe0", 2) == 0); /* Register: records a failed send's branch either way */
    assert(memcmp(buf + 0x25692a, "\x5f\xd5", 2) == 0); /* getLocalAddress: stock */
    for (size_t i = 0; i < COUNT; i++)
        if (patches[i].use == PATCH_WIFI)
            assert(memcmp(buf + patches[i].off, patches[i].from, patches[i].len) == 0);
    assert(memcmp(buf + 0x24c6d8, "\x01\x21", 2) == 0);
    assert(memcmp(buf + 0x1afb14, "\x00\x21", 2) == 0);

    free(buf);
}

/* The per-carrier test patches switch on their own, and off again. */
static void check_register_tests(void)
{
    unsigned char *buf = calloc(1, SIZE);

    assert(buf);
    for (size_t i = 0; i < COUNT; i++)
        put(buf, i, 0);
    memcpy(buf + UA_SLOT, ua_stock, sizeof(ua_stock));
    buf[UA_SLOT + UA_SLOT_LEN] = 0x42; /* the byte after the slot, "B" of "BlackBerry---" in the real file */

    /* The Samsung User-Agent: its text, then zeros through all 56 bytes. */
    snprintf(g_ims_ua, sizeof(g_ims_ua), "%s", SAMSUNG_UA);
    assert(strlen(SAMSUNG_UA) == 42);
    assert(ims_patch_buffer(buf, SIZE) == 1);
    assert(slot_holds(buf, SAMSUNG_UA));
    assert(memcmp(buf + 0xc3804, "\xc5\x6a\x29\x00", 4) == 0);
    assert(memcmp(buf + 0x359cd9, "IM-client/OMA1.0", 16) == 0);
    assert(ims_patch_buffer(buf, SIZE) == 0);

    /* A shorter one leaves nothing of the longer one. */
    snprintf(g_ims_ua, sizeof(g_ims_ua), "%s", "Rogers Pixel 4 QQ3A.200805.001");
    assert(ims_patch_buffer(buf, SIZE) == 1);
    assert(slot_holds(buf, "Rogers Pixel 4 QQ3A.200805.001"));
    assert(memcmp(buf + 0xc3804, "\xc5\x6a\x29\x00", 4) == 0);

    /* 55 characters fill the slot up to its NUL; the next byte is never touched. */
    snprintf(g_ims_ua, sizeof(g_ims_ua), "%s", UA_55);
    assert(strlen(UA_55) == IMS_UA_MAX);
    assert(ims_patch_buffer(buf, SIZE) == 1);
    assert(slot_holds(buf, UA_55));
    assert(buf[UA_SLOT + UA_SLOT_LEN] == 0x42);

    /* No User-Agent: the stock format and literal again, whatever the slot held. */
    g_ims_ua[0] = '\0';
    g_ims_patch_pani = 1;
    assert(ims_patch_buffer(buf, SIZE) == 1);
    assert(memcmp(buf + 0x359cd9, "IM-client/OMA1.0", 16) == 0);
    assert(memcmp(buf + UA_SLOT, "%s %s %d VZW: User-Agent: modelNumber(%s) OsVersion(%s)", 56) == 0);
    assert(memcmp(buf + 0xc3804, "\x0b\x6b\x29\x00", 4) == 0);
    assert(memcmp(buf + 0xb8d0e, "\x00\x21", 2) == 0);
    assert(buf[UA_SLOT + UA_SLOT_LEN] == 0x42);

    g_ims_patch_pani = 0;
    assert(ims_patch_buffer(buf, SIZE) == 1);
    assert(memcmp(buf + 0xb8d0e, "\x01\x21", 2) == 0);
    assert(ims_patch_buffer(buf, SIZE) == 0);

    /* Too short for the slot: nothing is written. */
    snprintf(g_ims_ua, sizeof(g_ims_ua), "%s", SAMSUNG_UA);
    assert(ims_patch_buffer(buf, UA_SLOT + UA_SLOT_LEN - 1) == -1);
    assert(memcmp(buf + 0xc3804, "\x0b\x6b\x29\x00", 4) == 0);
    g_ims_ua[0] = '\0';

    free(buf);
}

static void check_rtcp_toggle(void)
{
    unsigned char *buf = calloc(1, SIZE);

    assert(buf);
    for (size_t i = 0; i < COUNT; i++)
        put(buf, i, 0);

    g_ims_patch_home_domain = 0;
    g_ims_patch_rtcp_bw = 1;
    assert(ims_patch_buffer(buf, SIZE) == 1);
    assert(memcmp(buf + 0x1d9c1c, "\xef\x15", 2) == 0);
    assert(memcmp(buf + 0x1d9b16, "\x00\xbf", 2) == 0);

    g_ims_patch_rtcp_bw = 0;
    assert(ims_patch_buffer(buf, SIZE) == 1);
    assert(memcmp(buf + 0x1d9c1c, "\xe7\x15", 2) == 0);
    assert(memcmp(buf + 0x1d9b16, "\x55\xdd", 2) == 0);
    assert(memcmp(buf + 0x24c6d8, "\x01\x21", 2) == 0);
    assert(memcmp(buf + 0x1afb14, "\x00\x21", 2) == 0);

    free(buf);
}

/* The vpn_pps patch on the real binary, when it is around. */
static void check_vpn_pps(void)
{
    const char *path = "re/passport/vpn_pps";
    if (access(path, R_OK) != 0)
    {
        printf("skipped vpn_pps\n");
        return;
    }
    unsigned char *buf = platform_patch_read(path, VPN_PPS_SIZE);
    assert(buf);
    size_t n = sizeof(vpn_pps_patches) / sizeof(vpn_pps_patches[0]);
    assert(platform_patch_apply(vpn_pps_patches, n, buf, VPN_PPS_SIZE, 0) == 1);
    assert(memcmp(buf + 0x3bd72, "\x38\xb9", 2) == 0); /* cbnz r0 */
    assert(memcmp(buf + 0x414ba, "\x10\xe0", 2) == 0); /* b: no "rtprio":"none" */
    assert(platform_patch_apply(vpn_pps_patches, n, buf, VPN_PPS_SIZE, 0) == 0);
    free(buf);
}

/* The epdg adapter patches on the real library, when it is around (re/ is not in git). */
static void check_epdg_adapter(void)
{
    const char *path = "re/passport/libvpn_adapter_epdg.so";
    if (access(path, R_OK) != 0)
    {
        printf("skipped epdg adapter\n");
        return;
    }
    unsigned char *buf = platform_patch_read(path, EPDG_ADAPTER_SIZE);
    size_t n = sizeof(epdg_adapter_patches) / sizeof(epdg_adapter_patches[0]);
    assert(buf);
    assert(platform_patch_apply(epdg_adapter_patches, n, buf, EPDG_ADAPTER_SIZE, 1u << PATCH_EPDG_PCSCF6) == 1);
    assert(memcmp(buf + 0x33fa, "\x79\x44\x61\x62", 4) == 0); /* add r1, pc kept; list at +0x24 */
    assert(memcmp(buf + 0x9a58, "\xdd\xf8\x28\x80", 4) == 0);
    assert(strcmp((char *)buf + 0xc279, "set sendnocertreqflag 1") == 0);
    assert(memcmp(buf + 0x477a, "\x05\xf1\x20\x00\x06\xf0\x15\xf9\x00\xbf", 10) == 0); /* bl 0xa9ac */
    assert(memcmp(buf + 0xa9ac, "\x04\x23\x07\x93\x2b\x1d\x08\x93\x70\x47", 10) == 0);
    assert(strcmp((char *)buf + 0xad9c, "vpn_request\nvpn_retrieveAKAChallenge") == 0);
    assert(strcmp((char *)buf + 0xaede, "vpn_response\nvpn_assignAKAResponse") == 0);
    assert(*(unsigned *)(buf + 0x4044) + 0x3e86 == 0xad9c); /* add r?, pc at 0x3e82 */
    assert(*(unsigned *)(buf + 0x42e8) + 0x41b8 == 0xaede); /* add r?, pc at 0x41b4 */
    for (int i = 0; i < 44; i++) /* no vpn_pps code past its "no error" (27) */
        assert(*(unsigned *)(buf + 0xb448 + i * 8 + 4) <= 27);
    assert(strcmp((char *)buf + 0xa97d, "/var/etc/netsecure/.vpn_pps_epdg_event.sock") == 0);
    assert(*(unsigned *)(buf + 0x38d0) + 0x13800 == 0x10000 + 0xa97d);
    assert(strcmp((char *)buf + 0xa949, "/var/etc/netsecure") == 0 && strcmp((char *)buf + 0xa95c, "/.iked.sock") == 0);
    /* the literals resolve to them: lit + 0x1394a and lit + 0x13974, image base 0x10000 */
    assert(*(unsigned *)(buf + 0x3ac4) + 0x1394a == 0x10000 + 0xa949);
    assert(*(unsigned *)(buf + 0x3acc) + 0x13974 == 0x10000 + 0xa95c);
    /* gwidtype's default is the empty string after "ipv4" (add r3,pc at 0x8238) */
    assert(memcmp(buf + 0x8f7a, "\x00\x28\x7f\xf4\x54\xa9", 6) == 0);
    assert(*(uint32_t *)(buf + 0x8a20) + 0x823c == 0xbc91 && buf[0xbc91] == 0 && memcmp(buf + 0xbc8d, "ipv4", 4) == 0);
    /* private_ipv6_override: prefix up to /128 accepted, as for the request */
    assert(memcmp(buf + 0x6be8, "\x80\x28\x88\xbf\x16\x24", 6) == 0);
    /* a missing iked no longer sends the load down the launch path */
    assert(memcmp(buf + 0x369a, "\x00\x28\x00\xbf\x80\x4b", 6) == 0);
    /* "set pcscf6 none" even with private_ipv6_request, and never pcscf4 (both branches are nops before the add r3,pc) */
    assert(memcmp(buf + 0x8798, "\x04\x99\x00\xbf", 4) == 0);
    assert(memcmp(buf + 0x87a0, "\xb9\xf1\x00\x0f\x00\xbf\xd3\x4b", 8) == 0);
    /* dpddelay defaults to 240 s when the profile has none: cbz r0; movs r3, #240; str r3, [sp, #60] */
    assert(memcmp(buf + 0x8e28, "\x08\xb1\xf0\x23\x0f\x93", 6) == 0);
    assert(memcmp(buf + 0x874a, "\x9d\xf8\x47\x90", 4) == 0); /* ipv6flag still read from the profile */
    assert(platform_patch_apply(epdg_adapter_patches, n, buf, EPDG_ADAPTER_SIZE, 1u << PATCH_EPDG_PCSCF6) == 0);
    /* a network marked "ipv4": r9 = 0, so no "set ipv6flag 1", and the stock branch picks pcscf4 */
    assert(platform_patch_apply(epdg_adapter_patches, n, buf, EPDG_ADAPTER_SIZE, 1u << PATCH_EPDG_IPV4) == 1);
    assert(memcmp(buf + 0x874a, "\x4f\xf0\x00\x09\xb9\xf1\x00\x0f\x14\xd0", 10) == 0); /* mov.w r9,#0; cmp; beq */
    assert(memcmp(buf + 0x87a0, "\xb9\xf1\x00\x0f\x02\xd0", 6) == 0);
    assert(memcmp(buf + 0x8798, "\x04\x99\x00\xbf", 4) == 0); /* still asks on a handover */
    assert(platform_patch_apply(epdg_adapter_patches, n, buf, EPDG_ADAPTER_SIZE, 1u << PATCH_EPDG_PCSCF6) == 1);
    assert(memcmp(buf + 0x874a, "\x9d\xf8\x47\x90", 4) == 0 && memcmp(buf + 0x87a4, "\x00\xbf", 2) == 0);
    free(buf);
}

/* The iked patches on the real binary, when it is around. */
static void check_iked(void)
{
    const char *path = "re/passport/iked";
    if (access(path, R_OK) != 0)
    {
        printf("skipped iked\n");
        return;
    }
    unsigned char *buf = platform_patch_read(path, IKED_SIZE);
    size_t n = sizeof(iked_patches) / sizeof(iked_patches[0]);
    assert(buf);
    assert(platform_patch_apply(iked_patches, n, buf, IKED_SIZE, 0) == 1);
    /* movw rN,#21 / #20 at the request, formatter and publisher sites */
    assert(memcmp(buf + 0x1624e, "\x40\xf2\x15\x02", 4) == 0 && memcmp(buf + 0x162a0, "\x40\xf2\x14\x02", 4) == 0);
    assert(memcmp(buf + 0x2a04a, "\x40\xf2\x14\x03", 4) == 0 && memcmp(buf + 0x2a05c, "\x40\xf2\x15\x03", 4) == 0);
    assert(memcmp(buf + 0x2d636, "\x40\xf2\x15\x02", 4) == 0 && memcmp(buf + 0x2d6a0, "\x40\xf2\x14\x02", 4) == 0);
    /* each publisher site is followed by its bl to the formatter */
    assert(memcmp(buf + 0x2d63a, "\xfc\xf7\x6d\xfd", 4) == 0 && memcmp(buf + 0x2d6a4, "\xfc\xf7\x38\xfd", 4) == 0);
    /* private-range checks: cmp.w r3,#0x4000 then nop */
    assert(memcmp(buf + 0x33d0e, "\xb3\xf5\x80\x4f\x00\xbf", 6) == 0);
    assert(memcmp(buf + 0x2ed30, "\xb3\xf5\x80\x4f\x00\xbf", 6) == 0);
    /* list add: cmp.w r3,#0x4000 then four nops, the type in r7 kept */
    assert(memcmp(buf + 0x42834, "\xb3\xf5\x80\x4f\x00\xbf\x00\xbf\x00\xbf\x00\xbf", 12) == 0);
    /* CP encoder: cmp r2,r1 (r1 = 0x3fff) then nop instead of bhi */
    assert(memcmp(buf + 0x44330, "\x43\xf6\xff\x71\x8a\x42\x00\xbf", 8) == 0);
    assert(memcmp(buf + 0x2a0a4, "\xf0\x20\x10\x2b", 4) == 0); /* movs r0,#240; cmp r3,#16 */
    assert(strcmp((char *)buf + 0xa716a, "%s") == 0);
    /* override only within the same /64: each site calls the helper at 0xa7668 with the address bytes */
    assert(memcmp(buf + 0x146ac, "\x61\x68\xa5\xa8\x01\xf5\x23\x71\x92\xf0\xd8\xff\xa4\xa8", 14) == 0);
    assert(memcmp(buf + 0x2d318, "\x61\x68\x85\xa8\x01\xf5\x23\x71\x7a\xf0\xa2\xf9\x84\xa8", 14) == 0);
    assert(memcmp(buf + 0x2a944, "\x69\x68\x08\xf1\x08\x00\x10\x22\x01\xf5\x23\x71\x7c\xf0\x8a\xfe", 16) == 0);
    assert(memcmp(buf + 0xa7668, "\x02\x68\x43\x68\xd1\xf8\x00\xc0\x62\x45\x04\xbf\xd1\xf8\x04\xc0"
                                 "\x63\x45\x18\xbf\x70\x47\x10\x22\x66\xf7\x54\xbb", 28) == 0);
    /* the shortened log strings end before the helper, with the arguments of the stock ones */
    assert(strcmp((char *)buf + 0x9e9f5, "ASP [%08X] - gateway assigned [%s]") == 0);
    assert(strcmp((char *)buf + 0xa7645, "ASP [%08X] - gateway [%s] out %s") == 0);
    assert(0xa7645 + strlen((char *)buf + 0xa7645) < 0xa7668);
    assert(strcmp((char *)buf + 0xa7688, "ASP [%08X] - gateway [%s] in %s") == 0);
    assert(platform_patch_apply(iked_patches, n, buf, IKED_SIZE, 0) == 0);
    /* data/iked-verbose: toolkit log mask "all" (movs r3,#0xff, then str.w r3,[r5,#1640]) and a 32-page slog2 buffer
       (movs r3,#32; str r3,[r4,#16]; blx slog2_register); stock without it, and stock again once it is gone */
    assert(memcmp(buf + 0x18dc2, "\x00\x23", 2) == 0 && memcmp(buf + 0x1eb54, "\x08\x23", 2) == 0);
    assert(platform_patch_apply(iked_patches, n, buf, IKED_SIZE, 1u << PATCH_IKED_VERBOSE) == 1);
    assert(memcmp(buf + 0x18dc2, "\xff\x23\x05\xf5\xce\x60\xc5\xf8\x68\x36", 10) == 0);
    assert(memcmp(buf + 0x1eb54, "\x20\x23\x23\x61\xef\xf7\x1a\xec", 8) == 0);
    assert(platform_patch_apply(iked_patches, n, buf, IKED_SIZE, 1u << PATCH_IKED_VERBOSE) == 0);
    assert(platform_patch_apply(iked_patches, n, buf, IKED_SIZE, 0) == 1);
    assert(memcmp(buf + 0x18dc2, "\x00\x23", 2) == 0 && memcmp(buf + 0x1eb54, "\x08\x23", 2) == 0);
    /* data/epdg-networks "imei": bl 0x9c57c at the EAP length call, the code over the EAP-FAST format string, whose
       first byte becomes NUL, and the notify data left zero here (filled in at run time); stock again without the bit */
    assert(platform_patch_apply(iked_patches, n, buf, IKED_SIZE, 1u << PATCH_IKED_IMEI) == 1);
    assert(memcmp(buf + 0x4043c, "\x5c\xf0\x9e\xf8", 4) == 0 && buf[0x9c57b] == 0 && buf[0x9c57c] == 0xf0);
    assert(memcmp(buf + 0x9c5bc, "\0\0\0\0\0\0\0\0\0\0\0", 11) == 0);
    assert(memcmp(buf + 0x18dc2, "\x00\x23", 2) == 0); /* the verbose sites stay as they were */
    assert(platform_patch_apply(iked_patches, n, buf, IKED_SIZE, 1u << PATCH_IKED_IMEI) == 0);
    assert(platform_patch_apply(iked_patches, n, buf, IKED_SIZE, 0) == 1);
    assert(memcmp(buf + 0x4043c, "\xfc\xf7\x51\xfb", 4) == 0 && memcmp(buf + 0x9c57b, "* tlv_type (Resu", 16) == 0);
    assert(memcmp(buf + 0x9c5bc, "C=11,Crypto", 11) == 0);
    free(buf);
}

int main(void)
{
    check_buffer();
    check_home_toggle();
    check_rtcp_toggle();
    check_register_tests();
    check_wifi_toggle();
    check_real_binary();
    check_epdg_adapter();
    check_iked();
    check_vpn_pps();
    printf("test_ims_patch: OK\n");
    return 0;
}
