#ifndef DIAL_SIP_LOG_H
#define DIAL_SIP_LOG_H

#include "dial_format.h"

#include <stddef.h>
#include <stdbool.h>

/* Pure parsers for ims_rrm's sip log. No QNX or daemon dependencies, so
 * tests/test_volte_settings.c can feed them text on the host. */

/* The domain of our own registered identity, from ims_rrm's sip log: the P-Associated-URI
 * header or the aor of the reg-event NOTIFY. From/To and the reginfo <uri> are not read: they
 * carry the other party and contact IPs. The operator's own domain wins; with none in the log,
 * the first .3gppnetwork.org (IMSI-derived) one is returned. anonymous.invalid is skipped.
 * Returns 1 with the domain in out, or 0 with out empty. */
int dial_sip_log_learned_domain(const char *slog, char *out, size_t out_len);

/* Last outgoing call. result: "connected", "503 (1:223)", "failed (code)", "in progress",
 * "no call seen" or "unknown"; uri: the R-URI domain ("tel:" for a tel URI). The number is never
 * copied out: id is a hash of the call's createOutDialog line, 0 when there is no call. */
typedef struct
{
    char result[48];
    char uri[64];
    int code;          /* final SIP code from onDialogEnded, 0 if none */
    int connected;     /* the dialog reached state 4 */
    int in_progress;
    unsigned long id;
} dial_call_t;

void dial_sip_log_last_call(const char *slog, dial_call_t *call);

/* 1 when the network refused the call's address: never connected and code 503, what EE and
   Telekom DE sent for a dial format they don't route. 403/404/484 are left out: a misdialled
   number gets those too. Our own 580 (preconditions), 486 and 487 are not refusals. */
int dial_call_refused(const dial_call_t *call);

/* The dial format a call used, from its R-URI: DIAL_TEL for "tel:", DIAL_SIP_IMSI when the domain
   equals imsi_domain, DIAL_SIP_LEARNED for any other domain. false when unknown/empty. */
bool dial_call_format(const dial_call_t *call, const char *imsi_domain, dial_format_t *format);

#endif /* DIAL_SIP_LOG_H */
