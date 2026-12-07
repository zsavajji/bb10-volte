#ifndef WIFI_CALLING_H
#define WIFI_CALLING_H

#include <stdbool.h>

extern int g_wifi_calling; /* data/epdg-<id> was found at the last write_dca_configs() */

/* True when the carrier has a gateway file (data/epdg-<id>). */
bool wifi_calling_offered(int carrier_id);

/* Writes the Wi-Fi calling DCA objects for this carrier, sets g_wifi_calling and returns whether
   Wi-Fi calling is on. */
bool wifi_calling_write_dca(int carrier_id);

#endif /* WIFI_CALLING_H */
