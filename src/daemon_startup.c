#include "daemon_startup.h"
#include "wifi_alias.h"
#include "wifi_epdg_vpn.h"
#include "daemon_handover_flag.h"
#include "daemon_indicator.h"
#include "ims_status.h"
#include "carrier_publish.h"
#include "ims_service.h"
#include "ims_tunnel.h"
#include "ims_dca.h"
#include "wifi_calling.h"
#include "ims_registration.h"
#include "daemon_monitor.h"
#include "daemon_ready.h"
#include "sim_identity.h"
#include "app_requests.h"
#include "dial_state.h"
#include "platform_log.h"
#include "platform_file.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* Runs on every pass while IMS registers. The monitor loop stands still meanwhile, and a handover flag left by a tunnel
   that came and went makes the network refuse ims over LTE until it is cleared: the wait would never succeed
   (Bouygues, 2026-12-28 20:46: 5 minutes, until Wi-Fi came back). */
static void while_registering(void)
{
    app_requests_poll_busy();
    daemon_handover_flag_check();
}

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
    daemon_indicator_hide_wifi_calling();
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
    /* Here too, not only in ims_service_stop(): the alias repair and, with Wi-Fi calling now off, the carrier reload
       come before that. It turns Wi-Fi back on. */
    ims_tunnel_close();
    ims_dca_write();
    LOG_VERBOSE("DCA configs written");

    ims_service_allow_provisioning();

    if (ims_dca_push() != 0)
    {
        bbe_exit_fail("DCA_FAILED", 1);
    }

    /* cellular-control hands the ePDG config to the rove manager, a thread of ims_rrm, only when it
       loads the carrier config. With Wi-Fi calling on, ims_rrm (and vpn_pps, with epdg) restart before
       the reload, not after it, or the new ims_rrm never gets the ePDG. */
    /* ponytail: 3 s for the new rove manager to attach to cellular-control; wait for its attach if the configure is missed. */
    if (g_wifi_calling)
    {
        /* cellular-control binds the IMS bearer and the ePDG tunnel to an interworking alias. */
        wifi_epdg_vpn_natt_fix();
        wifi_alias_repair();
        wifi_alias_add_fib();
        ims_service_stop();
        ims_service_start();
        sleep(3);
    }

    /* With Wi-Fi calling this reload has to happen, after the ims_rrm start above. A start with no LTE has already
       reloaded once (carrier_publish_fix_before_lte()), and a plain apply would then skip it: the new ims_rrm got
       no ePDG, and Wi-Fi calling stayed dead after an update installed without LTE. */
    if (!(g_wifi_calling ? carrier_publish_reload() : carrier_publish_apply()))
    {
        log_msg("[BBE] CARRIER_XML_NOT_FOUND: mcc=%s mnc=%s", g_sim.mcc, g_sim.mnc);
    }
    /* The reload leaves the aliases down; a tunnel that comes up before the monitor's first check leaves
       ims_rrm's SIP IPsec on a garbage address (seen on Vodafone UA), as in wifi_calling_restart(). */
    if (g_wifi_calling)
        wifi_alias_raise();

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
        ims_registration_configure_epdg();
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
    ims_registration_set_idle_hook(while_registering);
    ims_tunnel_restore_wifi(); /* a daemon killed while it had Wi-Fi off */

    carrier_publish_link_list();

    int gateways_refreshed = daemon_ready_wait();
    LOG_VERBOSE("Ready check passed successfully");

    if (!gateways_refreshed)
        wifi_calling_decide(true);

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
