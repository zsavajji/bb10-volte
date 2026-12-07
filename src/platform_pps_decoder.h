#ifndef PLATFORM_PPS_DECODER_H
#define PLATFORM_PPS_DECODER_H

#include <string.h>
#include <sys/pps.h>

/* 1 when buf decodes and its root object is entered. */
static inline int pps_decode_init(pps_decoder_t *d, char *buf)
{
    return pps_decoder_initialize(d, buf) == PPS_DECODER_OK &&
           pps_decoder_push(d, NULL) == PPS_DECODER_OK;
}

/* 1 when key holds exactly expected. */
static inline int pps_same_val(pps_decoder_t *d, const char *key, const char *expected)
{
    const char *value = NULL;
    return pps_decoder_get_string(d, key, &value) == PPS_DECODER_OK &&
           value && !strcmp(value, expected);
}

#endif /* PLATFORM_PPS_DECODER_H */
