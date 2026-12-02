#ifndef MOBILE_DNS_H
#define MOBILE_DNS_H

#include <stddef.h>

/* Mobile DNS override for the internet APN's interface (never the ims PDN or Wi-Fi). Modes:
 * carrier | google | cloudflare | manual. net_pps takes the servers through a net_dyn message on
 * /pps/services/networking/control and republishes them in interfaces/msmN (verified on msm0 on
 * a Q20, 2026-11-28). _CS_RESOLVE is not what the resolver reads, so it is never touched.
 *
 * Data folder: dns-mode holds the setting ("google", "manual,1.2.3.4,5.6.7.8"; missing means
 * carrier), dns-carrier the carrier's own pair "a,b", so a restart can still put it back. */

/* Pure helpers, no QNX. */

/* 1 for a strict dotted quad: four 0-255 parts, no leading zeros, nothing before or after.
   0.0.0.0 and 255.255.255.255 are refused. */
int mobile_dns_valid_ipv4(const char *s);

/* IPv4 servers from the `nameservers:json:["a","b"]` line of a PPS interface object, at most 2.
   IPv6 entries are skipped. Returns the count; unused slots are empty. */
int mobile_dns_parse_nameservers(const char *pps_text, char out[2][16]);

/* The net_dyn message for ifname ("msm0".."msm9"). b NULL or empty sends one server. Length,
   or -1 when ifname or an address is not valid or out is too small. */
int mobile_dns_build_msg(char *out, size_t n, int id, const char *ifname, const char *a,
                         const char *b);

/* The msmN that carries the internet APN: connected and `type::cellular`. Which msmN that is
   depends on the order the PDNs came up: msm0 on the Q20 (2026-11-28 research), msm1 on the
   Classic after an IMS restart the same day, with ims on msm0 as `type::cellular_system`.
   Fills name ("" if none) and text with that interface's PPS object. 1 if found.
   ponytail: assumes the ims PDN is always cellular_system (seen on the Classic only); if a phone
   types it cellular, prefer status_public's default_interface4 when it names an msm. */
int mobile_inet_iface(char *name, size_t name_n, char *text, size_t text_n);

/* The app's string: "carrier" | "google" | "cloudflare" | "manual,<ip>[,<ip>]" (case-sensitive).
   a and b are only filled for manual (b may come back empty). 0, or -1 when it is not valid. */
int mobile_dns_parse_setting(const char *spec, char *mode, size_t mode_n, char *a, size_t a_n,
                             char *b, size_t b_n);

/* google 8.8.8.8/8.8.4.4, cloudflare 1.1.1.1/1.0.0.1. Returns *a, or NULL (and *a, *b NULL) for a
   mode without a preset. */
const char *mobile_dns_preset(const char *mode, const char **a, const char **b);

/* Daemon side. */

/* From the monitor loop, every ~5 s: reads the msmN objects up to the internet one.
   Applies the chosen servers when net_pps (re)learned the carrier's, and puts the carrier's back
   in carrier mode. At most one net_dyn per 10 s, and every 5 min once the same one was sent 3
   times without showing up. */
void mobile_dns_check(void);

/* For the status file: mode, the servers it wants "a,b" (empty for carrier) and the internet
   interface's now. */
void mobile_dns_status(char *mode, size_t mode_n, char *servers, size_t servers_n, char *active,
                       size_t active_n);

/* A setting from the app: saves dns-mode and runs mobile_dns_check() once. 0 ok, -1 not a valid
   setting, -2 dns-mode could not be written (nothing changed). */
int mobile_dns_set(const char *spec);

#endif /* MOBILE_DNS_H */
