#include "switches.h"
#include "platform_paths.h"
#include "platform_file.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <stdbool.h>

static const struct
{
    const char *name;
    bool per_carrier;
} g_switches[SWITCH_COUNT] = {
    [SWITCH_FORCE_IMS_VOICE] = {"force-ims-voice", false},
    [SWITCH_RTCP_BW] = {"rtcp-bw", true},
    [SWITCH_NO_CS] = {"no-cs", true},
    [SWITCH_DATA_REATTACH] = {"data-reattach", false},
    [SWITCH_IMS_WITHOUT_DATA] = {"ims-without-data", false},
    [SWITCH_SMS_OVER_IMS] = {"sms-over-ims", false},
    [SWITCH_WIFI_CALLING] = {"wifi-calling", false},
    [SWITCH_IMS_IPV6] = {"ims-ipv6", true},
    [SWITCH_IMS_SIGNALLING] = {"ims-signalling", true},
    [SWITCH_SIP_UDP] = {"sip-udp", false},
    [SWITCH_CRYPTO_IV] = {"crypto-iv", false},
    [SWITCH_NO_SIP_INSTANCE] = {"no-sip-instance", true},
    [SWITCH_DEFAULT_FGI] = {"default-fgi", true},
    [SWITCH_GPS_RELEASE] = {"gps-release", false},
};

const char *switch_name(switch_id_t id)
{
    return g_switches[id].name;
}

bool switch_per_carrier(switch_id_t id)
{
    return g_switches[id].per_carrier;
}

bool switch_from_name(const char *name, switch_id_t *id)
{
    int i;

    for (i = 0; i < SWITCH_COUNT; i++)
    {
        if (strcmp(g_switches[i].name, name) == 0)
        {
            *id = (switch_id_t)i;
            return true;
        }
    }
    return false;
}

int switch_path(switch_id_t id, int carrier_id, char *out, size_t n)
{
    int len;

    if (g_switches[id].per_carrier && carrier_id <= 0)
        return -1;
    if (g_switches[id].per_carrier)
        len = snprintf(out, n, "%s/%s-%d", g_data_path, g_switches[id].name, carrier_id);
    else
        len = snprintf(out, n, "%s/%s", g_data_path, g_switches[id].name);
    return len < 0 || (size_t)len >= n ? -1 : 0;
}

bool switch_on(switch_id_t id, int carrier_id)
{
    char path[600];

    return switch_path(id, carrier_id, path, sizeof(path)) == 0 && access(path, F_OK) == 0;
}

int switch_set(switch_id_t id, int carrier_id, bool on)
{
    char path[600];

    if (switch_path(id, carrier_id, path, sizeof(path)) != 0)
        return -1;
    return on ? write_file(path, "on\n", 0644) : unlink(path);
}
