#ifndef WIFI_CALLING_H
#define WIFI_CALLING_H

#include <stdbool.h>

extern int g_wifi_calling; /* Wi-Fi calling was on at the last ims_dca_write() */

/* True when an ePDG gateway is known for the SIM's network (the cached DNS answer). */
bool wifi_calling_offered(void);

/* Looks up the SIM network's ePDG gateways, writes the Wi-Fi calling DCA objects, sets g_wifi_calling and
   returns whether Wi-Fi calling is on: a gateway is known and the switch is on. */
bool wifi_calling_write_dca(void);

#endif /* WIFI_CALLING_H */
