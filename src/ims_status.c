#include "ims_status.h"
#include "ims_dca.h"
#include "platform_pps.h"
#include "platform_file.h"

#include <string.h>
#include <sys/pps.h>

/* Initialize PPS decoder struct and enter root object */
static int pps_decode_init(pps_decoder_t *d, char *buf)
{
    return pps_decoder_initialize(d, buf) == PPS_DECODER_OK &&
           pps_decoder_push(d, NULL) == PPS_DECODER_OK;
}

/* Helper to safely compare a PPS key string value */
static int pps_same_val(pps_decoder_t *d, const char *key, const char *expected)
{
    const char *value = NULL;
    return pps_decoder_get_string(d, key, &value) == PPS_DECODER_OK &&
           value && !strcmp(value, expected);
}

/* Parse raw IMS PPS buffer and check for active VoLTE state */
int parse_ims_pps_buffer(char *buf)
{
    pps_decoder_t d;
    int active = 0;

    if (pps_decode_init(&d, buf) &&
        pps_same_val(&d, "status", "connected") &&
        pps_same_val(&d, "default_ran", "LTE") &&
        pps_decoder_push_array(&d, "deviceConfig") == PPS_DECODER_OK)
    {
        int length = pps_decoder_length(&d);
        for (int i = 0; i < length; ++i)
        {
            if (pps_decoder_goto_index(&d, i) == PPS_DECODER_OK &&
                pps_same_val(&d, NULL, "VoLTE"))
            {
                active = 1;
                break;
            }
        }
    }
    pps_decoder_cleanup(&d);
    return active;
}

/* Check if IMS is connected via PPS file */
int ims_connected_pps(void)
{
    char buf[16384];
    if (read_file(PPS_IMS, buf, sizeof(buf)) < 0)
        return 0;
    return parse_ims_pps_buffer(buf);
}

int incoming_ready_pps(void)
{
    if (!pps_check_attribute_contains(PPS_IMS, "allowVoLteProvisioning", "1"))
        return 0;

    char buf2[256];
    return (read_file(IR92_PATH, buf2, sizeof(buf2)) >= 0 && strstr(buf2, "UsePreconditions:b:true") != NULL);
}
