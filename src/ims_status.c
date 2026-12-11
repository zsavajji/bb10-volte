#include "ims_status.h"
#include "ims_dca.h"
#include "platform_pps.h"
#include "platform_file.h"
#include "platform_pps_decoder.h"

#include <string.h>
#include <sys/pps.h>

/* Returns 1 when the IMS PPS buffer shows a connected registration with a VoLTE device config, over LTE or,
   with Wi-Fi calling, over the ePDG (default_ran WIFI). Counting only LTE made the monitor restart a
   working Wi-Fi registration as "IMS not registered". */
int ims_status_parse(char *buf)
{
    pps_decoder_t d;
    int active = 0;

    if (pps_decode_init(&d, buf) &&
        pps_same_val(&d, "status", "connected") &&
        (pps_same_val(&d, "default_ran", "LTE") || pps_same_val(&d, "default_ran", "WIFI")) &&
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

/* Returns 1 when the IMS PPS status shows an active VoLTE registration. */
int ims_status_registered(void)
{
    char buf[16384];
    if (read_file(PPS_IMS, buf, sizeof(buf)) < 0)
        return 0;
    return ims_status_parse(buf);
}

int ims_status_incoming_ready(void)
{
    if (!pps_attr_contains(PPS_IMS, "allowVoLteProvisioning", "1"))
        return 0;

    char buf2[256];
    return (read_file(IR92_PATH, buf2, sizeof(buf2)) >= 0 && strstr(buf2, "UsePreconditions:b:true") != NULL);
}
