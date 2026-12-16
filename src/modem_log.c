#include "modem_log.h"

#include <errno.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

/* A log is a run of DIAG packets, HDLC framed: 0x7e ends one, 0x7d escapes, CRC-16 at the end. A log packet is
   0x10, more, length (2), length (2), code (2), time (8), then the body. An ESM body has 4 bytes of versions
   before the message as 3GPP TS 24.301 writes it. */
#define CODE_ESM_IN 0xB0E2
#define CODE_ESM_OUT 0xB0E3
#define HEAD 16
#define ESM_HEAD 4
#define GPS_EPOCH 315964800LL /* 1980-01-06 as Unix time */

static const struct
{
    uint8_t type;
    const char *name;
} g_messages[] = {
    {0xc1, "ACTIVATE DEFAULT BEARER REQUEST"},
    {0xc2, "ACTIVATE DEFAULT BEARER ACCEPT"},
    {0xc3, "ACTIVATE DEFAULT BEARER REJECT"},
    {0xc5, "ACTIVATE DEDICATED BEARER REQUEST"},
    {0xc6, "ACTIVATE DEDICATED BEARER ACCEPT"},
    {0xc7, "ACTIVATE DEDICATED BEARER REJECT"},
    {0xc9, "MODIFY BEARER REQUEST"},
    {0xca, "MODIFY BEARER ACCEPT"},
    {0xcb, "MODIFY BEARER REJECT"},
    {0xcd, "DEACTIVATE BEARER REQUEST"},
    {0xce, "DEACTIVATE BEARER ACCEPT"},
    {0xd0, "PDN CONNECTIVITY REQUEST"},
    {0xd1, "PDN CONNECTIVITY REJECT"},
    {0xd2, "PDN DISCONNECT REQUEST"},
    {0xd3, "PDN DISCONNECT REJECT"},
    {0xd4, "BEARER RESOURCE ALLOCATION REQUEST"},
    {0xd5, "BEARER RESOURCE ALLOCATION REJECT"},
    {0xd6, "BEARER RESOURCE MODIFICATION REQUEST"},
    {0xd7, "BEARER RESOURCE MODIFICATION REJECT"},
    {0xd9, "ESM INFORMATION REQUEST"},
    {0xda, "ESM INFORMATION RESPONSE"},
    {0xe8, "ESM STATUS"},
};

static uint16_t crc16(const uint8_t *p, size_t n)
{
    uint16_t crc = 0xffff;

    while (n--)
    {
        crc ^= *p++;
        for (int i = 0; i < 8; i++)
            crc = crc & 1 ? (crc >> 1) ^ 0x8408 : crc >> 1;
    }
    return (uint16_t)~crc;
}

static void print_time(const uint8_t *p, FILE *out)
{
    uint64_t t = 0;
    char text[32];
    struct tm tm;

    for (int i = 7; i >= 0; i--)
        t = t << 8 | p[i];
    t = (t >> 16) * 5 / 4; /* ms */
    time_t sec = (time_t)(GPS_EPOCH + (long long)(t / 1000));
    if (!localtime_r(&sec, &tm) || !strftime(text, sizeof(text), "%Y-%m-%d %H:%M:%S", &tm))
        text[0] = '\0';
    fprintf(out, "%s.%03d ", text, (int)(t % 1000));
}

static int print_packet(const uint8_t *f, size_t n, FILE *out)
{
    if (n < HEAD + ESM_HEAD + 3 + 2 || f[0] != 0x10)
        return 0;
    int code = f[6] | f[7] << 8;
    if ((code != CODE_ESM_IN && code != CODE_ESM_OUT) || crc16(f, n - 2) != (f[n - 2] | f[n - 1] << 8))
        return 0;

    const uint8_t *m = f + HEAD + ESM_HEAD;
    size_t len = n - HEAD - ESM_HEAD - 2, i;
    uint8_t type = m[2];
    const char *name = NULL;
    for (i = 0; i < sizeof(g_messages) / sizeof(g_messages[0]); i++)
        if (g_messages[i].type == type)
            name = g_messages[i].name;

    print_time(f + 8, out);
    fputs(code == CODE_ESM_IN ? "network -> phone  " : "phone -> network  ", out);
    if (name)
        fputs(name, out);
    else
        fprintf(out, "ESM 0x%02x", type);
    fprintf(out, ", bearer %d", m[0] >> 4);

    if (type == 0xc1 && len > 4)
        fprintf(out, ", QCI %d", m[4]);
    if (type == 0xc5 && len > 5)
        fprintf(out, ", linked to %d, QCI %d", m[3] & 15, m[5]);
    if ((type == 0xc3 || type == 0xc7 || type == 0xcb || type == 0xcd || type == 0xd1 || type == 0xd3 ||
         type == 0xd5 || type == 0xd7 || type == 0xe8) && len > 3)
        fprintf(out, ", cause %d", m[3]);

    /* A dedicated bearer's bytes hold its QoS and packet filters. Other messages can hold an APN login. */
    if (type >= 0xc5 && type <= 0xcb)
    {
        fputs(" |", out);
        for (i = 0; i < len; i++)
            fprintf(out, " %02x", m[i]);
    }
    fputc('\n', out);
    return 1;
}

int modem_log_print(FILE *in, FILE *out)
{
    static uint8_t frame[16 * 1024];
    size_t n = 0;
    int c, escaped = 0, too_long = 0, found = 0;

    while ((c = fgetc(in)) != EOF)
    {
        if (c == 0x7e)
        {
            if (!too_long)
                found += print_packet(frame, n, out);
            n = 0;
            escaped = too_long = 0;
        }
        else if (c == 0x7d)
            escaped = 1;
        else if (n < sizeof(frame))
        {
            frame[n++] = (uint8_t)(escaped ? c ^ 0x20 : c);
            escaped = 0;
        }
        else
            too_long = 1;
    }
    return found;
}

int modem_log_print_files(char *const paths[], int n)
{
    int rc = 0;

    for (int i = 0; i < n; i++)
    {
        FILE *in = fopen(paths[i], "rb");
        if (!in)
        {
            printf("%s: %s\n", paths[i], strerror(errno));
            rc = 1;
            continue;
        }
        int found = modem_log_print(in, stdout);
        printf("-- %d bearer messages in %s\n", found, paths[i]);
        fclose(in);
    }
    return rc;
}
