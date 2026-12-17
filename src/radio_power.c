#include "radio_power.h"
#include "radio_state.h"
#include "platform_file.h"
#include "platform_log.h"
#include "platform_paths.h"
#include "platform_pps.h"

#include <stdio.h>
#include <unistd.h>

#define RADIO_OFF_WAIT_SEC 30
#define RADIO_ON_WAIT_SEC 30
#define RADIO_ON_RESEND_SEC 3

void radio_power_set(const char *state)
{
    char cmd[96];
    snprintf(cmd, sizeof(cmd), "msg::power\nid::1\ndat:json:{\"state\":\"%s\"}\n", state);
    append_file(PPS_RADIO_CONTROL_PATH, cmd);
}

static void marker_path(char *buf, size_t n)
{
    snprintf(buf, n, "%s/radio-off", g_data_path);
}

void radio_power_off(void)
{
    char marker[600];
    marker_path(marker, sizeof(marker));
    write_file(marker, "1\n", 0644);
    radio_power_set("OFF");
    /* An ON sent during shutdown is lost. */
    for (int i = 0; i < RADIO_OFF_WAIT_SEC && !pps_attr_contains(PPS_RADIO_PATH, "power_status", "OFF"); i++)
        sleep(1);
}

/* cellular-control answers every command with "Radio is changing power_state. Command rejected" while its
   power state is between on and off (radioctrl_from_client, states 2-4), and nothing reads that answer. An ON
   lost that way left a phone without mobile network until its user turned the radio on (Spark, 2.51-117,
   across a reboot: power_requested is kept in status_persistent and read at boot). So ON is sent again until
   power_status says ON. */
int radio_power_on(void)
{
    char marker[600];
    marker_path(marker, sizeof(marker));
    for (int i = 0; i < RADIO_ON_WAIT_SEC; i++)
    {
        if (i % RADIO_ON_RESEND_SEC == 0)
            radio_power_set("ON");
        sleep(1);
        if (pps_attr_contains(PPS_RADIO_PATH, "power_status", "ON"))
        {
            if (i >= RADIO_ON_RESEND_SEC)
                log_msg("[BBE] RADIO_ON: after %d s", i + 1);
            unlink(marker);
            return 1;
        }
    }
    log_msg("[BBE] RADIO_ON_FAILED: still off after %d s", RADIO_ON_WAIT_SEC);
    return 0;
}

void radio_power_restore(void)
{
    char marker[600];
    marker_path(marker, sizeof(marker));
    if (access(marker, F_OK) != 0)
        return;
    if (!pps_attr_contains(PPS_RADIO_PATH, "power_status", "OFF"))
    {
        unlink(marker);
        return;
    }
    log_msg("[BBE] RADIO_ON: left off by an earlier run, turning it on");
    radio_power_on();
}
