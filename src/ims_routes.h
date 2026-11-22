#ifndef IMS_ROUTES_H
#define IMS_ROUTES_H

#include <stddef.h>

int parse_route_failure(const char *line, char *host, char *gateway);
void delete_stale_ims_routes(void);
void add_missing_ims_routes(void);
void format_prefix48(const unsigned char addr[16], char *out, size_t size);
void log_pdn_prefixes(void);

#endif /* IMS_ROUTES_H */
