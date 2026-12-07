#ifndef CARRIER_LIST_FETCH_H
#define CARRIER_LIST_FETCH_H

/* Downloads the AOSP lists over verified HTTPS, then generates. 0 on success. */
int carrier_list_fetch(const char *stock_path, const char *out_db, const char *out_apns);

#endif /* CARRIER_LIST_FETCH_H */
