#ifndef IMS_ROUTES_H
#define IMS_ROUTES_H

#include <stddef.h>

int ims_routes_parse_failure(const char *line, char *host, char *gateway);
void ims_routes_clear(void);
void ims_routes_delete_stale(void);
void ims_routes_add_missing(void);
void ims_routes_format_prefix48(const unsigned char addr[16], char *out, size_t size);
void ims_routes_log_pdn_prefixes(void);

/* 1 when an ePDG tunnel is up: an ipsecN interface that is up and holds a non-link-local address. */
int ims_routes_tunnel_up(void);

#endif /* IMS_ROUTES_H */
