#ifndef APP_PARSE_H
#define APP_PARSE_H

#include <stddef.h>

/* Pure parsers for the settings app's request file and a carrier profile's APNs. No QNX or daemon
 * dependencies, so tests/test_volte_settings.c can feed them text on the host. */

/* "mode=sip-learned\nrefresh=1\nrequest=1234\n"; "knob=<name>:<0|1>" is copied to knob as is, and
   "action=restart" or "action=fetch" (restart IMS, download the carrier list) to action. */
int volte_settings_parse_request(const char *text, char *mode, size_t mode_len,
                                 char *request, size_t request_len, int *refresh, int *debug,
                                 char *knob, size_t knob_len, char *action, size_t action_len);

/* APN of one service in a carrier config XML: the <APN> text inside the <ServiceConfiguration>
   whose <Name> is exactly service. out is empty and 0 is returned when there is none. */
int volte_settings_parse_apn(const char *xml, const char *service, char *out, size_t out_len);

#endif /* APP_PARSE_H */
