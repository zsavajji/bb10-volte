#ifndef WIFI_CALLING_H
#define WIFI_CALLING_H

#include <stdbool.h>

extern int g_wifi_calling; /* Wi-Fi calling is on for this daemon start; set only by wifi_calling_decide() */

/* True when an ePDG gateway is known for the SIM's network (the cached DNS answer). */
bool wifi_calling_offered(void);

/* Sets g_wifi_calling and returns it: on when the switch is on and the SIM's network has an ePDG gateway.
   With lookup the gateways are looked up in DNS first (up to 5 s); without, the cached answer is used.
   Called at the start only, before anything reads g_wifi_calling: once from the cache before the profile
   is first applied without LTE, once with a lookup when the network is up. */
bool wifi_calling_decide(bool lookup);

/* Writes the Wi-Fi calling DCA objects for g_wifi_calling. */
void wifi_calling_write_dca(void);

#endif /* WIFI_CALLING_H */
