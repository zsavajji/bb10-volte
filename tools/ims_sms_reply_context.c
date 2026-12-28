/* Short-lived correlation of incoming RP-DATA with its RP reply. */
extern int ims_sms_clock(unsigned id, void *timespec);
extern void *ims_sms_message(void *request);
extern int ims_sms_header_count(void *msg, const char *name);
extern const char *const *ims_sms_get_header(void *msg, const char *name,
                                             unsigned index);
extern unsigned ims_sms_string_size(const char *const *string);
extern int ims_sms_mutex_init(void *mutex, const void *attr);
extern int ims_sms_mutex_lock(void *mutex);
extern int ims_sms_mutex_unlock(void *mutex);

#define SLOTS 8u
#define LIMIT 192u
#define LIFETIME 45u

struct reply_context {
    char call_id[LIMIT];
    char gateway[LIMIT];
};

struct slot {
    void *manager;
    unsigned seconds;
    unsigned reference;
    unsigned state; /* 0 empty, 1 valid, 2 ambiguous */
    struct reply_context value;
};

static struct slot slots[SLOTS];
static unsigned mutex[2];
static unsigned mutex_state;

static int lock_cache(void)
{
    if (__atomic_load_n(&mutex_state, __ATOMIC_ACQUIRE) != 2u) {
        unsigned uninitialized = 0;
        if (!__atomic_compare_exchange_n(&mutex_state, &uninitialized, 1u, 0,
                                         __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            return uninitialized == 2u && ims_sms_mutex_lock(mutex) == 0;
        int ready = ims_sms_mutex_init(mutex, 0) == 0;
        __atomic_store_n(&mutex_state, ready ? 2u : 0u, __ATOMIC_RELEASE);
        if (!ready)
            return 0;
    }
    return ims_sms_mutex_lock(mutex) == 0;
}

static void unlock_cache(void)
{
    ims_sms_mutex_unlock(mutex);
}

static int header(void *msg, const char *name, const char **data, unsigned *size)
{
    const char *const *s;
    if (!msg || ims_sms_header_count(msg, name) != 1)
        return 0;
    s = ims_sms_get_header(msg, name, 0);
    if (!s || !*s)
        return 0;
    *size = ims_sms_string_size(s);
    *data = *s;
    return *size != 0;
}

static int forbidden(unsigned char c)
{
    return c <= 32u || c == 127u || c == '<' || c == '>' || c == ',';
}

static int copy_token(char *out, const char *s, unsigned n)
{
    unsigned i;
    if (!n || n >= LIMIT)
        return 0;
    for (i = 0; i < n; ++i) {
        if (forbidden((unsigned char)s[i]))
            return 0;
        out[i] = s[i];
    }
    out[n] = 0;
    return 1;
}

static int copy_gateway(char *out, const char *s, unsigned n)
{
    unsigned start = 0, end = n, i, left = n, right = n;
    /* Bound all reads, including the display name and trailing parameters. */
    if (!n || n > 1024u)
        return 0;
    for (i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c < 32u || c == 127u)
            return 0;
        if (c == '<') {
            if (left != n || right != n)
                return 0;
            left = i;
        } else if (c == '>') {
            if (left == n || right != n)
                return 0;
            right = i;
        } else if (c == ',') {
            return 0;
        }
    }
    if (left != n) {
        if (right == n)
            return 0;
        start = left + 1u;
        end = right;
    } else {
        while (start < end && s[start] == ' ')
            ++start;
        while (end > start && s[end - 1u] == ' ')
            --end;
    }
    if (end - start < 5u ||
        s[start] != 's' || s[start + 1u] != 'i' || s[start + 2u] != 'p')
        return 0;
    if (s[start + 3u] != ':' &&
        (end - start < 6u || s[start + 3u] != 's' || s[start + 4u] != ':'))
        return 0;
    return copy_token(out, s + start, end - start);
}

static int equal(const char *a, const char *b)
{
    unsigned i;
    for (i = 0; i < LIMIT; ++i) {
        if (a[i] != b[i])
            return 0;
        if (!a[i])
            return 1;
    }
    return 0;
}

static void copy_context(struct reply_context *dst, const struct reply_context *src)
{
    unsigned i;
    for (i = 0; i < sizeof(*dst); ++i)
        ((char *)dst)[i] = ((const char *)src)[i];
}

/* A silent text (Type 0, TP-PID 0x40) must be acknowledged and not shown. qct_rrm discards it on the cellular path only.
 * Announce a user data header longer than the text: qct_rrm still acknowledges it, and cellular-services then drops
 * it ("insane user data header length"). RPDU: 1, reference, two addresses with a length byte, TPDU length, TPDU.
 */
static void hide_silent(unsigned char *p, const unsigned char *end)
{
    unsigned char *tpdu = p + 2;
    tpdu += tpdu[0] + 1u;
    if (tpdu >= end)
        return;
    tpdu += tpdu[0] + 2u;
    if (tpdu + 1 >= end)
        return;
    p = tpdu + 3 + (tpdu[1] + 1u) / 2u;            /* TP-PID, TP-DCS, 7 bytes of time, length, text */
    if (p + 9 >= end || (tpdu[0] & 3u) || p[0] != 0x40u)
        return;
    tpdu[0] |= 0x40u;
    p[1] = 4;                                      /* 8-bit data: lengths count bytes */
    if (p + 10 < end)
        p[10] = 0xff;
}

void ims_sms_remember(void *manager, unsigned char *pdu, unsigned size,
                      void *request)
{
    struct reply_context value;
    unsigned time[2], i, free_slot = SLOTS, found = SLOTS;
    const char *s;
    unsigned n;
    void *msg;
    int valid, timed;
    if (size < 2u || pdu[0] != 1u || !lock_cache())
        return;
    hide_silent(pdu, pdu + size);
    msg = ims_sms_message(request);
    valid = header(msg, "Call-ID", &s, &n) && copy_token(value.call_id, s, n);
    if (valid)
        valid = header(msg, "P-Asserted-Identity", &s, &n) &&
                copy_gateway(value.gateway, s, n);
    timed = ims_sms_clock(2u, time) == 0;
    for (i = 0; i < SLOTS; ++i) {
        if (slots[i].state && timed &&
            (unsigned)(time[0] - slots[i].seconds) >= LIFETIME)
            slots[i].state = 0;
        if (slots[i].state && slots[i].manager == manager &&
            slots[i].reference == pdu[1])
            found = i;
        if (!slots[i].state && free_slot == SLOTS)
            free_slot = i;
    }
    if (found != SLOTS) {
        struct slot *slot = &slots[found];
        if (!valid || !timed) {
            /* Preserve a tombstone so malformed duplicates cannot revive it. */
            slot->state = 2;
        } else if (slot->state == 2 || !equal(slot->value.call_id, value.call_id) ||
                   !equal(slot->value.gateway, value.gateway)) {
            slot->state = 2;
            slot->seconds = time[0];
        } else {
            slot->seconds = time[0];
        }
    } else if (timed && free_slot != SLOTS) {
        struct slot *slot = &slots[free_slot];
        slot->manager = manager;
        slot->reference = pdu[1];
        slot->seconds = time[0];
        slot->state = valid ? 1u : 2u;
        copy_context(&slot->value, &value);
    }
    unlock_cache();
}

int ims_sms_take(void *manager, const unsigned char *pdu, unsigned size,
                 void *reply)
{
    unsigned time[2], i;
    int result = 0;
    if (!manager || !pdu || size < 2u ||
        (pdu[0] != 2u && pdu[0] != 4u) || ims_sms_clock(2u, time) != 0)
        return 0;
    if (!lock_cache())
        return 0;
    for (i = 0; i < SLOTS; ++i) {
        struct slot *slot = &slots[i];
        if (slot->state && (unsigned)(time[0] - slot->seconds) >= LIFETIME)
            slot->state = 0;
        if (slot->state && slot->manager == manager && slot->reference == pdu[1]) {
            if (slot->state == 1) {
                copy_context(reply, &slot->value);
                slot->state = 0;
                result = 1;
            }
            break;
        }
    }
    unlock_cache();
    return result;
}
