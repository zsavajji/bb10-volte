#ifndef DIAL_SIP_LOG_H
#define DIAL_SIP_LOG_H

#include "dial_format.h"

#include <stddef.h>
#include <stdbool.h>

/* Pure parsers for ims_rrm's sip log: no QNX or daemon dependencies, so tests can feed them text on the host. */

/* The domain of our own registered identity, from ims_rrm's sip log: the P-Associated-URI header or the
 * aor of the reg-event NOTIFY. From/To and the reginfo <uri> are not read. The operator's own domain
 * wins; with none, the first .3gppnetwork.org (IMSI-derived) one is returned. anonymous.invalid is
 * skipped. Returns 1 with the domain in out, or 0 with out empty. */
int dial_sip_log_learned_domain(const char *slog, char *out, size_t out_len);

/* Last outgoing call. result: "connected", "503 (1:223)", "failed (code)", "in progress", "no call seen"
 * or "unknown"; uri: the R-URI domain ("tel:" for a tel URI). The number is never copied out: id is a
 * hash of the call's createOutDialog line, 0 when there is no call. */
typedef struct
{
    char result[48];
    char uri[64];
    int code;          /* final SIP code from onDialogEnded, 0 if none */
    int connected;     /* the dialog reached state 2 (answered) */
    int in_progress;
    int no_bearer;     /* the network named INSUFFICIENT_BEARER_RESOURCES: radio coverage, not the address */
    unsigned long id;
} dial_call_t;

void dial_sip_log_last_call(const char *slog, dial_call_t *call);

/* 1 when the network refused the call's address: never connected and code 503. 403/404/484 are left out,
   since a misdialled number gets those too; our own 580, 486 and 487 are not refusals, nor a 503 for want of
   a voice bearer (weak LTE). */
int dial_call_refused(const dial_call_t *call);

/* The dial format a call used, from its R-URI: DIAL_TEL for "tel:", DIAL_SIP_IMSI when the domain equals
   imsi_domain, DIAL_SIP_LEARNED for any other. false when unknown or empty. */
bool dial_call_format(const dial_call_t *call, const char *imsi_domain, dial_format_t *format);

#endif /* DIAL_SIP_LOG_H */
