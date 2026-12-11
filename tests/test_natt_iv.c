/* Run with `make test`. The IV redirect of devnp-volte-natt.c: it writes the stock driver's import slot only when
 * both call sites are the ones it was read from. Uses the real driver file when re/passport has it. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct mbuf;
struct ifnet;
struct m_tag;
struct pfil_head;
struct pfil_head *pfil_head_get(int type, unsigned long af) { (void)type; (void)af; return NULL; }
int pfil_add_hook(int (*hook)(void *, struct mbuf **, struct ifnet *, int, unsigned), void *arg, int flags,
                  struct pfil_head *head) { (void)hook; (void)arg; (void)flags; (void)head; return 0; }
struct m_tag *m_tag_find(struct mbuf *m, int type, struct m_tag *start) { (void)m; (void)type; (void)start; return NULL; }
void m_tag_delete(struct mbuf *m, struct m_tag *tag) { (void)m; (void)tag; }
int swcr_id = -1;
int crypto_unregister(uint32_t driverid, int alg) { (void)driverid; (void)alg; return 22; }
void arc4randbytes(void *buf, size_t len) { memset(buf, 0xa5, len); }

#include "../src/devnp-volte-natt.c"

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
