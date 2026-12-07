#ifndef DIAL_FORMAT_H
#define DIAL_FORMAT_H

/* Pure dial-format rules. No QNX or daemon dependencies, so tests/test_volte_settings.c can
 * exercise them on the host. The names are what leaves the process (status file, data files,
 * logs, the app's requests). */

#include <stdbool.h>

typedef enum { DIAL_TEL, DIAL_SIP_IMSI, DIAL_SIP_LEARNED } dial_format_t;
typedef enum { DIAL_SELECT_AUTO, DIAL_SELECT_MANUAL, DIAL_SELECT_OFF } dial_selection_t;
typedef enum { DIAL_AUTO_TESTING, DIAL_AUTO_CONFIRMED, DIAL_AUTO_OFF } dial_auto_state_t;

/* "tel", "sip-imsi", "sip-learned". */
const char *dial_format_name(dial_format_t format);
/* false (format untouched) for any other word. */
bool dial_format_from_name(const char *name, dial_format_t *format);

/* The letter of a format in the failed list: 't' tel, 'i' sip-imsi, 'l' sip-learned. */
char dial_format_letter(dial_format_t format);
bool dial_format_from_letter(char letter, dial_format_t *format);

/* The next format to try, skipping those whose letter is in failed. Order: tel, sip-learned (only
   when learned_differs), sip-imsi. false when every candidate failed. */
bool dial_format_auto_next(const char *failed, bool learned_differs, dial_format_t *next);

/* "auto", "manual", "off". */
const char *dial_selection_name(dial_selection_t selection);
/* "testing", "confirmed", "off". */
const char *dial_auto_state_name(dial_auto_state_t state);

#endif /* DIAL_FORMAT_H */
