#include "radio_power.h"
#include "platform_file.h"

#include <stdio.h>

void radio_power_set(const char *state)
{
    char cmd[96];
    snprintf(cmd, sizeof(cmd), "msg::power\nid::1\ndat:json:{\"state\":\"%s\"}\n", state);
    append_file(PPS_RADIO_CONTROL_PATH, cmd);
}
