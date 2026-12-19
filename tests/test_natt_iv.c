/* Run with `make test`. The IV redirect of devnp-volte-natt.c: it writes the stock driver's import slot only when
 * both call sites are the ones it was read from. Uses the real driver file when re/passport has it. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct mbuf;
struct mbuf *m_pullup(struct mbuf *m, int len);
struct ifnet;
struct m_tag;
struct pfil_head;
struct pfil_head *pfil_head_get(int type, unsigned long af) { (void)type; (void)af; return NULL; }
int pfil_add_hook(int (*hook)(void *, struct mbuf **, struct ifnet *, int, unsigned), void *arg, int flags,
                  struct pfil_head *head) { (void)hook; (void)arg; (void)flags; (void)head; return 0; }
static int g_ipsec; /* the packet came through IPsec */
struct m_tag *m_tag_find(struct mbuf *m, int type, struct m_tag *start)
{
    (void)m; (void)start;
    return type == 0x11 && g_ipsec ? (struct m_tag *)&g_ipsec : NULL;
}
void m_tag_delete(struct mbuf *m, struct m_tag *tag) { (void)m; (void)tag; }
int swcr_id = -1;
int crypto_unregister(uint32_t driverid, int alg) { (void)driverid; (void)alg; return 22; }
void arc4randbytes(void *buf, size_t len) { memset(buf, 0xa5, len); }

#include "../src/devnp-volte-natt.c"

static int g_pullups, g_pullup_fails;
struct mbuf *m_pullup(struct mbuf *m, int len)
{
    g_pullups++;
    if (g_pullup_fails) return NULL;
    assert(m->len < len);
    m->len = len; /* the test's packets are contiguous: only the length says otherwise */
    return m;
}

/* The TCP checksum over pseudo header and header, 0xffff when right. */
static unsigned tcp_sum(const unsigned char *ip, int tcplen)
{
    uint32_t sum = 6 + (uint32_t)tcplen;
    for (int i = 12; i < 20; i += 2) sum += get16(ip + i);
    for (int i = 0; i < tcplen; i += 2) sum += get16(ip + 20 + i);
    while (sum >> 16) sum = (sum & 0xffff) + (sum >> 16);
    return sum;
}

/* A SYN from 192.0.2.90:9950 with these options (length a multiple of 4), its checksum right. */
static int make_syn(unsigned char *ip, const unsigned char *opts, int optlen)
{
    static const unsigned char addr[8] = {192, 0, 2, 90, 203, 0, 113, 5};
    int tcplen = 20 + optlen;
    memset(ip, 0, 80);
    ip[0] = 0x45; put16(ip + 2, 20 + tcplen); ip[6] = 0x40; ip[8] = 60; ip[9] = 6;
    memcpy(ip + 12, addr, 8);
    put16(ip + 20, 9950); put16(ip + 22, 50008); ip[24] = 0x5a;
    ip[32] = (unsigned char)(tcplen / 4 << 4); ip[33] = 2; put16(ip + 34, 28960);
    memcpy(ip + 40, opts, optlen);
    put16(ip + 36, ~tcp_sum(ip, tcplen) & 0xffff);
    assert(tcp_sum(ip, tcplen) == 0xffff);
    return 20 + tcplen;
}

/* Runs the hook; returns 1 when it changed the packet. */
static int run_hook(unsigned char *ip, int len)
{
    unsigned char before[80];
    struct mbuf m = {0}, *mp = &m;
    memcpy(before, ip, 80);
    m.data = ip;
    m.len = len;
    assert(input_hook(NULL, &mp, NULL, 1, 0) == 0);
    return memcmp(before, ip, 80) != 0;
}

static void test_mss(void)
{
    /* MSS 1340 + NOP NOP SACK; then an option that leaves the MSS value at an odd offset; then unusual lists */
    static const unsigned char usual[] = {2, 4, 0x05, 0x3c, 1, 1, 4, 2};
    static const unsigned char odd[] = {1, 2, 4, 0x05, 0x3c, 1, 1, 0};
    static const unsigned char small[] = {2, 4, 0x04, 0xb0}, none[] = {1, 1, 1, 1}, ended[] = {0, 2, 4, 0x05, 0xb4, 0, 0, 0};
    static const unsigned char zero_len[] = {8, 0, 2, 4, 5, 0xb4, 0, 0}, too_long[] = {3, 40, 2, 4}, cut[] = {1, 1, 1, 2};
    unsigned char ip[80];
    int len;

    g_ipsec = 1;
    len = make_syn(ip, usual, 8);
    assert(run_hook(ip, len) && get16(ip + 42) == 1200 && tcp_sum(ip, 28) == 0xffff);
    len = make_syn(ip, odd, 8);
    assert(run_hook(ip, len) && get16(ip + 43) == 1200 && tcp_sum(ip, 28) == 0xffff);
    assert(!run_hook(ip, len)); /* again: nothing left to lower */

    len = make_syn(ip, small, 4); assert(!run_hook(ip, len));
    len = make_syn(ip, none, 4); assert(!run_hook(ip, len));
    len = make_syn(ip, ended, 8); assert(!run_hook(ip, len));
    len = make_syn(ip, zero_len, 8); assert(!run_hook(ip, len));
    len = make_syn(ip, too_long, 4); assert(!run_hook(ip, len));
    len = make_syn(ip, cut, 4); assert(!run_hook(ip, len));

    /* Every MSS, so every carry of the checksum */
    for (unsigned mss = 1201; mss < 65536; mss++) {
        unsigned char o[8] = {2, 4, (unsigned char)(mss >> 8), (unsigned char)mss, 1, 1, 4, 2};
        len = make_syn(ip, o, 8);
        assert(run_hook(ip, len) && get16(ip + 42) == 1200 && tcp_sum(ip, 28) == 0xffff);
    }

    /* Left alone: not from IPsec, not a SYN, UDP, IPv6, a fragment, an IP length shorter than the header */
    g_ipsec = 0; len = make_syn(ip, usual, 8); assert(!run_hook(ip, len)); g_ipsec = 1;
    len = make_syn(ip, usual, 8); ip[33] = 0x10; assert(!run_hook(ip, len));
    len = make_syn(ip, usual, 8); ip[9] = 17; assert(!run_hook(ip, len));
    len = make_syn(ip, usual, 8); ip[0] = 0x65; assert(!run_hook(ip, len));
    len = make_syn(ip, usual, 8); ip[6] = 0x20; assert(!run_hook(ip, len));
    len = make_syn(ip, usual, 8); put16(ip + 2, 44); assert(!run_hook(ip, len));
    assert(g_pullups == 0);

    /* The header split over two mbufs, and no memory to join it: the packet is gone, not touched */
    len = make_syn(ip, usual, 8);
    assert(run_hook(ip, 20) && g_pullups == 2 && get16(ip + 42) == 1200 && tcp_sum(ip, 28) == 0xffff);
    struct mbuf m = {0}, *mp = &m;
    g_pullup_fails = 1;
    make_syn(ip, usual, 8);
    m.data = ip;
    m.len = 20;
    assert(input_hook(NULL, &mp, NULL, 1, 0) == 0 && mp == NULL);
    mp = NULL;
    assert(input_hook(NULL, &mp, NULL, 1, 0) == 0);
}

#define DRIVER "re/passport/devnp-sbgse_drv.so"
#define IMAGE 0x9000
#define LAZY_STUB 0x1368 /* what the file holds in the slot before the first call */

static unsigned char *synthetic(void)
{
    unsigned char *image = calloc(1, IMAGE);
    uint32_t stub = LAZY_STUB;
    assert(image);
    memcpy(image + DRV_AES_IV, drv_aes_iv, sizeof(drv_aes_iv));
    memcpy(image + DRV_DES_IV, drv_des_iv, sizeof(drv_des_iv));
    memcpy(image + DRV_RNG_SLOT, &stub, 4);
    return image;
}

static uint32_t slot(const unsigned char *image)
{
    uint32_t v;
    memcpy(&v, image + DRV_RNG_SLOT, 4);
    return v;
}

int main(void)
{
    unsigned char iv[16] = {0};
    unsigned char *image = synthetic();

    test_mss();

    /* Both call sites match: the slot now leads to iv_bytes */
    assert(!iv_redirected(image));
    assert(iv_redirect(image) == 0);
    assert(slot(image) == (uint32_t)(uintptr_t)iv_bytes && iv_redirected(image));
    /* hu_RngGetBytes(rng, length, buffer, context): fills length bytes, 0 = success */
    assert(iv_bytes(NULL, 8, iv, NULL) == 0);
    assert(iv[0] == 0xa5 && iv[7] == 0xa5 && iv[8] == 0);
    free(image);

    /* Another build of the driver: one byte off at either site and nothing is written */
    image = synthetic();
    image[DRV_DES_IV + 12] ^= 1;
    assert(iv_redirect(image) == ENOTSUP && slot(image) == LAZY_STUB);
    image[DRV_DES_IV + 12] ^= 1;
    image[DRV_AES_IV] = 0x20; /* a 32-byte request */
    assert(iv_redirect(image) == ENOTSUP && slot(image) == LAZY_STUB);
    free(image);

    /* Options: unknown ones refused, the status probe finds no driver on the host */
    assert(natt_entry(NULL, NULL, NULL) == EINVAL && natt_entry(NULL, NULL, "bogus") == EINVAL);
    assert(natt_entry(NULL, NULL, "iv-status") == ENODEV);

    /* The shipped driver, laid out as loaded: text at 0, data from file offset 0x6f1c at 0x7f1c */
    FILE *f = fopen(DRIVER, "rb");
    if (!f) {
        printf("natt iv tests passed (no %s, real driver not checked)\n", DRIVER);
        return 0;
    }
    image = calloc(1, IMAGE);
    assert(image && fread(image, 1, 0x61a0, f) == 0x61a0);
    assert(fseek(f, 0x6f1c, SEEK_SET) == 0 && fread(image + 0x7f1c, 1, 0x254, f) == 0x254);
    fclose(f);
    assert(slot(image) == LAZY_STUB);
    assert(iv_redirect(image) == 0 && iv_redirected(image));
    free(image);
    printf("natt iv tests passed\n");
    return 0;
}
