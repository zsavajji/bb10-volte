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
    if (dial_state_selection() == DIAL_SELECT_OFF)
        log_msg("[BBE] VOLTE_OFF: turned off in the settings app; calls use 3G or 2G");
    else
        log_msg("[BBE] VOLTE_OFF: network refused every dial format; calls use 3G or 2G");
    ims_dca_write();
    if (ims_dca_push() != 0)
        log_msg("[BBE] DCA_FAILED: VoLTE off");
    /* The carrier profile stays, so turning VoLTE back on has what ims_rrm needs. */
    carrier_publish_apply();
    append_file("/pps/services/escreens/config", "voice_domain_preference_EUTRAN_override::5\n");
    ims_service_stop();
    daemon_monitor_start();
    return daemon_monitor_run_until_stopped(0);
}

static int start_already_connected(void)
{
    LOG_VERBOSE("IMS and incoming services already connected, starting background monitors");
    carrier_publish_apply();
    daemon_indicator_start();
    daemon_monitor_start();
    log_msg("[BBE] ALREADY_CONNECTED");

    return daemon_monitor_run_until_stopped(1);
}

static int start_and_register(void)
{
    log_msg("[BBE] APPLYING");
    ims_dca_write();
    LOG_VERBOSE("DCA configs written");

    ims_service_allow_provisioning();

    if (ims_dca_push() != 0)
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
        wifi_alias_repair();
        ims_service_stop();
        ims_service_start();
        sleep(3);
    }

    if (!carrier_publish_apply())
    {
        log_msg("[BBE] CARRIER_XML_NOT_FOUND: mcc=%s mnc=%s", g_sim.mcc, g_sim.mnc);
    }
    append_file("/pps/services/escreens/config", "voice_domain_preference_EUTRAN_override::5\n");

    LOG_VERBOSE("Restarting IMS and starting berry monitor thread...");
    if (!g_wifi_calling)
    {
        ims_service_stop();
        ims_service_start();
    }
    daemon_indicator_start();

    int connected = ims_registration_wait();
    daemon_monitor_exit_if_stopped();

    /* Without an imsconfig file a restart can't help, and it drops the registration. */
    if (connected && !ims_status_incoming_ready() && access(g_ims_xml_path, F_OK) == 0)
    {
        LOG_VERBOSE("Incoming state not ready after first attempt, retrying...");
        log_msg("[BBE] INCOMING_RETRY");
        ims_service_stop();
        ims_service_allow_provisioning();
        ims_service_start();
        connected = ims_registration_wait();
        daemon_monitor_exit_if_stopped();
    }

    if (connected)
    {
        log_msg("[BBE] CONNECTED");
        if (!ims_status_incoming_ready())
            log_msg("[BBE] INCOMING_NOT_READY");
    }
    else
    {
        log_msg("[BBE] NOT_CONNECTED: monitor will retry");
    }

    /* The monitor also retries when the first registration did not succeed. */
    daemon_monitor_start();

    return daemon_monitor_run_until_stopped(1);
}

/* The enable action: provisions, starts ims_rrm and stays resident. */
int daemon_startup_run(int force_refresh)
{
    ims_registration_set_idle_hook(app_requests_poll_busy);

    carrier_publish_link_list();

    daemon_ready_wait();
    LOG_VERBOSE("Ready check passed successfully");

    carrier_publish_refresh_list(0);

    ims_service_enable_crypto_provider();
    LOG_VERBOSE("Provider enabled successfully");

    /* Load the dial mode for this carrier and write the settings app's status file. */
    app_requests_init();

    /* VoLTE is off, by the user's choice or because every dial format was refused on this
       network: leave ims_rrm stopped, even one still registered from before, so calls use 3G or
       2G. The monitor thread stays, since it polls the settings app's requests (turning VoLTE
       back on). No berry monitor: it follows IMS. */
    if (dial_state_voice_off())
        return start_with_volte_off();

    if (ims_status_registered() && ims_status_incoming_ready() && !force_refresh)
        return start_already_connected();

    return start_and_register();
}
