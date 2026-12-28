#ifndef SWITCHES_H
#define SWITCHES_H

#include <stdbool.h>
#include <stddef.h>

/* A feature switch is a flag file in the data folder: <name>, or <name>-<carrier id> for a per-carrier one. */
typedef enum
{
    /* offered to the settings app, in this order */
    SWITCH_FORCE_IMS_VOICE,
    SWITCH_RTCP_BW,
    SWITCH_NO_CS,
    SWITCH_DATA_REATTACH,
    SWITCH_IMS_WITHOUT_DATA,
    SWITCH_SMS_OVER_IMS,
    SWITCH_WIFI_CALLING,
    SWITCH_IMS_SIGNALLING,
    SWITCH_GPS_RELEASE,
    SWITCH_APP_COUNT,
    /* Not offered to the settings app: set by shipping a file. */
    SWITCH_IMS_IPV6 = SWITCH_APP_COUNT,
    SWITCH_SIP_UDP,
    SWITCH_CRYPTO_IV,
    SWITCH_NO_SIP_INSTANCE,
    SWITCH_DEFAULT_FGI,
    SWITCH_COUNT
} switch_id_t;

const char *switch_name(switch_id_t id);
bool switch_per_carrier(switch_id_t id);
/* false when no switch has this name */
bool switch_from_name(const char *name, switch_id_t *id);
/* 0 on success. -1 for a per-carrier switch with carrier_id <= 0, or a path that does not fit.
   A global switch ignores carrier_id. */
int switch_path(switch_id_t id, int carrier_id, char *out, size_t n);
bool switch_on(switch_id_t id, int carrier_id);
/* creates the flag file with the content "on\n" (mode 0644) or removes it; 0 on success */
int switch_set(switch_id_t id, int carrier_id, bool on);

#endif /* SWITCHES_H */
