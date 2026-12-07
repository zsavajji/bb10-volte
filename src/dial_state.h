#ifndef DIAL_STATE_H
#define DIAL_STATE_H

/* The dial format of the carrier and what the settings app shows about it: the stored mode,
 * the learned domain, the automatic selection and the last outgoing call. It is kept in dial-modes,
 * learned-domains and dial-auto in the data directory, and read once at the start. */

#include "dial_sip_log.h"

#define PHONE_STATUS "/pps/services/phone/public/status"

typedef struct
{
    int carrier_id;        /* -1 until loaded */
    char mode[16];         /* "tel", "sip-imsi" or "sip-learned" */
    char learned[128];
    char imsi[64];
    char selection[8];     /* "auto", "manual" or "off" (turned off by the user) */
    char auto_state[12];   /* "testing", "confirmed" or "off" */
    char failed[4];        /* letters of the formats refused while automatic */
    char auto_note[160];
    unsigned long off_sim; /* hash of the SIM VoLTE was turned off with, 0 unknown */
    volte_call_t call;     /* last outgoing call in the SIP log */
} dial_state_t;

extern dial_state_t g_dial;

/* Loads the stored state of the carrier (mode, learned domain, automatic token) and applies the
   new-SIM and learned-domain rules. */
void dial_state_load(int carrier_id);

/* Writes the automatic selection token, or the mode, to the carrier's data file. */
void dial_state_save_auto(void);
void dial_state_save_mode(void);

/* Reads ims_rrm's sip log: the learned domain (stored) and the last outgoing call. */
void dial_state_scan_log(void);

/* 1 while the phone reports an active call. */
int dial_call_active(void);

/* For write_dca_configs(): "tel", "sip-imsi" or "sip-learned", and the learned domain. */
const char *volte_settings_mode(void);
const char *volte_settings_domain(void);

/* 1 while VoLTE is off, either turned off by the user or because automatic selection found every
   dial format refused: IMS stays stopped, calls use 3G. */
int volte_settings_voice_off(void);

/* "auto", "manual" or "off" (turned off by the user). */
const char *volte_settings_selection(void);

#endif /* DIAL_STATE_H */
