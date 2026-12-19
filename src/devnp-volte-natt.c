/* io-pkt module (mount -T io-pkt -o natt) that keeps SIP IPsec working inside a NAT-T ePDG tunnel.
 *
 * udp_input tags every ESP-in-UDP packet with its NAT-T ports (mbuf tag 0x19) and nothing removes the tag.
 * After the ePDG tunnel is decapsulated, the inner SIP-ESP packet still carries 4500/4500, so its SA lookup
 * (key_allocsa) also compares ports and finds no SA: "esp packets with no SA", and the P-CSCF's replies to
 * the protected REGISTER are dropped (Vodafone UA behind a home NAT). Input hooks run before ESP dispatch, on
 * decapsulated packets too (io-pkt runs with pfil_ipsec), while an outer packet only gets its tag later, in
 * udp_input, so dropping every tag seen here touches only packets that already left their tunnel.
 *
 * Its own file, not an option of devnp-volte-swcrypto.so: io-pkt keeps a loaded module until reboot, so a new
 * option in a file it already loaded would not be seen.
 *
 * It also takes IPsec crypto away from the stock provider (devnp-sbgse_drv + libhuapi + libsbgse56), which runs
 * synchronously on the request's io-pkt stack (4864 bytes) and needs 2136 bytes of it: it draws every CBC IV from a
 * SHA-512 DRBG (hu_RngGetBytes, 2008 of those bytes). A packet for the ePDG tunnel passes three ip6_output frames
 * (socket, alias interface, ipsec interface) before ESP, so with the provider on top the stack overran by 64 bytes on
 * a UDP send and by about 480 on an IPv6 address ioctl: io-pkt panicked "blown stack" (three cores, 2.51-62 to -64).
 * io-pkt's own provider (swcr, devnp-volte-swcrypto.so enable) needs 1216 to 1320 bytes for the same packet, which
 * leaves 336 to 440 bytes on the deepest path seen. Figures and offsets: re/findings/static-review.md.
 * crypto_newsession prefers any non-software driver,
 * and crypto_support cannot ask for software only (a negative value matches no driver: 2.51-65 broke every
 * session), so every other driver gives up the algorithms swcr has. New sessions then land on swcr; a live session
 * whose driver lost all its algorithms is re-created by crypto_dispatch (hard 0) and its ESP/AH callback re-sends
 * it on EAGAIN. Only when swcr is registered, and only its algorithms. Nothing is undone until a reboot, and the
 * emptied stock driver never comes back: from then on a session needs swcr, and without it every new SA is refused
 * with EINVAL (seen as iked's "Error pfkey [22]").
 *
 * Mount option natt-iv does it another way and leaves the driver table alone: the stock driver keeps its work but
 * takes its CBC IVs from io-pkt's arc4randbytes (what swcr uses) instead of the DRBG, by changing one word of its
 * own import table. Its deepest part is then the HMAC pass (672 bytes), which leaves about 980 bytes on the deepest
 * path seen, and no session can be left without a provider. The depth of the driver's AES call itself is not
 * measured. If the driver is not the build this was read from, nothing is written and the algorithms are moved to
 * swcr as with plain natt. Option iv-status changes nothing: 0 when the driver takes its IVs from here.
 *
 * The hook also lowers the MSS in TCP SYNs that came through IPsec (IPv4). io-pkt ties an accepted connection to the
 * interface its packet arrived on (syn_cache_get), which for a tunnel over Wi-Fi is bcm0, so tcp_output sizes segments
 * for 1500 bytes, and the ESP packet made of one no longer fits the tunnel's 1300: with DF set it is dropped
 * ("datagrams that can't be fragmented"). On Beeline RU the phone's 180 to every incoming call was lost that way, three
 * tries each, and the network moved the call to 2G (2026-12-20). The peer's MSS is the other limit tcp_output obeys. */
#include <stddef.h>
#include <stdint.h>
#include <errno.h>
#include <string.h>
#ifdef __QNXNTO__
#include <sys/link.h>
#endif

/* The start of io-pkt's mbuf, as m_pullup reads it (same offsets in the Passport's and the Classic's build). */
struct mbuf {
    struct mbuf *next, *nextpkt;
    unsigned char *data;
    void *owner;
    int len, flags;
};
struct ifnet;
struct m_tag;
struct pfil_head;
extern struct pfil_head *pfil_head_get(int type, unsigned long af);
extern int pfil_add_hook(int (*hook)(void *, struct mbuf **, struct ifnet *, int, unsigned), void *arg, int flags,
                         struct pfil_head *head);
extern struct m_tag *m_tag_find(struct mbuf *m, int type, struct m_tag *start);
extern void m_tag_delete(struct mbuf *m, struct m_tag *tag);
extern struct mbuf *m_pullup(struct mbuf *m, int len);
/* Weak: an io-pkt without them (none known; the MSM8960 builds are not checked) still gets the NAT-T fix. */
extern int swcr_id __attribute__((weak));
extern int crypto_unregister(uint32_t driverid, int alg) __attribute__((weak));
extern void arc4randbytes(void *buf, size_t len) __attribute__((weak));

/* Values as BB10's own lsm-pf-v6.so passes them. */
#define PFIL_TYPE_AF 1
#define PFIL_IN 1
#define AF_INET_QNX 2
#define AF_INET6_QNX 24
#define PACKET_TAG_IPSEC_NAT_T_PORTS 0x19
#define PACKET_TAG_IPSEC_IN_DONE 0x11

/* 1300 (the tunnel) - 40 (IP and TCP headers) - 57 (ESP at its largest: header 8, IV 16, padding 15, trailer 2, MAC 16) */
#define TUNNEL_MSS 1200

static unsigned get16(const unsigned char *p) { return (unsigned)p[0] << 8 | p[1]; }
static void put16(unsigned char *p, unsigned v) { p[0] = (unsigned char)(v >> 8); p[1] = (unsigned char)v; }

/* tcp: a whole TCP header of len bytes. Lowers an MSS option above TUNNEL_MSS and corrects the checksum (RFC 1624). */
static void clamp_mss(unsigned char *tcp, int len)
{
    int i = 20;
    while (i < len && tcp[i] != 0) {
        int size = tcp[i] == 1 ? 1 : i + 1 < len ? tcp[i + 1] : 0;
        if (size < 1 || (tcp[i] != 1 && size < 2) || i + size > len) return;
        if (tcp[i] == 2 && size == 4) {
            unsigned old = get16(tcp + i + 2), new = TUNNEL_MSS;
            uint32_t sum;
            if (old <= TUNNEL_MSS) return;
            put16(tcp + i + 2, new);
            if (i & 1) { /* the value spans two checksum words: its bytes count swapped */
                old = (old >> 8 | old << 8) & 0xffff;
                new = (new >> 8 | new << 8) & 0xffff;
            }
            sum = (~get16(tcp + 16) & 0xffff) + (~old & 0xffff) + new;
            sum = (sum & 0xffff) + (sum >> 16);
            sum = (sum & 0xffff) + (sum >> 16);
            put16(tcp + 16, ~sum & 0xffff);
            return;
        }
        i += size;
    }
}

/* ip_input has checked the IP header, and passes it in network byte order. A packet m_pullup frees leaves *mp NULL,
   which ip_input takes as dropped. */
static void clamp_syn(struct mbuf **mp)
{
    struct mbuf *m = *mp;
    unsigned char *ip = m->data;
    int hlen, tcplen;

    if (m->len < 20 || ip[0] >> 4 != 4 || ip[9] != 6 || (get16(ip + 6) & 0x3fff) != 0) return; /* IPv4, TCP, whole */
    hlen = (ip[0] & 15) * 4;
    if (hlen < 20 || (int)get16(ip + 2) < hlen + 20 || m_tag_find(m, PACKET_TAG_IPSEC_IN_DONE, NULL) == NULL) return;
    if (m->len < hlen + 20 && (m = *mp = m_pullup(m, hlen + 20)) == NULL) return;
    ip = m->data;
    if (!(ip[hlen + 13] & 2)) return; /* not a SYN */
    tcplen = (ip[hlen + 12] >> 4) * 4;
    if (tcplen <= 20 || (int)get16(ip + 2) < hlen + tcplen) return;
    if (m->len < hlen + tcplen && (m = *mp = m_pullup(m, hlen + tcplen)) == NULL) return;
    clamp_mss(m->data + hlen, tcplen);
}

static int input_hook(void *arg, struct mbuf **mp, struct ifnet *ifp, int dir, unsigned fib)
{
    struct m_tag *tag;
    (void)arg;
    (void)ifp;
    (void)dir;
    (void)fib;
    if (*mp != NULL && (tag = m_tag_find(*mp, PACKET_TAG_IPSEC_NAT_T_PORTS, NULL)) != NULL)
        m_tag_delete(*mp, tag);
    if (*mp != NULL)
        clamp_syn(mp);
    return 0;
}

/* A second mount finds the hook already there (EEXIST): that is success. */
static int add_hook(unsigned long af)
{
    struct pfil_head *head = pfil_head_get(PFIL_TYPE_AF, af);
    int result;
    if (head == NULL) return ENODEV;
    result = pfil_add_hook(input_hook, NULL, PFIL_IN, head);
    return result == EEXIST ? 0 : result;
}

/* The algorithms swcryptoattach registers, in its order (CRYPTO_* numbers of BB10's io-pkt). */
static const int swcr_algs[] = {1, 2, 3, 4, 5, 27, 29, 33, 17, 6, 7, 15, 20, 21, 8, 16, 9, 10, 13, 14, 11, 19, 30, 31, 32, 18};
#define MAX_DRIVER_ID 32 /* crypto_unregister answers EINVAL past the driver table */

static void move_crypto_to_swcr(void)
{
    uint32_t id;
    unsigned i;
    if (&swcr_id == NULL || crypto_unregister == NULL || swcr_id < 0) return;
    for (id = 0; id < MAX_DRIVER_ID; id++) {
        if ((int)id == swcr_id) continue;
        for (i = 0; i < sizeof(swcr_algs) / sizeof(swcr_algs[0]); i++)
            (void)crypto_unregister(id, swcr_algs[i]); /* EINVAL: no such driver or algorithm */
    }
}

/* devnp-sbgse_drv.so as shipped on the Passport and the Classic (33600 bytes). cry_aescbc_encrypt and
   cry_descbc_encrypt each fetch one IV with hu_RngGetBytes(rng, length, buffer, context), 0 = success, through the
   import slot at 0x808c; nothing else in the driver calls it. The two call sites, up to and including the call: */
#define DRV_NAME "devnp-sbgse_drv.so"
#define DRV_RNG_SLOT 0x808c
#define DRV_AES_IV 0x1bfc
#define DRV_DES_IV 0x2fba
static const unsigned char drv_aes_iv[] = {0x10, 0x21, 0x5a, 0x46, 0xd3, 0xf8, 0xc4, 0x03, 0x53, 0x46, 0xff, 0xf7, 0x7a, 0xec};
static const unsigned char drv_des_iv[] = {0x08, 0x21, 0x5a, 0x46, 0xd3, 0xf8, 0xc4, 0x03, 0x53, 0x46, 0xfe, 0xf7, 0x9a, 0xea};

static int iv_bytes(void *rng, size_t len, unsigned char *buf, void *context)
{
    (void)rng;
    (void)context;
    arc4randbytes(buf, len);
    return 0;
}

static int iv_redirected(const unsigned char *base)
{
    return *(const uint32_t *)(base + DRV_RNG_SLOT) == (uint32_t)(uintptr_t)iv_bytes;
}

/* Writes the slot only when both call sites are the ones read; one aligned word, and requests run one at a time. */
static int iv_redirect(unsigned char *base)
{
    if (memcmp(base + DRV_AES_IV, drv_aes_iv, sizeof(drv_aes_iv)) != 0 ||
        memcmp(base + DRV_DES_IV, drv_des_iv, sizeof(drv_des_iv)) != 0)
        return ENOTSUP;
    *(uint32_t *)(base + DRV_RNG_SLOT) = (uint32_t)(uintptr_t)iv_bytes;
    return 0;
}

#ifdef __QNXNTO__
/* 1 when [off, off + len) lies in a loaded segment of the object that has all of flags. */
static int in_segment(const struct dl_phdr_info *info, uint32_t off, uint32_t len, uint32_t flags)
{
    int i;
    for (i = 0; i < info->dlpi_phnum; i++) {
        const Elf32_Phdr *ph = &info->dlpi_phdr[i];
        if (ph->p_type == PT_LOAD && (ph->p_flags & flags) == flags && ph->p_vaddr <= off &&
            off + len <= ph->p_vaddr + ph->p_memsz)
            return 1;
    }
    return 0;
}

/* Finds the driver among io-pkt's loaded objects; every address the redirect touches must be mapped as expected. */
static int find_driver(const struct dl_phdr_info *info, size_t size, void *found)
{
    size_t n = info->dlpi_name ? strlen(info->dlpi_name) : 0;
    (void)size;
    if (n < sizeof(DRV_NAME) - 1 || strcmp(info->dlpi_name + n - (sizeof(DRV_NAME) - 1), DRV_NAME) != 0) return 0;
    if (in_segment(info, DRV_AES_IV, sizeof(drv_aes_iv), PF_R) && in_segment(info, DRV_DES_IV, sizeof(drv_des_iv), PF_R) &&
        in_segment(info, DRV_RNG_SLOT, 4, PF_R | PF_W))
        *(unsigned char **)found = (unsigned char *)info->dlpi_addr;
    return 1;
}

static unsigned char *driver_base(void)
{
    unsigned char *base = NULL;
    dl_iterate_phdr(find_driver, &base);
    return base;
}
#else
static unsigned char *driver_base(void) { return NULL; }
#endif

static int use_own_iv(void)
{
    unsigned char *base = arc4randbytes != NULL ? driver_base() : NULL;
    return base != NULL ? iv_redirect(base) : ENODEV;
}

static int natt_entry(void *handle, void *self, char *options)
{
    int result, own_iv;
    (void)handle;
    (void)self;
    if (!options) return EINVAL;
    if (strcmp(options, "iv-status") == 0) {
        unsigned char *base = driver_base();
        return base != NULL && iv_redirected(base) ? 0 : ENODEV;
    }
    own_iv = strcmp(options, "natt-iv") == 0;
    if (!own_iv && strcmp(options, "natt") != 0) return EINVAL;
    result = add_hook(AF_INET6_QNX);
    if (result == 0) result = add_hook(AF_INET_QNX);
    if (result == 0 && (!own_iv || use_own_iv() != 0)) move_crypto_to_swcr();
    return result;
}

struct {
    uint32_t version;
    uint32_t flags;
    int (*entry)(void *, void *, char *);
} iopkt_drvr_entry = {1, 0, natt_entry};
