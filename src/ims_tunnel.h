#ifndef IMS_TUNNEL_H
#define IMS_TUNNEL_H

/* Before ims_rrm or vpn_pps is stopped: with a Wi-Fi calling tunnel up, turns Wi-Fi off and waits for the tunnel
   to go. Does nothing without a tunnel. */
void ims_tunnel_close(void);

/* Turns Wi-Fi back on if ims_tunnel_close() turned it off, in this process or in one that was killed since. */
void ims_tunnel_restore_wifi(void);

#endif /* IMS_TUNNEL_H */
