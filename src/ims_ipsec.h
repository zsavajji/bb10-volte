#ifndef IMS_IPSEC_H
#define IMS_IPSEC_H

#include <stddef.h>

/* setkey commands that delete every transport-mode SA listed in sad (`setkey -D` output) and every policy in
   spd (`setkey -DP` output) that has a transport-mode request. Tunnel-mode entries are skipped. Returns the
   number of commands written to out, 0 for none, -1 if out is too small (out is then empty). No I/O. */
int ims_ipsec_build_delete(const char *sad, const char *spd, char *out, size_t n);

/* SAs in the kernel, of any mode, or -1 when setkey cannot be run. */
int ims_ipsec_sa_count(void);

/* Deletes the kernel's transport-mode SAs and policies. Only call while ims_rrm is stopped. Returns how many
   entries it asked setkey to delete, 0 when there were none, -1 on failure. */
int ims_ipsec_clear(void);

#endif /* IMS_IPSEC_H */
