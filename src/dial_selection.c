#include "dial_selection.h"
#include "dial_state.h"
#include "app_status.h"
#include "dial_format.h"
#include "dial_sip_log.h"
#include "ims_dca.h"
#include "ims_service.h"
#include "ims_registration.h"
#include "ims_patch.h"
#include "sim_identity.h"
#include "platform_log.h"

#include <stdio.h>
#include <string.h>

static unsigned long g_last_call_id;     /* last outgoing call already evaluated */

/* Stores the mode and pushes the DCA config. The caller decides whether IMS restarts. */
static int store_mode(dial_format_t mode)
{
    g_dial.mode = mode;
    g_ims_patch_home_domain = g_dial.mode == DIAL_SIP_LEARNED;
    dial_state_save_mode();

    write_dca_configs();
    return push_dca_configs();
}

/* Stores the mode and restarts IMS through the daemon's own path. */
void dial_selection_apply(dial_format_t mode, const char *done_message)
{
    if (store_mode(mode) != 0)
    {
        write_status("error", "Could not load the new config (dca failed)");
        return;
    }
    write_status("applying", "Restarting IMS...");

    /* The daemon's own path: it stops ims_rrm, clears stale routes, restarts, and runs
       reset_radio_if_stalled() when a restart does not register. A raw stop/start left
       the phone needing airplane mode, because restarting ims_rrm alone does not clear
       the same-IP/port collision. A user Apply gets a fresh reset budget. */
    ims_reconnect_reset_radio_budget();
    int ok = reconnect_ims_with_backoff();
    if (!ok && volte_settings_voice_off())
        return; /* turned off meanwhile; that request wrote the status */
    write_status(ok ? "idle" : "error", ok ? done_message : "IMS did not connect");
}

/* After a call ends: in automatic mode, a refused address moves on to the next dial format
   and a connected call confirms the current one. */
void dial_selection_after_call(void)
{
    dial_format_t used, next;
    const char *old;
    char letter;
    bool learned_differs;

    dial_state_scan_log();
    if (g_dial.call.id == 0 || g_dial.call.id == g_last_call_id || g_dial.call.in_progress)
        return;
    g_last_call_id = g_dial.call.id;

    if (g_dial.selection != DIAL_SELECT_AUTO)
    {
        write_status("idle", NULL);
        return;
    }

    /* A call dialled with another mode than the current one predates a switch. */
    if (!volte_call_mode(&g_dial.call, g_dial.imsi, &used) || used != g_dial.mode)
        return;

    if (g_dial.call.connected)
    {
        if (g_dial.auto_state != DIAL_AUTO_CONFIRMED)
        {
            g_dial.auto_state = DIAL_AUTO_CONFIRMED;
            dial_state_save_auto();
            snprintf(g_dial.auto_note, sizeof(g_dial.auto_note), "Calls connect with %s",
                     dial_format_name(g_dial.mode));
        }
        write_status("idle", NULL);
        return;
    }
    if (g_dial.auto_state != DIAL_AUTO_TESTING || !volte_call_refused(&g_dial.call))
    {
        write_status("idle", NULL);
        return;
    }

    letter = dial_format_letter(g_dial.mode);
    if (!strchr(g_dial.failed, letter) && strlen(g_dial.failed) < sizeof(g_dial.failed) - 1)
    {
        size_t n = strlen(g_dial.failed);
        g_dial.failed[n] = letter;
        g_dial.failed[n + 1] = '\0';
    }
    learned_differs = g_dial.learned[0] && strcmp(g_dial.learned, g_dial.imsi) != 0;

    if (!dial_format_auto_next(g_dial.failed, learned_differs, &next))
    {
        /* The network takes no VoLTE call from this phone. Leave ims_rrm stopped so calls use
           3G or 2G, and keep the mode testing started with (the default, or a seeded one) for when
           VoLTE is turned back on. Nothing reconnects while off (voice_off() gates it). */
        dial_format_t first;
        bool have_first = dial_format_from_letter(g_dial.failed[0], &first);

        g_dial.auto_state = DIAL_AUTO_OFF;
        g_dial.off_sim = g_sim.id;
        snprintf(g_dial.auto_note, sizeof(g_dial.auto_note),
                 "Network refused every dial format; VoLTE is off on this network and calls use 3G or 2G");
        dial_state_save_auto();
        log_msg("[BBE] VOLTE_OFF: %s", g_dial.auto_note);
        if (have_first && first != g_dial.mode && store_mode(first) != 0)
            log_msg("[BBE] DCA_FAILED: VoLTE off");
        stop_ims();
        write_status("idle", NULL);
        return;
    }

    old = dial_format_name(g_dial.mode);
    snprintf(g_dial.auto_note, sizeof(g_dial.auto_note),
             "Network refused a call with %d using %s; switched to %s", g_dial.call.code, old,
             dial_format_name(next));
    dial_state_save_auto();
    log_msg("[BBE] DIAL_AUTO: %s", g_dial.auto_note);
    dial_selection_apply(next, "Switched automatically");
}

/* The dial format (g_dial.mode) stays, so turning VoLTE back on returns to it. */
void dial_selection_turn_off(void)
{
    if (dial_call_active())
    {
        write_status("error", "A call is in progress; try again");
        return;
    }
    g_dial.selection = DIAL_SELECT_OFF;
    dial_state_save_auto();
    log_msg("[BBE] VOLTE_OFF: turned off in the settings app; calls use 3G or 2G");
    stop_ims();
    write_status("idle", "VoLTE is off; calls use 3G or 2G");
}

void dial_selection_skip_past_calls(void)
{
    /* Calls from before this start are never evaluated: remember the last one in the log. */
    dial_state_scan_log();
    g_last_call_id = g_dial.call.id;
}

void dial_selection_request(const char *word)
{
    dial_format_t mode;

    /* Apply always reapplies, even the current mode: it is the user's way to bring the live
       config back in line with the stored mode. */
    if (strcmp(word, "off") == 0)
    {
        dial_selection_turn_off();
        return;
    }
    if (strcmp(word, "auto") == 0)
    {
        int was_off = volte_settings_voice_off();

        g_dial.selection = DIAL_SELECT_AUTO;
        g_dial.failed[0] = '\0';
        g_dial.auto_state = DIAL_AUTO_TESTING;
        dial_state_save_auto();
        if (!was_off)
        {
            write_status("idle", "Automatic selection on");
            return;
        }

        /* IMS was left stopped: bring it back, with a fresh reset budget like Apply. */
        g_dial.auto_note[0] = '\0';
        write_status("applying", "Turning VoLTE back on...");
        ims_reconnect_reset_radio_budget();
        int ok = reconnect_ims_with_backoff();
        if (!ok && volte_settings_voice_off())
            return;
        write_status(ok ? "idle" : "error", ok ? "VoLTE is back on" : "IMS did not connect");
        return;
    }
    if (!dial_format_from_name(word, &mode))
    {
        write_status("error", "Unknown dial mode");
        return;
    }
    if (mode == DIAL_SIP_LEARNED && g_dial.learned[0] == '\0')
    {
        write_status("error", "No learned domain seen on this network");
        return;
    }
    if (mode == DIAL_SIP_LEARNED && strcmp(g_dial.learned, g_dial.imsi) == 0)
    {
        write_status("error", "The learned domain is the IMSI domain: use sip-imsi");
        return;
    }
    if (dial_call_active())
    {
        write_status("error", "A call is in progress; try again");
        return;
    }

    g_dial.selection = DIAL_SELECT_MANUAL;
    g_dial.auto_state = DIAL_AUTO_TESTING;
    dial_state_save_auto();
    dial_selection_apply(mode, "Applied");
    return;
}
