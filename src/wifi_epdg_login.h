#ifndef WIFI_EPDG_LOGIN_H
#define WIFI_EPDG_LOGIN_H

#include <stddef.h>

/* Length of the stamp that starts each slog2info line, "Mon DD HH:MM:SS.mmm". */
#define EPDG_STAMP_LEN 19

/* Reads iked's login results from `slog2info -b iked` lines: each event is 0 for a login the gateway never
   answered ("Session timeout") or the IKE notify number it refused one with ("Notification=N"), in log order.
   Only lines after the one stamped last_seen count, or every line when last_seen is not in the text; last_seen
   becomes the stamp of the newest such line. Returns the number of events written, at most max_events. */
int wifi_epdg_login_parse(const char *slog, char *last_seen, size_t last_seen_len, int *events, int max_events);

/* Called from the monitor loop with ims_routes_tunnel_up() (wifi may not include ims: ims includes wifi). Logs
   each failed ePDG login and acts on a gateway that never answers, refuses every login or refuses a stale LTE
   address. */
void wifi_epdg_login_check(int tunnel_up);

#endif /* WIFI_EPDG_LOGIN_H */
