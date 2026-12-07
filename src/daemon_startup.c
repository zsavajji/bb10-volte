#include "daemon_startup.h"
#include "platform_paths.h"
#include "wifi_alias.h"
#include "daemon_indicator.h"
#include "ims_status.h"
#include "platform_lifecycle.h"
#include "carrier_publish.h"
#include "ims_service.h"
#include "ims_dca.h"
#include "wifi_calling.h"
#include "ims_registration.h"
#include "daemon_monitor.h"
#include "daemon_ready.h"
#include "sim_identity.h"
#include "app_requests.h"
#include "dial_state.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int start_with_volte_off(void)
{
    if (strcmp(volte_settings_selection(), "off") == 0)
        log_msg("[BBE] VOLTE_OFF: turned off in the settings app; calls use 3G or 2G");
    else
        log_msg("[BBE] VOLTE_OFF: network refused every dial format; calls use 3G or 2G");
    write_dca_configs();
    if (push_dca_configs() != 0)
        log_msg("[BBE] DCA_FAILED: VoLTE off");
    /* The carrier profile stays, so turning VoLTE back on has what ims_rrm needs. */
    apply_carrier_xml();
    append_file("/pps/services/escreens/config", "voice_domain_preference_EUTRAN_override::5\n");
    stop_ims();
    start_lte_monitor();
    return run_until_stopped(0);
}

static int start_already_connected(void)
{
    LOG_VERBOSE("IMS and incoming services already connected, starting background monitors");
    apply_carrier_xml();
    start_berry();
    start_lte_monitor();
    log_msg("[BBE] ALREADY_CONNECTED");

    return run_until_stopped(1);
}

static int start_and_register(void)
{
    log_msg("[BBE] APPLYING");
    write_dca_configs();
    LOG_VERBOSE("DCA configs written");

    apply_volte_provisioning();

    if (push_dca_configs() != 0)
    {
        bbe_exit_fail("DCA_FAILED", 1);
    }

    /* cellular-control hands the ePDG config to the rove manager, a thread of ims_rrm, only when
       it loads the carrier config (2.51-7). With Wi-Fi calling on, ims_rrm (and vpn_pps, with
       epdg) restart before the reload and not after it, or the new ims_rrm never gets the ePDG
       (2.51-13: configured, then lost to the restart).
       ponytail: 3 s for the new rove manager to attach to cellular-control; wait for its
       attach if the configure turns out to be missed. */
    if (g_wifi_calling)
    {
        /* A broken or missing alias makes cellular-control fail to connect the LTE IMS bearer,
           and the ePDG waits for that bearer. */
        alias_repair();
        stop_ims();
        start_ims();
        sleep(3);
    }

    if (!apply_carrier_xml())
    {
        log_msg("[BBE] CARRIER_XML_NOT_FOUND: mcc=%s mnc=%s", g_sim.mcc, g_sim.mnc);
    }
    append_file("/pps/services/escreens/config", "voice_domain_preference_EUTRAN_override::5\n");

    LOG_VERBOSE("Restarting IMS and starting berry monitor thread...");
    if (!g_wifi_calling)
    {
        stop_ims();
        start_ims();
    }
    start_berry();

    int connected = wait_connected();
    exit_if_stopped();

    /* Without an imsconfig file a restart can't help, and it drops the registration. */
    if (connected && !incoming_ready_pps() && access(g_ims_xml_path, F_OK) == 0)
    {
        LOG_VERBOSE("Incoming state not ready after first attempt, retrying...");
        log_msg("[BBE] INCOMING_RETRY");
        stop_ims();
        apply_volte_provisioning();
        start_ims();
        connected = wait_connected();
        exit_if_stopped();
    }

    if (connected)
    {
        log_msg("[BBE] CONNECTED");
        if (!incoming_ready_pps())
            log_msg("[BBE] INCOMING_NOT_READY");
    }
    else
    {
        log_msg("[BBE] NOT_CONNECTED: monitor will retry");
    }

    /* The monitor also retries when the first registration did not succeed. */
    start_lte_monitor();

    return run_until_stopped(1);
}

/* The enable action: provisions, starts ims_rrm and stays resident. */
int daemon_startup_run(int force_refresh)
{
    ims_registration_set_idle_hook(volte_settings_poll_busy);

    link_carrier_db();

    wait_until_ready();
    LOG_VERBOSE("Ready check passed successfully");

    refresh_carrier_db(0);

    provider_enable();
    LOG_VERBOSE("Provider enabled successfully");

    /* Load the dial mode for this carrier and write the settings app's status file. */
    volte_settings_init();

    /* VoLTE is off, by the user's choice or because every dial format was refused on this
       network: leave ims_rrm stopped, even one still registered from before, so calls use 3G or
       2G. The monitor thread stays, since it polls the settings app's requests (turning VoLTE
       back on). No berry monitor: it follows IMS. */
    if (volte_settings_voice_off())
        return start_with_volte_off();

    if (ims_connected_pps() && incoming_ready_pps() && !force_refresh)
        return start_already_connected();

    return start_and_register();
}
