#ifndef DIAL_SELECTION_H
#define DIAL_SELECTION_H

#include "dial_format.h"

/* What happens to the dial format: a request from the app (off, automatic, a format), the check
   after a call ends, and turning VoLTE off. */

/* Stores the mode and restarts IMS through the daemon's own path. */
void dial_selection_apply(dial_format_t mode, const char *done_message);

/* After a call ends: in automatic mode, a refused address moves on to the next dial format
   and a connected call confirms the current one. */
void dial_selection_after_call(void);

/* The dial format stays, so turning VoLTE back on returns to it. */
void dial_selection_turn_off(void);

/* Calls from before this start are never evaluated. */
void dial_selection_skip_past_calls(void);

/* The mode of a request from the app: "off", "auto" or a dial format. */
void dial_selection_request(const char *mode);

#endif /* DIAL_SELECTION_H */
