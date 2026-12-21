/* Characterization test for the file-handling half of src/ims_patch.c: ims_patch_file(),
 * ims_patch_rrm_binary(), wifi_patches_link_epdg_adapter() and wifi_patches_vpn_pps_binary(), and the
 * data/iked-verbose switch and the IMEI patch (data/epdg-networks "imei") of wifi_patches_iked_binary().
 *
 * It pins today's behaviour so the file can be split without changing it: the bytes of every file
 * written, the unlinks, the links made, the pathtrust argv, the log lines and the returned paths.
 * The patch tables themselves are pinned by test_ims_patch.c.
 *
 * The code reads and writes fixed absolute paths (/radio/bin/ims_rrm, /base/usr/..., g_init_path).
 * open/rename/unlink are redirected into a temp directory by prefixing the path; unlink, links and
 * spawns are recorded as events. Each scenario runs in a forked child (ims_patch_rrm_binary keeps a
 * static path buffer).
 *
 * Build and run (from the repo root):
 *   cc -std=gnu99 -Wall -Wno-unused-function -Isrc -Itests/qnx tests/test_patched_binaries.c -o build/test_patched_binaries && ./build/test_patched_binaries
 */
#include "check_fake.h"

/* ---- The fake world ---- */
static char g_root[300]; /* every path the code uses is prefixed with this */
int g_wifi_calling;             /* off: the Wi-Fi-only ims_rrm site stays stock, as in the pinned bytes */
static int g_fail_open_tmp;      /* open() of a ".tmp" for writing fails */
static int g_fail_write;         /* 1: write() fails, 2: writes half, then nothing */
static int g_fail_rename;
static int g_trust_rc;           /* pathtrust's exit code */
static int g_symlink_rc;         /* 0, or -1 with errno g_symlink_errno */
static int g_symlink_errno;
static const char *g_immutable;  /* unlink() of this path fails and keeps the file (rcfs) */
static const char *g_behind_path; /* after unlink() of this path, g_behind_src shows through */
static const char *g_behind_src;

static const char *mapped(const char *path)
{
    static char buf[4][1200];
    static int k;
    char *b = buf[k++ & 3];
    snprintf(b, sizeof(buf[0]), "%s%s", g_root, path);
    return b;
}

static int ends_with(const char *s, const char *suffix)
{
    size_t a = strlen(s), b = strlen(suffix);
    return a >= b && strcmp(s + a - b, suffix) == 0;
}

static void copy_file(const char *from, const char *to)
{
    FILE *in = fopen(from, "rb"), *out = fopen(to, "wb");
    char chunk[65536];
    size_t n;
    if (!in || !out)
        _exit(2);
    while ((n = fread(chunk, 1, sizeof(chunk), in)) > 0)
        fwrite(chunk, 1, n, out);
    fclose(in);
    fclose(out);
}

static int fake_open(const char *path, int flags, ...)
{
    mode_t mode = 0;
    if (flags & O_CREAT)
    {
        va_list ap;
        va_start(ap, flags);
        mode = va_arg(ap, int);
        va_end(ap);
    }
    if ((flags & O_WRONLY) && g_fail_open_tmp && ends_with(path, ".tmp"))
    {
        errno = EACCES;
        return -1;
    }
    return open(mapped(path), flags, mode);
}

static ssize_t fake_write(int fd, const void *buf, size_t len)
{
    static int half_done;
    if (g_fail_write == 1)
    {
        errno = ENOSPC;
        return -1;
    }
    if (g_fail_write == 2)
    {
        if (half_done)
            return 0;
        half_done = 1;
        len /= 2;
    }
    return write(fd, buf, len);
}

static int fake_rename(const char *from, const char *to)
{
    if (g_fail_rename)
    {
        errno = EIO;
        return -1;
    }
    return rename(mapped(from), mapped(to));
}

static int fake_unlink(const char *path)
{
    int tmp = ends_with(path, ".tmp");
    int rc;

    if (!tmp)
        ev("unlink %s", path);
    if (g_immutable && strcmp(path, g_immutable) == 0)
    {
        errno = EROFS;
        return -1;
    }
    rc = unlink(mapped(path));
    if (rc == 0 && g_behind_path && strcmp(path, g_behind_path) == 0)
    {
        copy_file(mapped(g_behind_src), mapped(path));
        g_immutable = g_behind_path; /* what shows through is the real file on the rcfs */
    }
    return rc;
}

/* The iked copy that holds the IMEI is restricted: recorded, and chown (which needs root) not done. */
static int fake_chown(const char *path, uid_t uid, gid_t gid)
{
    ev("chown %s %d:%d", path, (int)uid, (int)gid);
    return 0;
}

static int fake_chmod(const char *path, mode_t mode)
{
    ev("chmod %s %o", path, (unsigned)mode);
    return chmod(mapped(path), mode);
}

static mode_t fake_umask(mode_t mask)
{
    ev("umask %03o", (unsigned)mask);
    return umask(mask);
}

#define open fake_open
#define write fake_write
#define rename fake_rename
#define unlink fake_unlink
#define access(p, m) access(mapped(p), m)
#define fopen(p, m) fopen(mapped(p), m)
#define chown fake_chown
#define chmod fake_chmod
#define umask fake_umask
#include "../src/ims_patch.c"
#include "../src/platform_patch.c"
#include "../src/platform_file.c"
#include "../src/wifi_patches.c"
#include "../src/wifi_epdg_gateway.c"
#undef open
#undef write
#undef rename
#undef unlink
#undef access
#undef fopen
#undef chown
#undef chmod
#undef umask

sim_identity_t g_sim;

char g_init_path[512] = "/init";
char g_data_path[512] = "/data";

int run_cmd_spawn(char *const argv[], const char *log_path)
{
    char line[600] = "spawn";
    for (int i = 0; argv[i]; i++)
        snprintf(line + strlen(line), sizeof(line) - strlen(line), " %s", argv[i]);
    if (log_path)
        snprintf(line + strlen(line), sizeof(line) - strlen(line), " log=%s", log_path);
    ev("%s", line);
    return g_trust_rc;
}

int pathmgr_symlink(const char *path, const char *symlink)
{
    ev("symlink %s -> %s", symlink, path);
    if (g_symlink_rc)
        errno = g_symlink_errno;
    return g_symlink_rc;
}

/* ---- Files in the fake world ---- */
#define S_RRM "/radio/bin/ims_rrm"
#define S_EPDG "/base/usr/lib/libvpn_adapter_epdg.so.1"
#define S_EPDG_LINK "/usr/lib/libvpn_adapter_epdg_g.so"
#define S_VPN "/base/usr/sbin/vpn_pps"
#define I_RRM "/init/ims_rrm"
#define I_EPDG "/init/libvpn_adapter_epdg_g.so"
#define I_VPN "/init/vpn_pps"

static void put_file(const char *path, const unsigned char *buf, size_t len)
{
    FILE *f = fopen(mapped(path), "wb");
    if (!f || fwrite(buf, 1, len, f) != len)
    {
        fprintf(stderr, "cannot write %s\n", mapped(path));
        _exit(2);
    }
    fclose(f);
}

/* NULL when the file does not exist. */
static unsigned char *get_file(const char *path, size_t *len)
{
    FILE *f = fopen(mapped(path), "rb");
    unsigned char *buf;
    if (!f)
        return NULL;
    buf = malloc(IMS_RRM_SIZE + 2);
    *len = fread(buf, 1, IMS_RRM_SIZE + 2, f);
    fclose(f);
    return buf;
}

static int exists(const char *path)
{
    return access(mapped(path), F_OK) == 0;
}

static int mode_of(const char *path)
{
    struct stat st;
    return stat(mapped(path), &st) == 0 ? (int)(st.st_mode & 0777) : -1;
}

/* ---- The one place that reads the patch tables: the stock image of each binary ----
   A zero-filled buffer is "unknown build" to every table, and ims_patch_buffer() says nothing about
   what it wants, so the stock bytes at the patch sites come from the tables' "from" columns, as in
   test_ims_patch.c. After the split of ims_patch.c, this is the one helper to update. */
static unsigned char *stock_image(const patch_t *table, size_t count, size_t size)
{
    unsigned char *buf = calloc(1, size);
    for (size_t i = 0; i < count; i++)
        memcpy(buf + table[i].off, table[i].from, table[i].len);
    return buf;
}
static unsigned char *stock_rrm(void)
{
    return stock_image(patches, PATCH_COUNT, IMS_RRM_SIZE);
}
static unsigned char *stock_epdg(void)
{
    return stock_image(epdg_adapter_patches, sizeof(epdg_adapter_patches) / sizeof(epdg_adapter_patches[0]),
                       EPDG_ADAPTER_SIZE);
}
static unsigned char *stock_vpn(void)
{
    return stock_image(vpn_pps_patches, sizeof(vpn_pps_patches) / sizeof(vpn_pps_patches[0]), VPN_PPS_SIZE);
}
/* ---- end of the table helper ---- */

/* Sites known from test_ims_patch.c and the comments of ims_patch.c. */
#define RRM_SITE 0x2086ae  /* SDP e= line: 68 b9 -> 0d e0 */
#define VPN_SITE 0x3bd72   /* cbz -> cbnz: 38 b1 -> 38 b9 */
#define EPDG_SITE 0x33e6

static int g_scenario;

static void setup(void)
{
    char path[400];
    const char *dirs[] = {"/radio", "/radio/bin", "/base", "/base/usr", "/base/usr/lib", "/base/usr/sbin",
                          "/init", "/usr", "/usr/lib", "/usr/sbin", "/data", NULL};
    snprintf(g_root, sizeof(g_root), "%s/%d", getenv("PB_BASE"), g_scenario);
    mkdir(g_root, 0755);
    for (int i = 0; dirs[i]; i++)
    {
        snprintf(path, sizeof(path), "%s%s", g_root, dirs[i]);
        mkdir(path, 0755);
    }
    umask(022);
    g_nev = 0;
}

#define RUN_S(fn) (g_scenario++, run(#fn, fn))

/* ====================================================================================== */
/* ims_patch_file                                                                          */
/* ====================================================================================== */
static void t_file_stock(void)
{
    setup();
    unsigned char *stock = stock_rrm(), *out;
    size_t len;
    put_file("/src", stock, IMS_RRM_SIZE);
    CHECK_INT("rc", ims_patch_file("/src", "/dst"), 1);
    out = get_file("/dst", &len);
    CHECK_INT("len", len, IMS_RRM_SIZE);
    CHECK_INT("differs", memcmp(out, stock, IMS_RRM_SIZE) != 0, 1);
    CHECK_INT("site e=", memcmp(out + RRM_SITE, "\x0d\xe0", 2), 0);
    CHECK_INT("mode", mode_of("/dst"), 0755);
    CHECK_INT("no tmp", exists("/dst.tmp"), 0);
    /* The source is left alone. */
    free(out);
    out = get_file("/src", &len);
    CHECK_INT("src unchanged", memcmp(out, stock, IMS_RRM_SIZE), 0);
    /* The written copy is a fixed point: patched again, it is "already patched". */
    CHECK_INT("again", ims_patch_file("/dst", "/dst2"), 0);
    CHECK_INT("dst2 absent", exists("/dst2"), 0);
    EXPECT_NO_EVENTS();
}

static void t_file_already_patched_leaves_dst(void)
{
    setup();
    unsigned char *stock = stock_rrm(), *sentinel = calloc(1, 10), *out;
    size_t len;
    put_file("/src", stock, IMS_RRM_SIZE);
    CHECK_INT("make patched", ims_patch_file("/src", "/patched"), 1);
    memset(sentinel, 7, 10);
    put_file("/dst", sentinel, 10);
    CHECK_INT("rc", ims_patch_file("/patched", "/dst"), 0);
    out = get_file("/dst", &len);
    CHECK_INT("dst len", len, 10);
    CHECK_INT("dst bytes", memcmp(out, sentinel, 10), 0);
}

static void wrong_size(size_t size)
{
    unsigned char *stock = stock_rrm(), sentinel[10] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10}, *out;
    size_t len;
    unsigned char *big = calloc(1, IMS_RRM_SIZE + 5);
    memcpy(big, stock, IMS_RRM_SIZE);
    put_file("/src", big, size);
    put_file("/dst", sentinel, 10);
    CHECK_INT("rc", ims_patch_file("/src", "/dst"), -1);
    out = get_file("/dst", &len);
    CHECK_INT("dst len", len, 10);
    CHECK_INT("dst bytes", memcmp(out, sentinel, 10), 0);
    CHECK_INT("no tmp", exists("/dst.tmp"), 0);
}
static void t_file_too_short(void)
{
    setup();
    wrong_size(IMS_RRM_SIZE - 1);
}
static void t_file_too_long(void)
{
    setup();
    wrong_size(IMS_RRM_SIZE + 1);
}
static void t_file_empty(void)
{
    setup();
    wrong_size(0);
}

static void t_file_missing_source(void)
{
    setup();
    CHECK_INT("rc", ims_patch_file("/nowhere", "/dst"), -1);
    CHECK_INT("dst absent", exists("/dst"), 0);
}

static void t_file_unknown_bytes(void)
{
    setup();
    unsigned char *img = stock_rrm();
    img[RRM_SITE] ^= 0xff; /* neither the stock nor the patched bytes */
    put_file("/src", img, IMS_RRM_SIZE);
    CHECK_INT("rc", ims_patch_file("/src", "/dst"), -1);
    CHECK_INT("dst absent", exists("/dst"), 0);
    CHECK_INT("no tmp", exists("/dst.tmp"), 0);
}

static void t_file_all_zero(void)
{
    setup();
    unsigned char *img = calloc(1, IMS_RRM_SIZE);
    put_file("/src", img, IMS_RRM_SIZE);
    CHECK_INT("rc", ims_patch_file("/src", "/dst"), -1);
    CHECK_INT("dst absent", exists("/dst"), 0);
}

static void t_file_same_path(void)
{
    setup();
    unsigned char *stock = stock_rrm(), *out;
    size_t len;
    put_file("/both", stock, IMS_RRM_SIZE);
    CHECK_INT("rc", ims_patch_file("/both", "/both"), 1);
    out = get_file("/both", &len);
    CHECK_INT("len", len, IMS_RRM_SIZE);
    CHECK_INT("patched", memcmp(out + RRM_SITE, "\x0d\xe0", 2), 0);
    CHECK_INT("no tmp", exists("/both.tmp"), 0);
    CHECK_INT("again", ims_patch_file("/both", "/both"), 0);
}

static void failed_write(void)
{
    unsigned char *stock = stock_rrm(), sentinel[10] = {9, 9, 9, 9, 9, 9, 9, 9, 9, 9}, *out;
    size_t len;
    put_file("/src", stock, IMS_RRM_SIZE);
    put_file("/dst", sentinel, 10);
    CHECK_INT("rc", ims_patch_file("/src", "/dst"), -2);
    out = get_file("/dst", &len);
    CHECK_INT("dst len", len, 10);
    CHECK_INT("dst bytes", memcmp(out, sentinel, 10), 0);
    CHECK_INT("no tmp", exists("/dst.tmp"), 0);
}
static void t_file_open_fails(void)
{
    setup();
    g_fail_open_tmp = 1;
    failed_write();
}
static void t_file_write_fails(void)
{
    setup();
    g_fail_write = 1;
    failed_write();
}
static void t_file_write_short(void)
{
    setup();
    g_fail_write = 2;
    failed_write();
}
static void t_file_rename_fails(void)
{
    setup();
    g_fail_rename = 1;
    failed_write();
}

static void t_file_dst_too_long(void)
{
    setup();
    char dst[600];
    unsigned char *stock = stock_rrm();
    put_file("/src", stock, IMS_RRM_SIZE);
    memset(dst, 'a', sizeof(dst));
    dst[0] = '/';
    dst[560] = '\0';
    CHECK_INT("rc", ims_patch_file("/src", dst), -2);
}

/* ====================================================================================== */
/* ims_patch_rrm_binary                                                                          */
/* ====================================================================================== */
static void t_rrm_repaired(void)
{
    setup();
    unsigned char *stock = stock_rrm(), *out;
    size_t len;
    put_file(S_RRM, stock, IMS_RRM_SIZE);
    g_immutable = S_RRM;
    CHECK_STR("path", ims_patch_rrm_binary(), S_RRM);
    EXPECT_EVENTS("spawn /proc/boot/pathtrust !" I_RRM, "unlink " S_RRM, "symlink " S_RRM " -> " I_RRM,
                  "log [BBE] IMS_RRM: repaired");
    out = get_file(I_RRM, &len);
    CHECK_INT("copy len", len, IMS_RRM_SIZE);
    CHECK_INT("copy patched", memcmp(out + RRM_SITE, "\x0d\xe0", 2), 0);
    CHECK_INT("copy mode", mode_of(I_RRM), 0755);
    CHECK_INT("copy differs from stock", memcmp(out, stock, IMS_RRM_SIZE) != 0, 1);
    CHECK_INT("no tmp", exists(I_RRM ".tmp"), 0);
    CHECK_INT("copy is a fixed point", ims_patch_file(I_RRM, "/again"), 0);
}

static void t_rrm_already_patched(void)
{
    setup();
    unsigned char *stock = stock_rrm();
    put_file("/pre", stock, IMS_RRM_SIZE);
    CHECK_INT("make patched", ims_patch_file("/pre", S_RRM), 1);
    CHECK_STR("path", ims_patch_rrm_binary(), S_RRM);
    EXPECT_EVENTS("log [BBE] IMS_RRM: patched");
    CHECK_INT("nothing written", exists(I_RRM), 0);
}

static void t_rrm_usable_after_unlink(void)
{
    setup();
    unsigned char *stock = stock_rrm(), junk[4] = {0, 0, 0, 0};
    put_file("/behind", stock, IMS_RRM_SIZE);
    put_file(S_RRM, junk, 4); /* a link to another addon's emptied copy */
    g_behind_path = S_RRM;
    g_behind_src = "/behind";
    CHECK_STR("path", ims_patch_rrm_binary(), S_RRM);
    /* The first unlink drops the broken link; the stock file under it is then repaired. */
    EXPECT_EVENTS("unlink " S_RRM, "spawn /proc/boot/pathtrust !" I_RRM, "unlink " S_RRM,
                  "symlink " S_RRM " -> " I_RRM, "log [BBE] IMS_RRM: repaired");
    CHECK_INT("copy written", exists(I_RRM), 1);
}

static void t_rrm_usable_after_unlink_already_patched(void)
{
    setup();
    unsigned char *stock = stock_rrm(), junk[4] = {0, 0, 0, 0};
    put_file("/pre", stock, IMS_RRM_SIZE);
    CHECK_INT("make patched", ims_patch_file("/pre", "/behind"), 1);
    put_file(S_RRM, junk, 4);
    g_behind_path = S_RRM;
    g_behind_src = "/behind";
    CHECK_STR("path", ims_patch_rrm_binary(), S_RRM);
    EXPECT_EVENTS("unlink " S_RRM, "log [BBE] IMS_RRM: patched");
    CHECK_INT("nothing written", exists(I_RRM), 0);
}

static void t_rrm_unknown_build(void)
{
    setup();
    unsigned char *img = stock_rrm();
    img[RRM_SITE] ^= 0xff;
    put_file(S_RRM, img, IMS_RRM_SIZE);
    g_immutable = S_RRM;
    CHECK_STR("path", ims_patch_rrm_binary(), S_RRM);
    EXPECT_EVENTS("unlink " S_RRM, "log [BBE] IMS_RRM: unpatched (unknown build)");
    CHECK_INT("nothing written", exists(I_RRM), 0);
    CHECK_INT("stock file kept", exists(S_RRM), 1);
}

static void t_rrm_missing_system_file(void)
{
    setup();
    CHECK_STR("path", ims_patch_rrm_binary(), S_RRM);
    EXPECT_EVENTS("unlink " S_RRM, "log [BBE] IMS_RRM: unpatched (unknown build)");
}

static void t_rrm_trust_fails(void)
{
    setup();
    unsigned char *stock = stock_rrm();
    put_file(S_RRM, stock, IMS_RRM_SIZE);
    g_immutable = S_RRM;
    g_trust_rc = 1;
    CHECK_STR("path", ims_patch_rrm_binary(), S_RRM);
    EXPECT_EVENTS("spawn /proc/boot/pathtrust !" I_RRM, "log [BBE] IMS_RRM: unpatched (trust failed)");
    CHECK_INT("copy stays", exists(I_RRM), 1);
}

static void t_rrm_trust_fails_negative(void)
{
    setup();
    unsigned char *stock = stock_rrm();
    put_file(S_RRM, stock, IMS_RRM_SIZE);
    g_immutable = S_RRM;
    g_trust_rc = -1;
    CHECK_STR("path", ims_patch_rrm_binary(), S_RRM);
    EXPECT_EVENTS("spawn /proc/boot/pathtrust !" I_RRM, "log [BBE] IMS_RRM: unpatched (trust failed)");
}

static void t_rrm_link_fails(void)
{
    setup();
    unsigned char *stock = stock_rrm();
    put_file(S_RRM, stock, IMS_RRM_SIZE);
    g_immutable = S_RRM;
    g_symlink_rc = -1;
    g_symlink_errno = EEXIST;
    CHECK_STR("path", ims_patch_rrm_binary(), I_RRM);
    EXPECT_EVENTS("spawn /proc/boot/pathtrust !" I_RRM, "unlink " S_RRM, "symlink " S_RRM " -> " I_RRM,
                  "log [BBE] IMS_RRM: link failed: File exists");
}

static void t_rrm_write_fails(void)
{
    setup();
    unsigned char *stock = stock_rrm();
    put_file(S_RRM, stock, IMS_RRM_SIZE);
    g_immutable = S_RRM;
    g_fail_write = 1;
    /* A failed write is not retried: the system file is left linked. */
    CHECK_STR("path", ims_patch_rrm_binary(), S_RRM);
    EXPECT_EVENTS("log [BBE] IMS_RRM: unpatched (write failed)");
    CHECK_INT("no tmp", exists(I_RRM ".tmp"), 0);
    CHECK_INT("no copy", exists(I_RRM), 0);
}

static void t_rrm_init_path_follows_global(void)
{
    setup();
    unsigned char *stock = stock_rrm();
    put_file(S_RRM, stock, IMS_RRM_SIZE);
    g_immutable = S_RRM;
    snprintf(g_init_path, sizeof(g_init_path), "/usr/lib");
    CHECK_STR("path", ims_patch_rrm_binary(), S_RRM);
    EXPECT_EVENTS("spawn /proc/boot/pathtrust !/usr/lib/ims_rrm", "unlink " S_RRM,
                  "symlink " S_RRM " -> /usr/lib/ims_rrm", "log [BBE] IMS_RRM: repaired");
    CHECK_INT("copy", exists("/usr/lib/ims_rrm"), 1);
}

/* ====================================================================================== */
/* wifi_patches_link_epdg_adapter                                                                       */
/* ====================================================================================== */
static void t_epdg_ok(void)
{
    setup();
    unsigned char *stock = stock_epdg(), *out;
    size_t len;
    put_file(S_EPDG, stock, EPDG_ADAPTER_SIZE);
    CHECK_INT("rc", wifi_patches_link_epdg_adapter(), 1);
    EXPECT_EVENTS("spawn /proc/boot/pathtrust !" I_EPDG, "unlink " S_EPDG_LINK,
                  "symlink " S_EPDG_LINK " -> " I_EPDG, "log [BBE] EPDG_ADAPTER: patched copy linked");
    out = get_file(I_EPDG, &len);
    CHECK_INT("len", len, EPDG_ADAPTER_SIZE);
    CHECK_INT("differs from stock", memcmp(out, stock, EPDG_ADAPTER_SIZE) != 0, 1);
    CHECK_INT("mode", mode_of(I_EPDG), 0755);
    CHECK_INT("no tmp", exists(I_EPDG ".tmp"), 0);
    CHECK_INT("stock kept", exists(S_EPDG), 1);
    /* Run again on its own output: nothing changes, it is still linked. */
    put_file(S_EPDG, out, EPDG_ADAPTER_SIZE);
    CHECK_INT("rc again", wifi_patches_link_epdg_adapter(), 1);
    EXPECT_EVENTS("spawn /proc/boot/pathtrust !" I_EPDG, "unlink " S_EPDG_LINK,
                  "symlink " S_EPDG_LINK " -> " I_EPDG, "log [BBE] EPDG_ADAPTER: patched copy linked");
    unsigned char *again = get_file(I_EPDG, &len);
    CHECK_INT("fixed point len", len, EPDG_ADAPTER_SIZE);
    CHECK_INT("fixed point", memcmp(again, out, EPDG_ADAPTER_SIZE), 0);
}

static void t_epdg_other_size(void)
{
    setup();
    unsigned char *stock = stock_epdg();
    put_file(S_EPDG, stock, EPDG_ADAPTER_SIZE - 1);
    CHECK_INT("rc short", wifi_patches_link_epdg_adapter(), 0);
    EXPECT_EVENTS("log [BBE] EPDG_ADAPTER: unknown build");
    unsigned char *big = calloc(1, EPDG_ADAPTER_SIZE + 1);
    memcpy(big, stock, EPDG_ADAPTER_SIZE);
    put_file(S_EPDG, big, EPDG_ADAPTER_SIZE + 1);
    CHECK_INT("rc long", wifi_patches_link_epdg_adapter(), 0);
    EXPECT_EVENTS("log [BBE] EPDG_ADAPTER: unknown build");
    CHECK_INT("nothing written", exists(I_EPDG), 0);
}

static void t_epdg_unknown_bytes(void)
{
    setup();
    unsigned char *img = stock_epdg();
    img[EPDG_SITE] ^= 0xff;
    put_file(S_EPDG, img, EPDG_ADAPTER_SIZE);
    CHECK_INT("rc", wifi_patches_link_epdg_adapter(), 0);
    EXPECT_EVENTS("log [BBE] EPDG_ADAPTER: unknown build");
    CHECK_INT("nothing written", exists(I_EPDG), 0);
}

static void t_epdg_missing_source(void)
{
    setup();
    CHECK_INT("rc", wifi_patches_link_epdg_adapter(), 0);
    EXPECT_EVENTS("log [BBE] EPDG_ADAPTER: unknown build");
}

static void t_epdg_write_fails(void)
{
    setup();
    unsigned char *stock = stock_epdg();
    put_file(S_EPDG, stock, EPDG_ADAPTER_SIZE);
    g_fail_write = 1;
    CHECK_INT("rc", wifi_patches_link_epdg_adapter(), 0);
    EXPECT_EVENTS("log [BBE] EPDG_ADAPTER: write failed");
    CHECK_INT("no copy", exists(I_EPDG), 0);
    CHECK_INT("no tmp", exists(I_EPDG ".tmp"), 0);
}

static void t_epdg_rename_fails(void)
{
    setup();
    unsigned char *stock = stock_epdg();
    put_file(S_EPDG, stock, EPDG_ADAPTER_SIZE);
    g_fail_rename = 1;
    CHECK_INT("rc", wifi_patches_link_epdg_adapter(), 0);
    EXPECT_EVENTS("log [BBE] EPDG_ADAPTER: write failed");
    CHECK_INT("no tmp", exists(I_EPDG ".tmp"), 0);
}

static void t_epdg_trust_fails(void)
{
    setup();
    unsigned char *stock = stock_epdg();
    put_file(S_EPDG, stock, EPDG_ADAPTER_SIZE);
    g_trust_rc = 3;
    CHECK_INT("rc", wifi_patches_link_epdg_adapter(), 0);
    EXPECT_EVENTS("spawn /proc/boot/pathtrust !" I_EPDG, "log [BBE] EPDG_ADAPTER: trust failed");
    CHECK_INT("copy stays", exists(I_EPDG), 1);
}

static void t_epdg_link_fails(void)
{
    setup();
    unsigned char *stock = stock_epdg();
    put_file(S_EPDG, stock, EPDG_ADAPTER_SIZE);
    g_symlink_rc = -1;
    g_symlink_errno = EACCES;
    CHECK_INT("rc", wifi_patches_link_epdg_adapter(), 0);
    EXPECT_EVENTS("spawn /proc/boot/pathtrust !" I_EPDG, "unlink " S_EPDG_LINK,
                  "symlink " S_EPDG_LINK " -> " I_EPDG, "log [BBE] EPDG_ADAPTER: link failed: Permission denied");
    CHECK_INT("copy stays", exists(I_EPDG), 1);
}

/* ====================================================================================== */
/* wifi_patches_vpn_pps_binary                                                                          */
/* ====================================================================================== */
static void t_vpn_ok(void)
{
    setup();
    unsigned char *stock = stock_vpn(), *out;
    size_t len;
    put_file(S_VPN, stock, VPN_PPS_SIZE);
    CHECK_STR("path", wifi_patches_vpn_pps_binary(), I_VPN);
    EXPECT_EVENTS("spawn /proc/boot/pathtrust !" I_VPN);
    out = get_file(I_VPN, &len);
    CHECK_INT("len", len, VPN_PPS_SIZE);
    CHECK_INT("mode", mode_of(I_VPN), 0755);
    CHECK_INT("no tmp", exists(I_VPN ".tmp"), 0);
    /* The copy differs from the stock bytes exactly at the two sites (cbz -> cbnz, cbz -> b). */
    size_t diff[8], n = 0;
    for (size_t i = 0; i < VPN_PPS_SIZE; i++)
        if (out[i] != stock[i] && n < 8)
            diff[n++] = i;
    CHECK_INT("bytes changed", n, 3);
    CHECK_INT("diff 0", diff[0], VPN_SITE + 1);
    CHECK_INT("diff 1", diff[1], 0x414ba);
    CHECK_INT("diff 2", diff[2], 0x414bb);
    CHECK_INT("cbnz", memcmp(out + VPN_SITE, "\x38\xb9", 2), 0);
    CHECK_INT("b", memcmp(out + 0x414ba, "\x10\xe0", 2), 0);
    /* Rewritten on each call, and its own output is a fixed point. */
    put_file(S_VPN, out, VPN_PPS_SIZE);
    CHECK_STR("again", wifi_patches_vpn_pps_binary(), I_VPN);
    EXPECT_EVENTS("spawn /proc/boot/pathtrust !" I_VPN);
    unsigned char *again = get_file(I_VPN, &len);
    CHECK_INT("fixed point", memcmp(again, out, VPN_PPS_SIZE), 0);
}

static void t_vpn_other_size(void)
{
    setup();
    unsigned char *stock = stock_vpn();
    put_file(S_VPN, stock, VPN_PPS_SIZE - 1);
    CHECK_STR("path", wifi_patches_vpn_pps_binary(), S_VPN);
    EXPECT_EVENTS("log [BBE] VPN_PPS_BIN: unknown build");
    CHECK_INT("nothing written", exists(I_VPN), 0);
}

static void t_vpn_unknown_bytes(void)
{
    setup();
    unsigned char *img = stock_vpn();
    img[VPN_SITE] ^= 0xff;
    put_file(S_VPN, img, VPN_PPS_SIZE);
    CHECK_STR("path", wifi_patches_vpn_pps_binary(), S_VPN);
    EXPECT_EVENTS("log [BBE] VPN_PPS_BIN: unknown build");
}

static void t_vpn_missing_source(void)
{
    setup();
    CHECK_STR("path", wifi_patches_vpn_pps_binary(), S_VPN);
    EXPECT_EVENTS("log [BBE] VPN_PPS_BIN: unknown build");
}

static void t_vpn_write_fails(void)
{
    setup();
    unsigned char *stock = stock_vpn();
    put_file(S_VPN, stock, VPN_PPS_SIZE);
    g_fail_open_tmp = 1;
    CHECK_STR("path", wifi_patches_vpn_pps_binary(), S_VPN);
    EXPECT_EVENTS("log [BBE] VPN_PPS_BIN: write failed");
    CHECK_INT("no copy", exists(I_VPN), 0);
}

static void t_vpn_trust_fails(void)
{
    setup();
    unsigned char *stock = stock_vpn();
    put_file(S_VPN, stock, VPN_PPS_SIZE);
    g_trust_rc = 1;
    CHECK_STR("path", wifi_patches_vpn_pps_binary(), S_VPN);
    EXPECT_EVENTS("spawn /proc/boot/pathtrust !" I_VPN, "log [BBE] VPN_PPS_BIN: trust failed");
    CHECK_INT("copy stays", exists(I_VPN), 1);
}

/* ====================================================================================== */
/* wifi_patches_iked_binary: data/iked-verbose                                             */
/* ====================================================================================== */
static void t_iked_verbose_switch(void)
{
    setup();
    unsigned char *stock = stock_image(iked_patches, sizeof(iked_patches) / sizeof(iked_patches[0]), IKED_SIZE), *out;
    size_t len;
    put_file("/usr/sbin/iked", stock, IKED_SIZE);
    put_file("/data/iked-verbose", stock, 0);
    CHECK_STR("path", wifi_patches_iked_binary(), "/init/iked");
    EXPECT_EVENTS("spawn /proc/boot/pathtrust !/init/iked");
    out = get_file("/init/iked", &len);
    CHECK_INT("len", len, IKED_SIZE);
    CHECK_INT("mask all", memcmp(out + 0x18dc2, "\xff\x23", 2), 0);
    CHECK_INT("32 pages", memcmp(out + 0x1eb54, "\x20\x23", 2), 0);
    /* Gone: the next start writes the stock bytes there. */
    unlink(mapped("/data/iked-verbose"));
    CHECK_STR("path again", wifi_patches_iked_binary(), "/init/iked");
    EXPECT_EVENTS("spawn /proc/boot/pathtrust !/init/iked");
    out = get_file("/init/iked", &len);
    CHECK_INT("mask stock", memcmp(out + 0x18dc2, "\x00\x23", 2), 0);
    CHECK_INT("8 pages", memcmp(out + 0x1eb54, "\x08\x23", 2), 0);
}

/* ---- data/epdg-networks "imei": the DEVICE_IDENTITY notify with the phone's IMEI (fake) ---- */
#define FAKE_IMEI_DATA "\x00\x09\x01\x21\x43\x65\x87\x09\x21\x43\xf5" /* 123456789012345 */

static void put_text(const char *path, const char *text)
{
    put_file(path, (const unsigned char *)text, strlen(text));
}

static void setup_imei(const char *list, const char *props)
{
    unsigned char *stock = stock_image(iked_patches, IKED_COUNT, IKED_SIZE);
    setup();
    mkdir(mapped("/pps"), 0755);
    mkdir(mapped("/pps/services"), 0755);
    mkdir(mapped("/pps/services/private"), 0755);
    put_file("/usr/sbin/iked", stock, IKED_SIZE);
    free(stock);
    put_text("/data/epdg-networks", list);
    if (props)
        put_text(DEVICE_PROPERTIES, props);
    else
        unlink(mapped(DEVICE_PROPERTIES));
    snprintf(g_sim.mcc, sizeof(g_sim.mcc), "250");
    snprintf(g_sim.mnc, sizeof(g_sim.mnc), "99");
}

/* The written copy has the stock bytes at every place the IMEI patch changes. */
static void check_iked_stock(const char *what)
{
    size_t len;
    unsigned char *out = get_file("/init/iked", &len);
    CHECK_INT(what, out && len == IKED_SIZE && memcmp(out + 0x4043c, "\xfc\xf7\x51\xfb", 4) == 0 && out[0x9c57b] == 0x2a &&
                        memcmp(out + 0x9c5bc, "C=11,Crypto", 11) == 0, 1);
    free(out);
}

static void t_iked_imei(void)
{
    setup_imei("# test\n26201 - pfs\n25099 - imei\n",
               "@deviceproperties\ndevicename::Fake\nIMEI::123456789012345\nhwid::0x1\n");
    CHECK_STR("path", wifi_patches_iked_binary(), "/init/iked");
    EXPECT_EVENTS("umask 027", "spawn /proc/boot/pathtrust !/init/iked", "umask 022", "chown /init/iked 0:0",
                  "chmod /init/iked 750", "spawn /proc/boot/pathtrust !/init/iked",
                  "log [BBE] IKED_IMEI: on for 25099");
    size_t len;
    unsigned char *out = get_file("/init/iked", &len);
    CHECK_INT("len", len, IKED_SIZE);
    CHECK_INT("bl 0x9c57c", memcmp(out + 0x4043c, "\x5c\xf0\x9e\xf8", 4), 0);
    CHECK_INT("format string cut", out[0x9c57b], 0);
    CHECK_INT("notify data", memcmp(out + 0x9c5bc, FAKE_IMEI_DATA, 11), 0);
    CHECK_INT("mode", mode_of("/init/iked"), 0750);
    free(out);

    /* Another network next: a stock copy, written as without the patch. */
    snprintf(g_sim.mcc, sizeof(g_sim.mcc), "262");
    snprintf(g_sim.mnc, sizeof(g_sim.mnc), "01");
    CHECK_STR("path again", wifi_patches_iked_binary(), "/init/iked");
    EXPECT_EVENTS("spawn /proc/boot/pathtrust !/init/iked");
    check_iked_stock("stock again");
    CHECK_INT("mode again", mode_of("/init/iked"), 0755);
}

static void t_iked_imei_not_marked(void)
{
    setup_imei("25099 - pfs\n* - imei\n", "IMEI::123456789012345\n");
    CHECK_STR("path", wifi_patches_iked_binary(), "/init/iked");
    EXPECT_EVENTS("spawn /proc/boot/pathtrust !/init/iked");
    check_iked_stock("stock");
}

static void t_iked_imei_unreadable(void)
{
    const char *const props[] = {NULL, "@deviceproperties\ndevicename::Fake\n", "IMEI::12345678901234\n",
                                 "IMEI::1234567890123456\n", "hwid::1\nIMEI::1234567x9012345\n", "xIMEI::123456789012345\n"};
    for (size_t i = 0; i < sizeof(props) / sizeof(props[0]); i++)
    {
        setup_imei("25099 - imei\n", props[i]);
        CHECK_STR("path", wifi_patches_iked_binary(), "/init/iked");
        EXPECT_EVENTS("log [BBE] IKED_IMEI: no IMEI found", "spawn /proc/boot/pathtrust !/init/iked");
        check_iked_stock(props[i] ? props[i] : "no deviceproperties");
    }
}

/* "imeisv": the IMEI's first 14 digits and the SVN of the sv.numbers line that holds the HardwareID. */
static void setup_imeisv(const char *svn_list)
{
    setup_imei("25099 - imeisv\n", "@deviceproperties\nIMEI::123456789012345\n");
    mkdir(mapped("/pps/system"), 0755);
    mkdir(mapped("/pps/system/nvram"), 0755);
    mkdir(mapped("/radio"), 0755);
    mkdir(mapped("/radio/etc"), 0755);
    put_text("/pps/system/nvram/deviceinfo", "@deviceinfo\nHardwareIDx::0x1\nHardwareID::0x87002C0A\n");
    if (svn_list)
        put_text("/radio/etc/sv.numbers", svn_list);
    else
        unlink(mapped("/radio/etc/sv.numbers"));
}

static void t_iked_imeisv(void)
{
    setup_imeisv("0x87002c0b,07\nPassport 0x87002c0a,20\n");
    CHECK_STR("path", wifi_patches_iked_binary(), "/init/iked");
    EXPECT_EVENTS("umask 027", "spawn /proc/boot/pathtrust !/init/iked", "umask 022", "chown /init/iked 0:0",
                  "chmod /init/iked 750", "spawn /proc/boot/pathtrust !/init/iked",
                  "log [BBE] IKED_IMEI: IMEISV for 25099");
    size_t len;
    unsigned char *out = get_file("/init/iked", &len);
    CHECK_INT("imeisv data", memcmp(out + 0x9c5bc, "\x00\x09\x02\x21\x43\x65\x87\x09\x21\x43\x02", 11), 0);
    free(out);

    /* No sv.numbers, or no line for this HardwareID, or no number after the comma: the IMEI. */
    const char *const lists[] = {NULL, "0x87002c0b,07\n", "0x87002c0a\n,20\n", "0x87002c0a,x\n", "0x87002c0a,100\n"};
    for (size_t i = 0; i < sizeof(lists) / sizeof(lists[0]); i++)
    {
        setup_imeisv(lists[i]);
        CHECK_STR("path", wifi_patches_iked_binary(), "/init/iked");
        EXPECT_EVENTS("log [BBE] IKED_IMEI: no SVN found, IMEI instead of IMEISV", "umask 027",
                      "spawn /proc/boot/pathtrust !/init/iked", "umask 022", "chown /init/iked 0:0",
                      "chmod /init/iked 750", "spawn /proc/boot/pathtrust !/init/iked",
                      "log [BBE] IKED_IMEI: on for 25099");
        out = get_file("/init/iked", &len);
        CHECK_INT(lists[i] ? lists[i] : "no sv.numbers", memcmp(out + 0x9c5bc, FAKE_IMEI_DATA, 11), 0);
        free(out);
    }
}

int main(void)
{
    char base[] = "/tmp/patched-bin-XXXXXX";
    if (!mkdtemp(base))
        return 2;
    setenv("PB_BASE", base, 1);

    RUN_S(t_file_stock);
    RUN_S(t_file_already_patched_leaves_dst);
    RUN_S(t_file_too_short);
    RUN_S(t_file_too_long);
    RUN_S(t_file_empty);
    RUN_S(t_file_missing_source);
    RUN_S(t_file_unknown_bytes);
    RUN_S(t_file_all_zero);
    RUN_S(t_file_same_path);
    RUN_S(t_file_open_fails);
    RUN_S(t_file_write_fails);
    RUN_S(t_file_write_short);
    RUN_S(t_file_rename_fails);
    RUN_S(t_file_dst_too_long);

    RUN_S(t_rrm_repaired);
    RUN_S(t_rrm_already_patched);
    RUN_S(t_rrm_usable_after_unlink);
    RUN_S(t_rrm_usable_after_unlink_already_patched);
    RUN_S(t_rrm_unknown_build);
    RUN_S(t_rrm_missing_system_file);
    RUN_S(t_rrm_trust_fails);
    RUN_S(t_rrm_trust_fails_negative);
    RUN_S(t_rrm_link_fails);
    RUN_S(t_rrm_write_fails);
    RUN_S(t_rrm_init_path_follows_global);

    RUN_S(t_epdg_ok);
    RUN_S(t_epdg_other_size);
    RUN_S(t_epdg_unknown_bytes);
    RUN_S(t_epdg_missing_source);
    RUN_S(t_epdg_write_fails);
    RUN_S(t_epdg_rename_fails);
    RUN_S(t_epdg_trust_fails);
    RUN_S(t_epdg_link_fails);

    RUN_S(t_vpn_ok);
    RUN_S(t_vpn_other_size);
    RUN_S(t_vpn_unknown_bytes);
    RUN_S(t_vpn_missing_source);
    RUN_S(t_vpn_write_fails);
    RUN_S(t_vpn_trust_fails);

    RUN_S(t_iked_verbose_switch);
    RUN_S(t_iked_imei);
    RUN_S(t_iked_imei_not_marked);
    RUN_S(t_iked_imei_unreadable);
    RUN_S(t_iked_imeisv);

    char cmd[400];
    snprintf(cmd, sizeof(cmd), "rm -rf %s", base);
    if (system(cmd) != 0)
        fprintf(stderr, "could not remove %s\n", base);

    printf("%d of %d scenarios failed\n", g_failed, g_run);
    if (!g_failed)
        printf("patched_binaries: all ok\n");
    return g_failed ? 1 : 0;
}
