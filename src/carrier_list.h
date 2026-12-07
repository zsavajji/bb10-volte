#ifndef CARRIER_LIST_H
#define CARRIER_LIST_H

#include <stddef.h>


#define CARRIER_DB_NAME    "carrierIds.xml"
#define CARRIER_STOCK_NAME "carrierIds.stock.xml"
#define CARRIER_APNS_NAME  "carrier-apns.tsv"

/* Bump CARRIER_LIST_GEN when the generated list or APN table changes for the same download: the next
   start then downloads again instead of waiting out the 30 days. */
#define CARRIER_GEN_NAME   "carrier-list.gen"
#define CARRIER_LIST_GEN   "2"

/* Copies the stock carrierIds.xml, which the link hides once it exists. */
int carrier_list_save_stock(const char *src, const char *dst);

/* Appends the AOSP carriers the stock list lacks, leaving stock rows byte-identical, and writes the
   Android APNs of every carrier with usable ones: one line per new carrier, and one per stock row,
   keyed id:mcc:mnc:gid. textpb is NUL terminated. Returns 0 on success, -1 on error, and then the
   output files are untouched. */
int carrier_list_generate(const char *textpb, const char *apns_xml, size_t apns_len,
                            const char *stock_path, const char *out_db, const char *out_apns);

#endif /* CARRIER_LIST_H */
