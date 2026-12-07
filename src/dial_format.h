#ifndef DIAL_FORMAT_H
#define DIAL_FORMAT_H

/* Pure dial-format rules. No QNX or daemon dependencies, so tests/test_volte_settings.c can
 * exercise them on the host. */

/* Letter for a mode in the failed list: 't' tel, 'i' sip-imsi, 'l' sip-learned, 0 otherwise. */
char volte_mode_letter(const char *mode);
const char *volte_mode_from_letter(char letter);

/* Next mode to try, skipping modes whose letter is in failed. Order: tel, sip-learned (only when
   learned_differs), sip-imsi. NULL when all candidates failed. */
const char *volte_auto_next(const char *failed, int learned_differs);

#endif /* DIAL_FORMAT_H */
