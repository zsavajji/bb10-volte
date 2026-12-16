/* Host test for src/modem_log.c: frames built here, with the bytes of a real VoLTE call's bearer messages. */
#include <assert.h>
#include <stdlib.h>

#include "../src/modem_log.c"

static char g_out[4096];

static void put_packet(FILE *f, int code, const uint8_t *msg, size_t len, int break_crc)
{
    uint8_t p[300] = {0x10, 0};
    uint64_t t = ((1765905333905ULL - GPS_EPOCH * 1000ULL) * 4 / 5) << 16; /* 2025-12-16 17:15:33.905 UTC */
    size_t n = HEAD + ESM_HEAD + len, i;

    p[6] = (uint8_t)code;
    p[7] = (uint8_t)(code >> 8);
    for (i = 0; i < 8; i++)
        p[8 + i] = (uint8_t)(t >> (8 * i));
    memcpy(p + HEAD + ESM_HEAD, msg, len);
    uint16_t crc = crc16(p, n) ^ (break_crc ? 1 : 0);
    p[n++] = (uint8_t)crc;
    p[n++] = (uint8_t)(crc >> 8);
    for (i = 0; i < n; i++)
    {
        if (p[i] == 0x7e || p[i] == 0x7d)
        {
            fputc(0x7d, f);
            fputc(p[i] ^ 0x20, f);
        }
        else
            fputc(p[i], f);
    }
    fputc(0x7e, f);
}

static int decode(FILE *f)
{
    FILE *out = tmpfile();
    rewind(f);
    int found = modem_log_print(f, out);
    rewind(out);
    g_out[fread(g_out, 1, sizeof(g_out) - 1, out)] = '\0';
    fclose(out);
    fclose(f);
    return found;
}

int main(void)
{
    static const uint8_t request[] = {0x72, 0x00, 0xc5, 0x06, 0x05, 0x01, 0x7e, 0x7d, 0x29, 0x29, 0x01, 0x21};
    static const uint8_t accept[] = {0x72, 0x00, 0xc6};
    static const uint8_t reject[] = {0x72, 0x00, 0xc7, 0x2b};
    static const uint8_t login[] = {0x62, 0x01, 0xc1, 0x01, 0x05, 0x41, 0x42, 0x43};
    FILE *f;
    int i;

    setenv("TZ", "UTC", 1);

    f = tmpfile();
    put_packet(f, CODE_ESM_IN, request, sizeof(request), 0);
    put_packet(f, CODE_ESM_OUT, accept, sizeof(accept), 0);
    put_packet(f, CODE_ESM_OUT, reject, sizeof(reject), 0);
    put_packet(f, CODE_ESM_IN, login, sizeof(login), 0);
    assert(decode(f) == 4);
    assert(strcmp(g_out,
                  "2025-12-16 17:15:33.905 network -> phone  ACTIVATE DEDICATED BEARER REQUEST, bearer 7, linked to 6, "
                  "QCI 1 | 72 00 c5 06 05 01 7e 7d 29 29 01 21\n"
                  "2025-12-16 17:15:33.905 phone -> network  ACTIVATE DEDICATED BEARER ACCEPT, bearer 7 | 72 00 c6\n"
                  "2025-12-16 17:15:33.905 phone -> network  ACTIVATE DEDICATED BEARER REJECT, bearer 7, cause 43 | 72 00 c7 2b\n"
                  "2025-12-16 17:15:33.905 network -> phone  ACTIVATE DEFAULT BEARER REQUEST, bearer 6, QCI 5\n") == 0);

    /* Other log codes, a bad CRC, a message cut short, an oversized frame and noise give nothing. */
    f = tmpfile();
    put_packet(f, 0xB0C0, request, sizeof(request), 0);
    put_packet(f, CODE_ESM_IN, request, sizeof(request), 1);
    put_packet(f, CODE_ESM_IN, request, 2, 0);
    for (i = 0; i < 40000; i++)
        fputc(0x10, f);
    fputc(0x7e, f);
    fputs("noise", f);
    assert(decode(f) == 0 && g_out[0] == '\0');

    /* The frame after an oversized one is read again. */
    f = tmpfile();
    for (i = 0; i < 40000; i++)
        fputc(0x10, f);
    fputc(0x7e, f);
    put_packet(f, CODE_ESM_OUT, accept, sizeof(accept), 0);
    assert(decode(f) == 1);

    printf("test_modem_log: OK\n");
    return 0;
}
