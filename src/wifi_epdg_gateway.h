#ifndef WIFI_EPDG_GATEWAY_H
#define WIFI_EPDG_GATEWAY_H

#include <stddef.h>

#define EPDG_GW_MAX 4 /* gateways written into the profile */

typedef char epdg_ip_t[16]; /* dotted IPv4 */

/* Builds the 3GPP operator FQDN of the ePDG (TS 23.003 19.4.2.9), the name Android resolves:
   epdg.epc.mnc<MNC>.mcc<MCC>.pub.3gppnetwork.org, both padded to 3 digits. Returns 0, or -1 when mcc or
   mnc is empty or not a number. */
int wifi_epdg_gateway_fqdn(const char *mcc, const char *mnc, char *out, size_t len);

/* Reads the cached gateways of this network (data/epdg-gw-<mcc>-<mnc>, one IPv4 per line). Returns how
   many, 0 when there is no cache. */
int wifi_epdg_gateway_load(const char *mcc, const char *mnc, epdg_ip_t ips[EPDG_GW_MAX]);

/* Merges a fresh DNS answer into the cached list. An answer sharing any address with the cache keeps the
   cache as it is, so a load balancer answering a different subset each time does not rewrite the profile;
   otherwise the cache becomes the answer, sorted and cut to EPDG_GW_MAX. An empty answer keeps the cache.
   Sorts fresh in place. Returns the new count. */
int wifi_epdg_gateway_merge(epdg_ip_t cached[EPDG_GW_MAX], int n_cached, epdg_ip_t fresh[], int n_fresh);

/* Resolves the network's ePDG FQDN (at most 5 s), and when that gives no address the name data/epdg-networks lists
   for the network, merges the answer into the cache and saves a changed cache. Returns how many gateways the cache
   holds afterwards. */
int wifi_epdg_gateway_refresh(const char *mcc, const char *mnc);

/* 1 when data/epdg-networks marks this network's gateway as needing PFS on the IPsec rekey (the word "pfs" after the
   name). */
int wifi_epdg_gateway_pfs(const char *mcc, const char *mnc);

/* 1 when data/epdg-networks marks this network for the IMEI in the Wi-Fi calling login (the word "imei"), 2 for the
   IMEISV (the word "imeisv"), else 0. */
int wifi_epdg_gateway_imei(const char *mcc, const char *mnc);

/* 1 when the list marks it "ipv4": the login asks the gateway for an IPv4 inner address and P-CSCF, not IPv6. */
int wifi_epdg_gateway_ipv4(const char *mcc, const char *mnc);

#endif /* WIFI_EPDG_GATEWAY_H */
