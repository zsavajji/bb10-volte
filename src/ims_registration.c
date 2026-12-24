#include "ims_registration.h"
#include "radio_power.h"
#include "platform_clock.h"
#include "wifi_alias.h"
#include "ims_status.h"
#include "carrier_publish.h"
#include "ims_stats.h"
#include "ims_service.h"
#include "ims_ipsec.h"
#include "wifi_calling.h"
#include "ims_routes.h"
#include "ims_snapshot.h"
#include "data_reattach.h"
#include "data_dns.h"
#include "platform_lifecycle.h"
#include "radio_state.h"
#include "platform_pps.h"
#include "dial_state.h"
#include "platform_log.h"
#include "platform_proc.h"

#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define INITIAL_BACKOFF_SEC 2
#define MAX_BACKOFF_SEC 64
#define MAX_RETRY_ATTEMPTS 6

#define IMS_CHECK_INTERVAL_SEC 10
#define IMS_DOWN_GRACE_SEC 60     /* Tolerated re-registration time before restarting IMS */
#define IMS_RETRY_INTERVAL_SEC 300 /* Wait after a reconnect sequence gives up */
#define REGISTER_WAIT_SEC 60
#define RADIO_RESET_MIN_INTERVAL_SEC 1800
#define ALIAS_CHECK_INTERVAL_SEC 60
#define WIFI_STUCK_SEC 180      /* An ePDG attempt (IKE, EAP-AKA, REGISTER) takes well under a minute */
#define WIFI_STUCK_MAX_SEC 1800 /* Each restart reloads the carrier config, which drops mobile data for seconds */
#define WIFI_TUNNEL_STUCK_SEC 45 /* With the tunnel up: a registration over it takes seconds, a lost UDP REGISTER 32 s */
#define WIFI_TUNNEL_RESTART_SEC 90 /* ims_rrm's own retry comes after 60 s */
#define IPSEC_SA_CHECK_SEC 600
/* Of the kernel's 32, tunnel SAs included: room left for one registration and one re-registration. */
#define IPSEC_SA_HIGH 24

static int g_radio_reset_spent = 0;
static int g_wifi_reload_spent = 0;

static void (*g_idle_hook)(void);

void ims_registration_set_idle_hook(void (*hook)(void))
{
    g_idle_hook = hook;
}

static void idle(void)
{
    if (g_idle_hook)
        g_idle_hook();
}

int ims_registration_wait(void)
{
    for (int i = 0; i < REGISTER_WAIT_SEC / 2; i++)
    {
        ims_routes_add_missing();
        ims_snapshot_poll(); /* a tunnel often comes up, and fails, during the first wait */
        if (ims_routes_tunnel_up())
            wifi_alias_raise(); /* cellular-control leaves the alias down each time it binds it */
        /* The monitor thread sits in this wait while IMS retries, which is when mobile data may be detached. */
        data_dns_check();
        data_reattach_check();
        if (ims_status_registered())
            return 1;
        if (g_stop_requested)
            return 0;
        idle();
        /* The app asked for a restart or VoLTE off, or a stop came in: the wait is moot. */
        if (dial_state_voice_off() || g_restart_requested || g_stop_requested)
            return 0;
        if (i % 5 == 0)
        {
            log_msg("[BBE] WAITING:%d", i * 2);
        }
        sleep(2);
    }
    return 0;
}

/* A connection rejected on 2G stays stalled after LTE returns, and restarting ims_rrm cannot clear it;
   cycling the radio does. Skipped when the radio is already off (IMS reads idle in airplane mode) or
   there is no LTE service. One reset per failure, since a network refusing the IMS APN would otherwise
   lose service every 30 minutes. */
/* ponytail: a second stall before IMS ever connects waits for the next daemon start. */
static void reset_radio_if_stalled(void)
{
    static time_t last_reset = 0;
    time_t now = monotonic_sec();

    if (g_radio_reset_spent ||
        pps_attr_contains(PPS_RADIO_PATH, "power_status", "OFF") ||
        !pps_attr_contains(PPS_RADIO_PATH, "network_technology", "lte") ||
        !pps_attr_contains(PPS_IMS, "status", "idle") ||
        !pps_attr_contains("/pps/services/phone/public/status", "phone_state", "idle") ||
        (last_reset != 0 && now - last_reset < RADIO_RESET_MIN_INTERVAL_SEC))
    {
        return;
    }

    last_reset = now;
    g_radio_reset_spent = 1;
    log_msg("[BBE] RADIO_RESET: IMS connection stalled");
    radio_power_off();
    radio_power_on();

    /* ims_rrm registers by itself once the radio is back. network_technology may still read "lte" from before the reset. */
    for (int i = 0; i < 30 && g_lte_monitor_running && !ims_status_registered(); i++)
        sleep(2);
}

void ims_registration_reset_radio_budget(void)
{
    g_radio_reset_spent = 0;
}

/* cellular-control hands the ePDG config to the rove manager, a thread of ims_rrm, only on a carrier reload,
   so with Wi-Fi calling on every new ims_rrm needs one after it, or Wi-Fi calling stays dead while LTE registers
   and looks healthy. The 3 s are for the rove manager to attach. The reload leaves alias0 down, and
   ims_rrm on a down alias builds its SIP IPsec with a garbage local address (seen on Vodafone UA), so the aliases are
   raised again at once rather than at the monitor's next check, up to a minute later. Only raised:
   cellular-control is re-binding them, and the full repair could catch one halfway. */
void ims_registration_configure_epdg(void)
{
    if (!g_wifi_calling)
        return;
    sleep(3);
    carrier_publish_reload();
    wifi_alias_raise();
}

/* On 2G/3G a reload can interrupt CS service. Give IMS one recovery reload until LTE returns
   while the radio is on. The running rove manager can still retry its VPN login. */
static int take_recovery_reload(const radio_state_t *state)
{
    if (!g_wifi_calling || state->lte_ok)
        return 1;
    if (!state->wifi_ok || !pps_attr_contains("/pps/services/phone/public/status", "phone_state", "idle"))
        return 0;
    if (pps_attr_contains(PPS_RADIO_PATH, "power_status", "OFF"))
        return 1;
    if (g_wifi_reload_spent)
        return 0;

    g_wifi_reload_spent = 1;
    log_msg("[BBE] WIFI_ONLY_RECOVERY: one IMS reload while LTE is absent");
    return 1;
}

int ims_registration_reconnect(void)
{
    int attempt = 1;
    int backoff = INITIAL_BACKOFF_SEC;

    /* VoLTE is off on this network: IMS stays stopped so calls use 3G or 2G. */
    if (dial_state_voice_off())
    {
        LOG_VERBOSE("IMS reconnect skipped: VoLTE is off");
        return 0;
    }

    while (g_lte_monitor_running && attempt <= MAX_RETRY_ATTEMPTS)
    {
        /* The app can turn VoLTE off or restart the daemon while this runs. */
        if (dial_state_voice_off() || g_restart_requested || g_stop_requested)
            return 0;

        radio_state_t check_st = radio_state_read();
        if (!radio_state_ready(&check_st))
        {
            LOG_VERBOSE("Aborting IMS reconnect sequence: system state lost during retry");
            return 0;
        }

        /* A radio reset or ims_rrm itself may have registered since the last attempt. */
        if (attempt > 1 && find_pid_by_name("ims_rrm", 0) > 0 && ims_status_registered())
        {
            log_msg("[BBE] CONNECTED");
            return 1;
        }

        if (!take_recovery_reload(&check_st))
            return 0;

        LOG_VERBOSE("Attempting IMS reconnect (Attempt %d/%d)...", attempt, MAX_RETRY_ATTEMPTS);
        log_msg("[BBE] RECONNECT_ATTEMPT:%d", attempt);

        ims_service_stop();
        /* A stop that arrives while ims_rrm is stopping must not start an ims_rrm that the next daemon has to
           kill. Nor must a restart: it may be ims_service_stop() saying the old one could not be stopped. */
        if (g_stop_requested || g_restart_requested)
            return 0;
        ims_service_allow_provisioning();
        ims_service_start();
        ims_registration_configure_epdg();

        if (ims_registration_wait())
        {
            log_msg("[BBE] CONNECTED");
            LOG_VERBOSE("IMS successfully connected on attempt %d", attempt);
            return 1;
        }

        /* The wait ended early for one of these, which says nothing about a stalled connection. A power cycle
           here could leave the phone with no network if the daemon were killed between OFF and ON. */
        if (g_stop_requested || g_restart_requested || dial_state_voice_off())
            return 0;

        reset_radio_if_stalled();

        log_msg("[BBE] RECONNECT_FAILED_WAITING:%ds", backoff);
        LOG_VERBOSE("Reconnect attempt %d failed. Retrying in %d seconds...", attempt, backoff);

        for (int elapsed = 0; elapsed < backoff && g_lte_monitor_running && !g_restart_requested &&
                              !g_stop_requested && !dial_state_voice_off();
             elapsed++)
        {
            idle();
            sleep(1);
        }

        backoff *= 2;
        if (backoff > MAX_BACKOFF_SEC)
        {
            backoff = MAX_BACKOFF_SEC;
        }

        attempt++;
    }

    log_msg("[BBE] RECONNECT_GAVE_UP");
    LOG_VERBOSE("Exceeded maximum reconnect attempts. Retrying in %d seconds.", IMS_RETRY_INTERVAL_SEC);
    return 0;
}

/* Vodafone UA (2.51-84): ims_rrm re-registered over the tunnel and could not bind its sec-agree port, held by
   something unknown. The restart frees it, so the holder is only visible just before. */
static void log_sip_sockets(void)
{
    char buf[2048];
    if (run_cmd_capture(SIP_SOCKETS_CMD, buf, sizeof(buf)) <= 0)
    {
        log_msg("[BBE] SIP_SOCKET: none");
        return;
    }
    for (char *save = NULL, *line = strtok_r(buf, "\n", &save); line; line = strtok_r(NULL, "\n", &save))
        log_msg("[BBE] SIP_SOCKET: %s", line);
}

static void wifi_calling_restart(const char *why)
{
    radio_state_t state = radio_state_read();
    if (!take_recovery_reload(&state))
        return;
    log_msg("[BBE] WIFI_CALLING_RESTART: %s", why);
    ims_service_stop();
    if (g_restart_requested)
        return; /* the stop failed, or the app asked: the start that follows does all of this */
    ims_service_start();
    ims_registration_configure_epdg();
}

/* ims_rrm is checked too: a crashed process leaves its last PPS status behind. Incoming readiness is
   not, since without an imsconfig file it never becomes ready and a restart would drop a working registration. */
static int ims_healthy(void)
{
    return find_pid_by_name("ims_rrm", 0) > 0 && ims_status_registered();
}

/* The access, SIM and data can all stay ready while IMS dies or loses registration. */
void ims_registration_check_health(int *was_ready)
{
    static time_t last_check = 0;
    static time_t down_since = 0;
    static int retry_wait = IMS_DOWN_GRACE_SEC;
    static time_t last_alias_check = 0;
    static time_t wifi_down_since = 0;
    static int wifi_wait = WIFI_STUCK_SEC;
    static time_t tunnel_since = 0;
    static time_t tunnel_logged = 0; /* tunnel_since of the stall last logged */
    static int tunnel_wait = WIFI_TUNNEL_RESTART_SEC;
    static time_t last_sa_check = 0;
    static int sa_restarts = 0;

    ims_routes_log_pdn_prefixes();

    if (g_radio_state.lte_ok)
        g_wifi_reload_spent = 0;

    /* IMS is left stopped on purpose, so there is no failure to count or retry. */
    if (dial_state_voice_off())
        return;

    if (!radio_state_ready(&g_radio_state))
    {
        down_since = 0; /* The state-change path owns IMS while conditions are lost. */
        retry_wait = IMS_DOWN_GRACE_SEC;
        wifi_down_since = 0;
        tunnel_since = 0;
        return;
    }

    /* Check every pass while recovering, so STATS_OK times the reconnect accurately. */
    time_t now = monotonic_sec();
    if (*was_ready && last_check != 0 && now - last_check < IMS_CHECK_INTERVAL_SEC)
        return;
    last_check = now;

    if (ims_healthy())
    {
        g_radio_reset_spent = 0;
        if (!*was_ready && g_drop_pending)
        {
            log_msg("[BBE] CONNECTED");
            ims_stats_on_success();
        }
        *was_ready = 1;
        down_since = 0;
        retry_wait = IMS_DOWN_GRACE_SEC;
        wifi_down_since = 0;
        tunnel_since = 0;
        /* Only a registration over the tunnel: a network that refuses it but takes LTE would otherwise be
           restarted every few minutes for ever. */
        if (ims_routes_tunnel_up())
            tunnel_wait = WIFI_TUNNEL_RESTART_SEC;

        /* Stale SAs build up slowly while one ims_rrm stays registered (seen over Wi-Fi); a restart clears them
           in ims_service_start(). At most three times in a row, in case clearing does not work on this phone. */
        if (now - last_sa_check >= IPSEC_SA_CHECK_SEC)
        {
            last_sa_check = now;
            int stale = ims_ipsec_sa_count();
            if (stale < IPSEC_SA_HIGH)
                sa_restarts = 0;
            else if (sa_restarts < 3 && pps_attr_contains("/pps/services/phone/public/status", "phone_state", "idle"))
            {
                sa_restarts++;
                log_msg("[BBE] IPSEC_SA: %d in the kernel, restarting IMS", stale);
                if (g_wifi_calling)
                    wifi_calling_restart("stale IPsec SAs");
                else
                {
                    ims_service_stop();
                    if (!g_restart_requested)
                        ims_service_start();
                }
            }
        }
    }
    else if (g_wifi_calling && find_pid_by_name("ims_rrm", 0) > 0)
    {
        /* With Wi-Fi calling on, a restart detaches the rove manager and ends any Wi-Fi attempt, so the reconnect
           below is not used: an unregistered ims_rrm gets the startup order again, but only after WIFI_STUCK_SEC
           (less with Wi-Fi not connected, see below), then twice as long each time, up to WIFI_STUCK_MAX_SEC. Stuck cases seen: a failed LTE bearer bind
           leaves the ePDG on hold for good, and a 403 over the tunnel leaves ims_rrm idle (its own wait with the
           tunnel up, see below). */
        down_since = 0;
        if (wifi_down_since == 0)
        {
            wifi_down_since = now;
            wifi_wait = WIFI_STUCK_SEC;
        }

        /* A tunnel teardown can break an alias while the daemon runs, and cellular-control does not retry its
           bind, so the startup order is redone at once. */
        if (now - last_alias_check >= ALIAS_CHECK_INTERVAL_SEC)
        {
            last_alias_check = now;
            if (wifi_alias_repair() > 0)
            {
                wifi_calling_restart("interworking alias repaired");
                wifi_down_since = now;
                tunnel_since = 0;
                return;
            }
        }
        /* The long wait is there so an ePDG attempt is not cut short. With Wi-Fi not connected there is none:
           seen after Wi-Fi went away, when ims_rrm on LTE kept sending refresh REGISTERs from the Wi-Fi
           registration that nobody answered, and calls failed until the restart. So a third of the wait then:
           60 s, 120 s, ... up to 10 min. */
        int on_wifi = pps_attr_contains(NET_STATUS_PATH, "default_interface", "bcm");
        int wait = on_wifi ? wifi_wait : wifi_wait / (WIFI_STUCK_SEC / IMS_DOWN_GRACE_SEC);
        /* With the tunnel up: logged once per tunnel after 45 s, with the SIP sockets to show who holds a port, then
           restarted after WIFI_TUNNEL_RESTART_SEC, twice as long each time (IMS stayed unregistered for 15 min with
           the tunnel up). Stopping ims_rrm with the tunnel up once left the modem's handover flag set (Spark,
           2.51-83); now ims_service_stop() closes the tunnel first and daemon_handover_flag.c clears the flag. */
        if (!ims_routes_tunnel_up())
            tunnel_since = 0;
        else if (tunnel_since == 0)
            tunnel_since = now;
        if (tunnel_since != 0)
        {
            /* The bind leaves the alias down, and it can come after the tunnel is first seen. */
            if ((long)(now - tunnel_since) < WIFI_TUNNEL_STUCK_SEC)
                wifi_alias_raise();
            if (tunnel_logged != tunnel_since && (long)(now - tunnel_since) >= WIFI_TUNNEL_STUCK_SEC)
            {
                tunnel_logged = tunnel_since;
                log_sip_sockets();
                log_msg("[BBE] WIFI_TUNNEL_UNREGISTERED: tunnel up, IMS not registered");
            }
            if ((long)(now - tunnel_since) >= tunnel_wait &&
                pps_attr_contains("/pps/services/phone/public/status", "phone_state", "idle"))
            {
                wifi_calling_restart("IMS not registered over the tunnel");
                wifi_down_since = now;
                tunnel_since = 0;
                tunnel_wait = tunnel_wait * 2 > WIFI_STUCK_MAX_SEC ? WIFI_STUCK_MAX_SEC : tunnel_wait * 2;
            }
            return;
        }
        /* With emergency calls only there is nothing to register on, and each restart turns the radio off, which starts
           the wait over: an Orange PL phone camped on another carrier did it every 100 s. A full wait once service
           is back. */
        if (!on_wifi && radio_state_emergency_only())
        {
            wifi_down_since = now;
            return;
        }
        /* A reload drops mobile data for a few seconds, so not during a call. */
        if ((long)(now - wifi_down_since) >= wait &&
            pps_attr_contains("/pps/services/phone/public/status", "phone_state", "idle"))
        {
            wifi_calling_restart("IMS not registered");
            wifi_down_since = now;
            wifi_wait = wifi_wait * 2 > WIFI_STUCK_MAX_SEC ? WIFI_STUCK_MAX_SEC : wifi_wait * 2;
        }
    }
    else if (down_since == 0)
    {
        down_since = now;
        /* A crashed ims_rrm does not come back by itself, so the grace for a re-registration does not apply
           (Spark: 85 s without IMS after a crash). Later failures keep their retry interval. */
        if (find_pid_by_name("ims_rrm", 0) <= 0)
            down_since -= retry_wait;
        wifi_down_since = 0; /* this path restarts ims_rrm, and a new one gets the full WIFI_STUCK_SEC */
        tunnel_since = 0;
    }
    else if ((long)(now - down_since) >= retry_wait)
    {
        if (*was_ready)
        {
            log_msg("[BBE] DROPPED: IMS_LOST");
            ims_stats_on_drop();
        }

        if (ims_registration_reconnect())
        {
            ims_stats_on_success();
            *was_ready = 1;
            down_since = 0;
            retry_wait = IMS_DOWN_GRACE_SEC;
        }
        else
        {
            ims_stats_on_failure();
            *was_ready = 0;
            down_since = monotonic_sec();
            retry_wait = IMS_RETRY_INTERVAL_SEC;
        }
    }
}
