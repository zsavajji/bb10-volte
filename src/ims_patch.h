#ifndef IMS_PATCH_H
#define IMS_PATCH_H

#include <stddef.h>

/* The home-domain patch is applied only when this is set; otherwise its site is reverted to
   the stock bytes. Set from the dial mode: sip-learned = 1. */
extern int g_ims_patch_home_domain;

/* The RTCP-bandwidth patch is applied only when this is set. Set from data/rtcp-bw-<carrier id>. */
extern int g_ims_patch_rtcp_bw;

/* Applies the byte patches still missing. 1 if it changed bytes, 0 if all are there already,
   -1 and no change if a site holds neither the stock nor the patched bytes. */
int ims_patch_buffer(unsigned char *buf, size_t len);

/* Writes dst as the patched src. 1 when written, 0 when src already carries the patches (dst is
   left alone), -1 if src is not the known build. src and dst may be the same file. */
int ims_patch_file(const char *src, const char *dst);

/* Path ims_rrm should be started from: /radio/bin/ims_rrm, which resolves to a patched copy (ours,
   rebuilt if a reinstall emptied it, or another addon's) or is stock on an unknown build.
   Our own copy instead if the link to it can't be made. */
const char *ims_rrm_binary(void);

/* Writes the patched epdg VPN adapter (its capabilities struct fixed for this vpn_pps) to the init
   folder, trusts it and links it where vpn_pps looks for a debug adapter. 1 when in place. */
int epdg_adapter_link(void);

/* Path of a trusted copy of vpn_pps with its EAP-AKA answer bug fixed, rewritten on each call, or
   the system binary if this is another build. */
const char *vpn_pps_binary(void);

#endif /* IMS_PATCH_H */
