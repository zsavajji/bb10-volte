#ifndef CARRIER_LOOKUP_H
#define CARRIER_LOOKUP_H

#define CARRIER_IDS_PATH   "/base/etc/carrier/ids/carrierIds.xml"

#ifdef __cplusplus
extern "C" {
#endif

/* Finds the carrier_id for a SIM in a carrierIds.xml, as carrier_mgr does: the longest efgid that
   prefixes gid1 wins, else the network's row without an efgid. gid1 is hex, or NULL/empty when
   unknown. IMSI- and ICCID-limited rows are skipped, since the daemon cannot check them.
   Returns carrier_id (>0), or -1 if not found or on error. */
int carrier_lookup_find_id(const char *ids_path, const char *mcc, const char *mnc, const char *gid1);

/* carrier_lookup_find_id() on the phone's own list, which the addon's link may replace. */
int carrier_lookup_id(const char *mcc, const char *mnc, const char *gid1);

#ifdef __cplusplus
}
#endif

#endif /* CARRIER_LOOKUP_H */
