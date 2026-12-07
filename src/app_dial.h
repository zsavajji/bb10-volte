#ifndef APP_DIAL_H
#define APP_DIAL_H

#include "dial_format.h"

/* What happens to the dial format: a request from the app (off, automatic, a format), the check
   after a call ends, and turning VoLTE off. */

/* Stores the mode and restarts IMS through the daemon's own path. */
void app_dial_apply(dial_format_t mode, const char *done_message);

/* After a call ends: in automatic mode, a refused address moves on to the next dial format
   and a connected call confirms the current one. */
void app_dial_after_call(void);

/* The dial format stays, so turning VoLTE back on returns to it. */
void app_dial_turn_off(void);

/* Calls from before this start are never evaluated. */
void app_dial_skip_past_calls(void);

/* The mode of a request from the app: "off", "auto" or a dial format. */
void app_dial_request(const char *mode);

#endif /* APP_DIAL_H */
