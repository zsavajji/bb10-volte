#ifndef CARRIER_LIST_APNS_H
#define CARRIER_LIST_APNS_H

#include <stddef.h>

#include "carrier_list_rows.h"

int carrier_list_write_apns(const char *path, const row_list_t *rows, const row_list_t *aosp, const char *apns_xml,
               size_t apns_len);

#endif /* CARRIER_LIST_APNS_H */
