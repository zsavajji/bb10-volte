#ifndef WIFI_PATCHES_H
#define WIFI_PATCHES_H

/* Writes the patched epdg VPN adapter to the init folder, trusts it and links it where vpn_pps looks
   for a debug adapter. Returns 1 when in place. */
int wifi_patches_link_epdg_adapter(void);

/* Path of a trusted copy of vpn_pps with its EAP-AKA answer fixed, rewritten on each call, or the
   system binary on another build. */
const char *wifi_patches_vpn_pps_binary(void);

/* Path of a trusted copy of iked that asks the ePDG for the P-CSCF with the standard attributes, rewritten on
   each call, or the system binary on another build. */
const char *wifi_patches_iked_binary(void);

#endif /* WIFI_PATCHES_H */
