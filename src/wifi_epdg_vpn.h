#ifndef WIFI_EPDG_VPN_H
#define WIFI_EPDG_VPN_H

/* Before each ims_rrm start: brings up vpn_pps with the epdg adapter and iked when Wi-Fi calling is
   on, and restores the stock vpn_pps when it is off. */
void wifi_epdg_vpn_prepare(void);

#endif /* WIFI_EPDG_VPN_H */
