#ifndef APP_REQUESTS_H
#define APP_REQUESTS_H

/* The root side of the settings app. The app only writes a request file in its own sandbox
 * and reads a status file in the shared documents folder; this module does the privileged
 * work: hold the dial mode for the current carrier, learn the operator domain from ims_rrm's sip log, write
 * the DCA config and restart ims_rrm when the mode changes, and build the debug zip.
 *
 * The sip log is read only on a new request (app open, Refresh, Apply), never periodically. */

void volte_settings_init(void);
void volte_settings_poll(void);
/* For loops that block the monitor: VoLTE off and the debug report only, the rest is "busy". */
void volte_settings_poll_busy(void);

/* The phone status PPS changed: after the next call ends, check how its dial format fared. */
void volte_settings_phone_changed(void);

#endif /* APP_REQUESTS_H */
