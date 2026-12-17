#ifndef APP_STATUS_H
#define APP_STATUS_H

/* The status file the app reads in the shared documents folder. */

#include "switches.h"

#define DOCS_DIR "/accounts/1000/shared/documents"
#define STATUS_PATH DOCS_DIR "/volte-domain.status"

/* The id of the last request handled, echoed in the status file. */
extern char g_app_request_id[32];

/* Rewrites the status file; a NULL message keeps the last one. */
void app_status_write(const char *state, const char *message);

/* The debug report's state ("idle", "running", "done", "error") and its zip name, as shown in the status file. */
void app_status_set_debug(const char *state, const char *file);

/* APNs of the ims and internet services in the carrier config cellular-control reads; empty when unknown. */
void app_read_apns(char *ims, char *internet, size_t len);

/* Whether the app may see and flip this switch now. */
int app_switch_available(switch_id_t id);

#endif /* APP_STATUS_H */
