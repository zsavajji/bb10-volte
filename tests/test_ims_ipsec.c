/* Run with `make test`. Builds ims_ipsec.c against a fake setkey, file writer and log. */
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

/* The real header needs QNX's slog2. */
#define PLATFORM_LOG_H
void log_msg(const char *fmt, ...);

/* Every effect, one line each, in order. */
static char g_trace[8192];
static void trace(const char *fmt, ...)
{
    size_t used = strlen(g_trace);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_trace + used, sizeof(g_trace) - used, fmt, ap);
    va_end(ap);
    used = strlen(g_trace);
    snprintf(g_trace + used, sizeof(g_trace) - used, "\n");
}

static int fake_unlink(const char *path)
{
    trace("unlink %s", path);
    return 0;
}
#define unlink(p) fake_unlink(p)
#include "../src/ims_ipsec.c"
#undef unlink

static const char *g_sad_text, *g_spd_text; /* what `setkey -D` / `-DP` print; NULL: the capture fails */
static char g_written[16384];
static int g_write_ret, g_spawn_ret;

int run_cmd_capture(const char *cmd, char *out, size_t max_len)
{
    const char *text = strstr(cmd, "-DP") ? g_spd_text : g_sad_text;
    trace("capture %s", cmd);
    if (!text)
        return -1;
    snprintf(out, max_len, "%s", text);
    return (int)strlen(out);
}

int write_file(const char *path, const char *content, mode_t mode)
{
    trace("write %s %04o", path, (unsigned)mode);
    snprintf(g_written, sizeof(g_written), "%s", content);
    return g_write_ret;
}

int run_cmd_spawn(char *const argv[], const char *log_path)
{
    char line[300] = "";
    for (int i = 0; argv[i]; i++)
        snprintf(line + strlen(line), sizeof(line) - strlen(line), "[%s]", argv[i]);
    trace("spawn %s log=%s", line, log_path ? log_path : "(null)");
    return g_spawn_ret;
}

void log_msg(const char *fmt, ...)
{
    char text[300];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    trace("log %s", text);
}

#define EXPECT_STR(got, want) expect_str(__LINE__, got, want)
static void expect_str(int line, const char *got, const char *want)
{
    if (strcmp(got, want) == 0)
        return;
    fprintf(stderr, "FAIL test_ims_ipsec.c:%d\n  expected: [%s]\n  got:      [%s]\n", line, want, got);
    exit(1);
}

/* ---- setkey output as the phone prints it ---- */
#define KEYS                                                                                                       \
    "\tE: aes-cbc  00112233 44556677 8899aabb ccddeeff\n"                                                          \
    "\tA: hmac-sha1  00010203 04050607 08090a0b 0c0d0e0f 10111213\n"
#define DETAIL                                                                                                     \
    "\tseq=0x00000000 replay=0 flags=0x00000040 state=mature \n"                                                   \
    "\tcreated: Jan 14 02:46:44 2023\tcurrent: Dec 12 13:46:45 2026\n"                                             \
    "\tdiff: 123418801(s)\thard: 0(s)\tsoft: 0(s)\n"                                                               \
    "\tlast: Jan 11 15:40:01 2023\thard: 0(s)\tsoft: 0(s)\n"                                                       \
    "\tcurrent: 0(bytes)\thard: 0(bytes)\tsoft: 0(bytes)\n"                                                        \
    "\tallocated: 0\thard: 0\tsoft: 0\n"                                                                           \
    "\tsadb_seq=0 pid=77852912 refcnt=1\n"
#define SA(src, dst, proto, mode, spi) src " " dst " \n\t" proto " mode=" mode " spi=" spi " reqid=9001(0x00002329)\n" KEYS DETAIL

#define SA_TUNNEL SA("192.0.2.1", "192.0.2.2", "esp", "tunnel", "4099(0x00001003)")
#define SA_TRANSPORT SA("2001:db8::1", "2001:db8::2", "esp", "transport", "4097(0x00001001)")
#define SAD_FIXTURE SA_TUNNEL SA_TRANSPORT

#define SP_TRANSPORT                                                                                               \
    "2001:db8::1[50000] 2001:db8::2[5061] any\n\tout ipsec\n\tesp/transport//unique:9001\n"                        \
    "\tspid=3 seq=1 pid=77869296\n\trefcnt=1\n"
#define SP_TUNNEL                                                                                                  \
    "192.0.2.0/24[any] 198.51.100.0/24[any] any\n\tout ipsec\n\tesp/tunnel/192.0.2.1-192.0.2.2/require\n"          \
    "\tspid=4 seq=0 pid=77869296\n\trefcnt=1\n"
#define SPD_FIXTURE SP_TRANSPORT SP_TUNNEL

#define DEL_FIXTURE "delete 2001:db8::1 2001:db8::2 esp 0x00001001;\n"
#define SPDDEL_FIXTURE "spddelete 2001:db8::1[50000] 2001:db8::2[5061] any -P out;\n"

#define CMDS "/var/tmp/bb10-volte/ipsec-clear.txt"
#define CAPTURES "capture /sbin/setkey -D 2>/dev/null\ncapture /sbin/setkey -DP 2>/dev/null\n"

static char out[16384];

static int build(const char *sad, const char *spd)
{
    memset(out, 'x', sizeof(out) - 1);
    out[sizeof(out) - 1] = '\0';
    return ims_ipsec_build_delete(sad, spd, out, sizeof(out));
}

/* ---- ims_ipsec_build_delete() ---- */
static void test_fixture(void)
{
    assert(build(SAD_FIXTURE, SPD_FIXTURE) == 2);
    EXPECT_STR(out, DEL_FIXTURE SPDDEL_FIXTURE);
}

static void test_empty(void)
{
    assert(build("No SAD entries.\n", "No SPD entries.\n") == 0);
    EXPECT_STR(out, "");
    assert(build("", "") == 0);
    EXPECT_STR(out, "");
}

static void test_tunnel_only(void)
{
    assert(build(SA_TUNNEL, SP_TUNNEL) == 0);
    EXPECT_STR(out, "");
}

static void test_mix(void)
{
    assert(build(SA_TRANSPORT SA_TUNNEL SA("2001:db8::2", "2001:db8::1", "esp", "transport", "4098(0x00001002)")
                     SA("10.0.0.1", "10.0.0.2", "esp", "transport", "256(0x00000100)")
                         SA("10.0.0.2", "10.0.0.1", "ah", "transport", "257(0x101)")
                             SA("fe80::1%alias0", "2001:db8::9", "esp-udp", "transport", "4294967295(0xffffffff)"),
                 "") == 5);
    EXPECT_STR(out, DEL_FIXTURE "delete 2001:db8::2 2001:db8::1 esp 0x00001002;\n"
                                "delete 10.0.0.1 10.0.0.2 esp 0x00000100;\n"
                                "delete 10.0.0.2 10.0.0.1 ah 0x101;\n"
                                "delete fe80::1%alias0 2001:db8::9 esp-udp 0xffffffff;\n");
}

/* An entry cut short, or whose spi= is not "<decimal>(0x<1 to 8 hex digits>)", gives nothing. */
static void test_truncated(void)
{
    assert(build(SA_TRANSPORT "2001:db8::5 2001:db8::6 \n", "") == 1);
    EXPECT_STR(out, DEL_FIXTURE);
    assert(build(SA_TRANSPORT "2001:db8::5 2001:db8::6 \n\tesp mode=transport spi=4100(0x0000", "") == 1);
    EXPECT_STR(out, DEL_FIXTURE);
    /* The last one: reqid's group is never taken for the SPI. */
    assert(build(SA("2001:db8::5", "2001:db8::6", "esp", "transport", "4100(0x)")
                     SA("2001:db8::5", "2001:db8::6", "esp", "transport", "4100(0x000001004)")
                         SA("2001:db8::5", "2001:db8::6", "esp", "transport", "4100(0x00001004 )")
                             SA("2001:db8::5", "2001:db8::6", "esp", "transport", "4100 (0x00001004)")
                                 SA("2001:db8::5", "2001:db8::6", "esp", "transport", "4100") SA_TRANSPORT,
                 "") == 1);
    EXPECT_STR(out, DEL_FIXTURE);
    /* A header with one word, a header line with no SA line before the next header. */
    assert(build("2001:db8::5 \n\tesp mode=transport spi=4100(0x00001004)\n"
                 "2001:db8::7 2001:db8::8 \n" SA_TRANSPORT,
                 "") == 1);
    EXPECT_STR(out, DEL_FIXTURE);
    /* Detail lines that are not the first one after the header never count. */
    assert(build("2001:db8::5 2001:db8::6 \n\tE: aes-cbc 00\n\tesp mode=transport spi=4100(0x00001004)\n", "") == 0);
    /* An SPD entry cut after its header or its direction. */
    assert(build("", SP_TRANSPORT "2001:db8::3[1] 2001:db8::4[2] any\n") == 1);
    assert(build("", SP_TRANSPORT "2001:db8::3[1] 2001:db8::4[2] any\n\tout ipsec\n") == 1);
    EXPECT_STR(out, SPDDEL_FIXTURE);
}

#define A80 "2001:db8:aaaa:bbbb:cccc:dddd:eeee:ffff:aaaa:bbbb:cccc:dddd:eeee:ffff:1111:2222:3"
static void test_bad_words(void)
{
    assert(strlen(A80) == 80);
    assert(build(SA("2001:db8::1;flush", "2001:db8::2", "esp", "transport", "4097(0x00001001)")
                     SA("2001:db8::1", "2001:db8::2", "es;p", "transport", "4097(0x00001001)")
                         SA("2001:db8::1", "2001:db8::2", "ESP", "transport", "4097(0x00001001)")
                             SA("2001:db8::1", "2001:db8::2", "esp50", "transport", "4097(0x00001001)")
                                 SA(A80 "4", "2001:db8::2", "esp", "transport", "4097(0x00001001)")
                                     SA(A80, "2001:db8::2", "esp", "transport", "4097(0x00001001)"),
                 "2001:db8::1[50000] 2001:db8::2[5061] any;flush\n\tout ipsec\n\tesp/transport//unique:9001\n"
                 "2001:db8::1[50000] 2001:db8::2[5061]\n\tout ipsec\n\tesp/transport//unique:9001\n" SP_TRANSPORT) == 2);
    EXPECT_STR(out, "delete " A80 " 2001:db8::2 esp 0x00001001;\n" SPDDEL_FIXTURE);
}

/* A line longer than the parser's buffer matches nothing, and the entries after it still do. */
static void test_long_lines(void)
{
    static char sad[2048], spd[2048];
    char longword[300];
    memset(longword, 'a', sizeof(longword) - 1);
    longword[sizeof(longword) - 1] = '\0';
    snprintf(sad, sizeof(sad), "2001:db8::5 %s \n\tesp mode=transport spi=4100(0x00001004)\n"
                               "2001:db8::5 2001:db8::6 \n\tesp mode=transport spi=4100(0x00001004) %s\n" SA_TRANSPORT,
             longword, longword);
    snprintf(spd, sizeof(spd), "2001:db8::3[1] 2001:db8::4[2] any\n\tout ipsec\n\tesp/transport//%s\n" SP_TRANSPORT,
             longword);
    assert(build(sad, spd) == 2);
    EXPECT_STR(out, DEL_FIXTURE SPDDEL_FIXTURE);
    assert(count_sas(sad) == 2);
}

static void test_small_out(void)
{
    const char *want = DEL_FIXTURE SPDDEL_FIXTURE;
    char small[sizeof(DEL_FIXTURE SPDDEL_FIXTURE)];
    assert(ims_ipsec_build_delete(SAD_FIXTURE, SPD_FIXTURE, small, sizeof(small)) == 2);
    EXPECT_STR(small, want);
    memset(small, 'x', sizeof(small));
    assert(ims_ipsec_build_delete(SAD_FIXTURE, SPD_FIXTURE, small, sizeof(small) - 1) == -1);
    assert(small[0] == '\0');
    memset(small, 'x', sizeof(small));
    assert(ims_ipsec_build_delete(SAD_FIXTURE, SPD_FIXTURE, small, 10) == -1);
    assert(small[0] == '\0');
    /* Nothing to write still needs room for the NUL. */
    small[0] = 'x';
    assert(ims_ipsec_build_delete(SAD_FIXTURE, SPD_FIXTURE, small, 0) == -1);
    assert(small[0] == 'x');
    assert(ims_ipsec_build_delete("", "", small, 1) == 0);
    assert(small[0] == '\0');
}

static void test_spd_directions(void)
{
    assert(build("", "2001:db8::2[5061] 2001:db8::1[50000] any\n\tin ipsec\n\tesp/transport//unique:9002\n"
                     "2001:db8::2[5061] 2001:db8::1[50000] any\n\tsideways ipsec\n\tesp/transport//unique:9003\n"
                     "2001:db8::2[5061] 2001:db8::1[50000] any\n\tfwd ipsec\n\tesp/tunnel/192.0.2.1-192.0.2.2/require\n"
                     "\tesp/transport//require\n"
                     "2001:db8::2[5062] 2001:db8::1[50001] udp\n\tin prio def ipsec\n\tesp/transport//require\n"
                     "\tspid=9 seq=0 pid=1\n") == 3);
    EXPECT_STR(out, "spddelete 2001:db8::2[5061] 2001:db8::1[50000] any -P in;\n"
                    "spddelete 2001:db8::2[5061] 2001:db8::1[50000] any -P fwd;\n"
                    "spddelete 2001:db8::2[5062] 2001:db8::1[50001] udp -P in;\n");
}

/* ---- ims_ipsec_clear() and ims_ipsec_sa_count() ---- */
static void reset(const char *sad, const char *spd)
{
    g_trace[0] = '\0';
    g_written[0] = '\0';
    g_sad_text = sad;
    g_spd_text = spd;
    g_write_ret = 0;
    g_spawn_ret = 0;
}

/* setkey's output holds the keys: none of it may reach the log, the command file or an argv. */
static void no_keys(void)
{
    const char *keys[] = {"aes-cbc", "hmac-sha1", "00112233", "ccddeeff", "08090a0b", "10111213"};
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++)
        assert(!strstr(g_trace, keys[i]) && !strstr(g_written, keys[i]));
}

static void test_clear(void)
{
    reset(SAD_FIXTURE, SPD_FIXTURE);
    assert(ims_ipsec_clear() == 2);
    EXPECT_STR(g_trace, CAPTURES "write " CMDS " 0600\n"
                                 "spawn [/sbin/setkey][-f][" CMDS "] log=(null)\n"
                                 "unlink " CMDS "\n"
                                 "log [BBE] IPSEC_SA: 2 stale entries removed\n");
    EXPECT_STR(g_written, DEL_FIXTURE SPDDEL_FIXTURE);
    no_keys();
}

static void test_clear_spawn_fails(void)
{
    reset(SAD_FIXTURE, SPD_FIXTURE);
    g_spawn_ret = -1;
    assert(ims_ipsec_clear() == -1);
    EXPECT_STR(g_trace, CAPTURES "write " CMDS " 0600\n"
                                 "spawn [/sbin/setkey][-f][" CMDS "] log=(null)\n"
                                 "unlink " CMDS "\n"
                                 "log [BBE] IPSEC_SA: could not remove stale entries\n");
    no_keys();
}

static void test_clear_write_fails(void)
{
    reset(SAD_FIXTURE, SPD_FIXTURE);
    g_write_ret = -1;
    assert(ims_ipsec_clear() == -1);
    EXPECT_STR(g_trace, CAPTURES "write " CMDS " 0600\n"
                                 "unlink " CMDS "\n"
                                 "log [BBE] IPSEC_SA: could not remove stale entries\n");
    no_keys();
}

static void test_clear_nothing(void)
{
    reset(SA_TUNNEL, SP_TUNNEL);
    assert(ims_ipsec_clear() == 0);
    EXPECT_STR(g_trace, CAPTURES);
    reset("No SAD entries.\n", "No SPD entries.\n");
    assert(ims_ipsec_clear() == 0);
    EXPECT_STR(g_trace, CAPTURES);
}

static void test_clear_capture_fails(void)
{
    reset(NULL, SPD_FIXTURE);
    assert(ims_ipsec_clear() == -1);
    EXPECT_STR(g_trace, "capture /sbin/setkey -D 2>/dev/null\n");

    /* The SPD unreadable: the SAs alone. */
    reset(SAD_FIXTURE, NULL);
    assert(ims_ipsec_clear() == 1);
    EXPECT_STR(g_written, DEL_FIXTURE);
    EXPECT_STR(g_trace, CAPTURES "write " CMDS " 0600\n"
                                 "spawn [/sbin/setkey][-f][" CMDS "] log=(null)\n"
                                 "unlink " CMDS "\n"
                                 "log [BBE] IPSEC_SA: 1 stale entries removed\n");
    no_keys();
}

static void test_clear_too_many(void)
{
    static char sad[32000];
    size_t used = 0;
    for (int i = 0; i < 180; i++)
        used += snprintf(sad + used, sizeof(sad) - used,
                         "2001:db8:aaaa:bbbb:cccc:dddd:eeee:%04x 2001:db8:aaaa:bbbb:cccc:dddd:ffff:%04x \n"
                         "\tesp mode=transport spi=%d(0x%08x) reqid=1(0x00000001)\n",
                         i, i, 4096 + i, 4096 + i);
    assert(used < sizeof(sad) - 1);
    reset(sad, "");
    assert(ims_ipsec_clear() == -1);
    EXPECT_STR(g_trace, CAPTURES "log [BBE] IPSEC_SA: too many entries to remove\n");
}

static void test_count(void)
{
    reset(SAD_FIXTURE, NULL); /* one tunnel-mode and one transport-mode SA: both count */
    assert(ims_ipsec_sa_count() == 2);
    EXPECT_STR(g_trace, "capture /sbin/setkey -D 2>/dev/null\n");
    reset(SA_TRANSPORT SA_TUNNEL SA_TRANSPORT SA_TRANSPORT, NULL);
    assert(ims_ipsec_sa_count() == 4);
    reset("No SAD entries.\n", NULL);
    assert(ims_ipsec_sa_count() == 0);
    reset(NULL, NULL);
    assert(ims_ipsec_sa_count() == -1);
    no_keys();
}

int main(void)
{
    test_fixture();
    test_empty();
    test_tunnel_only();
    test_mix();
    test_truncated();
    test_bad_words();
    test_long_lines();
    test_small_out();
    test_spd_directions();
    test_clear();
    test_clear_spawn_fails();
    test_clear_write_fails();
    test_clear_nothing();
    test_clear_capture_fails();
    test_clear_too_many();
    test_count();
    puts("test_ims_ipsec: OK");
    return 0;
}
