#ifndef IMS_ROUTES_H
#define IMS_ROUTES_H

#include <stddef.h>

/* The SIP sockets: ports 500xx (protected), 506x and 9900/9950. */
#define SIP_SOCKETS_CMD "netstat -an 2>&1 | grep -E '\\.(500[0-9][0-9]|506[0-9]|99[05]0) '"

int ims_routes_parse_failure(const char *line, char *host, char *gateway);
/* From one netstat line: the remote IPv4 address of an established TCP connection from `local`. */
int ims_routes_parse_peer(const char *line, const char *local, char *host, size_t size);
void ims_routes_clear(void);
void ims_routes_delete_stale(void);
void ims_routes_add_missing(void);
void ims_routes_format_prefix48(const unsigned char addr[16], char *out, size_t size);
void ims_routes_log_pdn_prefixes(void);

/* 1 when an ePDG tunnel is up: an ipsecN interface that is up and holds a non-link-local address. */
int ims_routes_tunnel_up(void);

#endif /* IMS_ROUTES_H */
