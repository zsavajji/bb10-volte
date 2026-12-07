#ifndef WIFI_PATCHES_H
#define WIFI_PATCHES_H

/* Writes the patched epdg VPN adapter (its capabilities struct fixed for this vpn_pps) to the init
   folder, trusts it and links it where vpn_pps looks for a debug adapter. 1 when in place. */
int wifi_patches_link_epdg_adapter(void);

/* Path of a trusted copy of vpn_pps with its EAP-AKA answer bug fixed, rewritten on each call, or
   the system binary if this is another build. */
const char *wifi_patches_vpn_pps_binary(void);

#endif /* WIFI_PATCHES_H */
