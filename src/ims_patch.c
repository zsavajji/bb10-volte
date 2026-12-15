#include "ims_patch.h"
#include "platform_patch.h"
#include "platform_paths.h"
#include "platform_log.h"
#include "wifi_calling.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/pathmgr.h>

#define SYSTEM_PATH "/radio/bin/ims_rrm"
#define IMS_RRM_SIZE 4787852 /* Size of the supported ims_rrm build, patched or not. */

/* Set only for a carrier that uses its own learned domain; otherwise the site is reverted to stock. */
int g_ims_patch_home_domain = 0;

/* Set only for a carrier that ships data/rtcp-bw-<id>; otherwise the site is reverted to stock. */
int g_ims_patch_rtcp_bw = 0;

/* Tests, set only for a carrier with data/ims-reinit-<id>, data/ims-pani-<id> or data/ims-ua-<id>. */
int g_ims_patch_reinit = 0;
int g_ims_patch_pani = 0;
int g_ims_patch_ua = 0;

enum
{
    PATCH_HOME = 1, /* only with g_ims_patch_home_domain */
    PATCH_RTCP,     /* only with g_ims_patch_rtcp_bw */
    PATCH_WIFI,     /* only with Wi-Fi calling on (g_wifi_calling) */
    PATCH_REINIT,   /* only with g_ims_patch_reinit */
    PATCH_PANI,     /* only with g_ims_patch_pani */
    PATCH_UA,       /* only with g_ims_patch_ua */
    PATCH_RETIRED   /* retired: always reverted to stock */
};

static const patch_t patches[] = {
    /* SDP parser: skip an e= line it cannot parse instead of failing the call. */
    {0x2086ae, 2, {0x68, 0xb9}, {0x0d, 0xe0}, PATCH_ALWAYS},
    /* Caller ID: always show the user part, not user@host, for numbers without a '+'. */
    {0xd9ffa, 2, {0x08, 0xd0}, {0x00, 0xbf}, PATCH_ALWAYS},
    /* SDP answer: copy the offered AMR/AMR-WB mode-set instead of sending our own (default CopyRemoteModeSet to 1). */
    {0x24c6d8, 2, {0x00, 0x21}, {0x01, 0x21}, PATCH_ALWAYS},
    {0x24c700, 2, {0x00, 0x21}, {0x01, 0x21}, PATCH_ALWAYS},
    /* Incoming calls: start the session with its ignore-RTP flag set, so early RTP cannot open the speaker before answer. */
    {0x1b2576, 8, {0x00, 0xf0, 0x06, 0xfb, 0x00, 0x28, 0x2e, 0xd0},
     {0x01, 0x20, 0x84, 0xf8, 0xc0, 0x05, 0x2e, 0xe0}, PATCH_ALWAYS},
    {0x1b25bc, 8, {0x00, 0xf0, 0xe3, 0xfa, 0x60, 0xb1, 0x16, 0xa9},
     {0x01, 0x20, 0x84, 0xf8, 0xc0, 0x05, 0x0b, 0xe0}, PATCH_ALWAYS},
    {0x1b2956, 8, {0x00, 0xf0, 0x16, 0xf9, 0x00, 0x28, 0x2e, 0xd0},
     {0x01, 0x20, 0x84, 0xf8, 0xc0, 0x05, 0x2e, 0xe0}, PATCH_ALWAYS},
    {0x1b299c, 8, {0x00, 0xf0, 0xf3, 0xf8, 0x60, 0xb1, 0x14, 0xa9},
     {0x01, 0x20, 0x84, 0xf8, 0xc0, 0x05, 0x0b, 0xe0}, PATCH_ALWAYS},
    /* Incoming calls: alert the phone only once, so a precondition UPDATE after the first 180 does not trigger a second alert. */
    /* ponytail: onDialogRequest clears the alerted byte after an SDP request in state 11; needs a byte nothing else clears. */
    {0x1a5460, 14, {0x06, 0xf0, 0xfb, 0xfc, 0x70, 0xb1, 0x4a, 0xa9, 0x08, 0x23, 0xdf, 0xf8, 0xd8, 0x25},
     {0x94, 0xf8, 0x61, 0x3a, 0xb3, 0xb9, 0x01, 0x23, 0x84, 0xf8, 0x61, 0x3a, 0x0a, 0xe0}, PATCH_ALWAYS},
    /* Forked early dialogs: ignore a failed media negotiation once an answer is in use, instead of hanging up with 486. */
    {0x19f098, 16, {0x0c, 0xf0, 0xe2, 0xfe, 0x50, 0xb1, 0x04, 0x23, 0x15, 0x93, 0x58, 0x4b, 0x15, 0xa9, 0x58, 0x4a},
     {0xd4, 0xf8, 0x1c, 0x04, 0x00, 0x28, 0x08, 0xd1, 0x00, 0x22, 0x20, 0x46, 0x4f, 0xf4, 0xf3, 0x71}, PATCH_ALWAYS},
    {0x19f0a8, 10, {0x7b, 0x44, 0x7a, 0x44, 0x03, 0xf5, 0x19, 0x73, 0xe8, 0xf7},
     {0x01, 0x23, 0x00, 0x92, 0xff, 0xf7, 0x36, 0xfa, 0x53, 0xe0}, PATCH_ALWAYS},
    {0x19f0b2, 8, {0x66, 0xfe, 0x00, 0x22, 0x20, 0x46, 0x4f, 0xf4},
     {0x01, 0x20, 0x84, 0xf8, 0x60, 0x0a, 0x4f, 0xe0}, PATCH_ALWAYS},
    /* Early media: do not start it for an ignored fork, so the local ringback tone keeps playing. */
    {0x19dc46, 10, {0x0e, 0xf0, 0x08, 0xf9, 0x70, 0xb1, 0x22, 0xa9, 0x08, 0x23},
     {0x95, 0xf8, 0x60, 0x3a, 0x03, 0xb1, 0x00, 0x26, 0x0c, 0xe0}, PATCH_ALWAYS},
    /* Ringback: play the local tone on a 183 while dialling, not only on a 180. */
    {0xd50cc, 2, {0x34, 0xd1}, {0x20, 0xd1}, PATCH_ALWAYS},
    {0xd5102, 16, {0x38, 0x46, 0x18, 0xf0, 0xfe, 0xfe, 0x05, 0x21, 0x2a, 0x46, 0x33, 0x46, 0x00, 0x95, 0x01, 0x95},
     {0x20, 0x46, 0x22, 0x99, 0x04, 0x22, 0x33, 0x46, 0xf7, 0xf7, 0xe3, 0xfb, 0x22, 0xe1, 0x02, 0x2b}, PATCH_ALWAYS},
    {0xd5112, 4, {0x02, 0x95, 0xcd, 0xf8}, {0xdc, 0xd0, 0x10, 0xe0}, PATCH_ALWAYS},
    /* Early dialogs: do not send a BYE to the other forks on answer, since the network ends them and a BYE would end the call. */
    {0x16f8bc, 2, {0x91, 0xe0}, {0x94, 0xe0}, PATCH_ALWAYS},
    /* IMS IPsec: request 3DES from the VPN when the network offers only des-ede3-cbc. */
    {0x3da163, 5, {0x00, 0x00, 0x00, 0x00, 0x00}, {0x33, 0x64, 0x65, 0x73, 0x00}, PATCH_ALWAYS},
    {0x64d90, 4, {0x1e, 0x44, 0x30, 0x00}, {0xe3, 0x54, 0x37, 0x00}, PATCH_ALWAYS},
    {0xe89b8, 4, {0x9a, 0x07, 0x28, 0x00}, {0x5f, 0x18, 0x2f, 0x00}, PATCH_ALWAYS},
    /* IMS IPsec: build the 3DES key as CK1 || CK2 || CK1 instead of zero-padding it. */
    {0xeb2c8, 16, {0x05, 0xdd, 0x28, 0x46, 0xb9, 0x69, 0x1a, 0x46, 0xfd, 0xf7, 0xb6, 0xfd, 0x14, 0xe0, 0xdf, 0xf8},
     {0x1a, 0xdd, 0x05, 0xeb, 0x43, 0x00, 0x29, 0x46, 0xba, 0x69, 0xa2, 0xeb, 0x43, 0x02, 0x6f, 0xf7}, PATCH_ALWAYS},
    {0xeb2d8, 4, {0x10, 0x0a, 0x78, 0x44}, {0x74, 0xed, 0x11, 0xe0}, PATCH_ALWAYS},
    /* Incoming calls: answer with SDP while ringing when the INVITE has no precondition tag, as for one that has
       it. The stack is set up for it (MediaDialog.EarlySdp 2, Send183Before180 1: a 183 with the SDP answer, then
       the 180), but onDialogStart passes sendEarlyProgressMessage its "preconditions disabled" flag for such an
       INVITE, and that flag skips both steps: the answer went out in the 200 OK, so the voice bearer and the
       caller's codec were only set up after answer. On Koodo a third of the incoming calls were dropped at
       answer that way and none of the first 16 with this patch; why the network minds is not known. The flag
       becomes 0; the precondition state of such a call is the null policy's, always 0, so the
       180 is still sent, about 1.2 s after the 183. Media still starts at answer. */
    {0x1afb14, 2, {0x01, 0x21}, {0x00, 0x21}, PATCH_ALWAYS},
    /* Every Wi-Fi calling site is PATCH_WIFI: with Wi-Fi calling off they keep the stock bytes, as in 2.50. */
    /* Wi-Fi calling: swap the MCC and MNC arguments of the NAI realm. */
    {0x315318, 4, {0x00, 0x97, 0x01, 0x90}, {0x00, 0x90, 0x01, 0x97}, PATCH_WIFI},
    /* Wi-Fi calling: swap the MCC and MNC arguments of the ePDG gateway name. */
    {0x315292, 6, {0x2b, 0x46, 0x7a, 0x44, 0x00, 0x90}, {0x03, 0x46, 0x7a, 0x44, 0x00, 0x95}, PATCH_WIFI},
    /* Wi-Fi calling: mark Wi-Fi as connected when the ePDG connection is configured, so the VPN login starts. */
    {0x30d954, 2, {0x02, 0x21}, {0x03, 0x21}, PATCH_WIFI},
    /* Wi-Fi calling: ask for a VPN session update on every Wi-Fi change, so the login returns after a reconnect. */
    {0x3156da, 2, {0x02, 0xd4}, {0x02, 0xe0}, PATCH_WIFI},
    /* Wi-Fi calling: reset the retry count to 10 once connected, so a logout on Wi-Fi loss is not a failed last retry. */
    /* ponytail: ten real failures still end with nothing to restart the request; handle it when an unreachable ePDG matters. */
    {0x3138e0, 4, {0xc4, 0xf8, 0x58, 0x80}, {0x0a, 0x23, 0xa3, 0x65}, PATCH_WIFI},
    /* Wi-Fi calling: treat a Wi-Fi interface like any other in the interface-switch check, so a REGISTER rejection does not loop. */
    {0xc5768, 4, {0x00, 0xf1, 0xc3, 0x87}, {0x00, 0xbf, 0x00, 0xbf}, PATCH_WIFI},
    /* Wi-Fi calling: never rove a service onto plain Wi-Fi when it has no ePDG, as the rove manager does in the seconds
       before cellular-control hands over the ePDG config; that dropped the LTE registration in progress. */
    {0x3179b2, 2, {0x95, 0xf8}, {0x3c, 0xe0}, PATCH_WIFI},
    /* Wi-Fi calling: getLocalAddress (0x256746) walks getifaddrs() for the socket's interface and skips entries without
       IFF_UP. cellular-control leaves an interworking alias down each time it binds it, so the IPsec ports were reserved
       on an uninitialised address and the protected REGISTER was never answered; ims_rrm then stays in Registering
       (seen on Vodafone UA: stuck for three minutes, until the restart). The SIP stack already binds and sends on the down
       alias (its 401 came back), so only this lookup needs the flag ignored. It is always called with an interface
       name. Untested on a phone: wifi_alias_raise() stays until it is confirmed. */
    {0x25692a, 2, {0x5f, 0xd5}, {0x00, 0xbf}, PATCH_WIFI},
    /* Wi-Fi calling: send the ims bearer's current address (private_ipv6_request) as private_ipv6_override too,
       instead of the local_ip ims_rrm published at its last registration. iked puts the override on the tunnel,
       and alias0 and ims_rrm keep the bearer address; Vodafone UA hands out the same /64 with its own interface ID,
       and the old local_ip goes stale when our carrier reload re-creates the PDN (seen on Vodafone UA). */
    {0x314402, 2, {0x48, 0xb1}, {0xd0, 0xb1}, PATCH_WIFI},
    {0x31440a, 4, {0x02, 0x46, 0x20, 0xb1}, {0x06, 0x46, 0xa8, 0xb1}, PATCH_WIFI},
    {0x314414, 16, {0x46, 0xf5, 0xb4, 0xef, 0x83, 0x4b, 0xfe, 0x58, 0xd6, 0xf8, 0x74, 0x31, 0x5b, 0xb1, 0xe0, 0x68},
     {0x32, 0x46, 0x46, 0xf5, 0xb4, 0xef, 0x00, 0xbf, 0x00, 0xbf, 0x00, 0xbf, 0x00, 0xbf, 0x00, 0xbf}, PATCH_WIFI},
    {0x314424, 8, {0x01, 0x21, 0xf9, 0xf7, 0xbb, 0xf8, 0x30, 0xb1},
     {0x00, 0xbf, 0x00, 0xbf, 0x00, 0xbf, 0x00, 0xbf}, PATCH_WIFI},
    {0x314430, 4, {0xd6, 0xf8, 0x74, 0x21},
     {0x32, 0x46, 0x00, 0xbf}, PATCH_WIFI},
    /* Wi-Fi calling: copy the NAI into an empty localid (retired, replaced by the base64 patch below). */
    {0x315454, 14, {0x0c, 0x4b, 0x40, 0xf6, 0x9b, 0x41, 0x11, 0x4a, 0xeb, 0x58, 0x7a, 0x44, 0xb5, 0x32},
     {0x06, 0xf1, 0x80, 0x01, 0x30, 0x46, 0x80, 0x22, 0x45, 0xf5, 0xf4, 0xef, 0x06, 0xe0}, PATCH_RETIRED},
    /* Wi-Fi calling: send SHA-256 for any proposal hash other than sha1. */
    {0x316614, 4, {0x90, 0x20, 0x03, 0x00}, {0xaf, 0xe1, 0xce, 0xff}, PATCH_WIFI},
    {0x31661c, 4, {0x80, 0x20, 0x03, 0x00}, {0x9f, 0xe1, 0xce, 0xff}, PATCH_WIFI},
    {0x316644, 4, {0xa8, 0x1e, 0x03, 0x00}, {0xc7, 0xdf, 0xce, 0xff}, PATCH_WIFI},
    /* Wi-Fi calling: write localid as the base64 of the NAI, which iked decodes. */
    {0x315360, 16, {0x2d, 0xe9, 0xf0, 0x43, 0x0e, 0x46, 0x44, 0x49, 0x85, 0xb0, 0x44, 0x4d, 0x07, 0x22, 0x79, 0x44},
     {0xf0, 0xb5, 0x0a, 0x46, 0x01, 0xf1, 0x80, 0x01, 0x16, 0x4f, 0x7f, 0x44, 0x0b, 0x78, 0x2b, 0xb3}, PATCH_WIFI},
    {0x315370, 16, {0x04, 0x46, 0x7d, 0x44, 0x45, 0xf5, 0xc2, 0xed, 0x38, 0xb1, 0x41, 0x49, 0x20, 0x46, 0x07, 0x22},
     {0x4c, 0x78, 0x00, 0x2c, 0x0c, 0xbf, 0x00, 0x25, 0x8d, 0x78, 0x18, 0x04, 0x40, 0xea, 0x04, 0x20}, PATCH_WIFI},
    {0x315380, 16, {0x79, 0x44, 0x45, 0xf5, 0xbc, 0xed, 0x00, 0x28, 0x64, 0xd1, 0x3e, 0x4b, 0xef, 0x58, 0x07, 0xf1},
     {0x28, 0x43, 0x86, 0x0c, 0xbe, 0x5d, 0x02, 0xf8, 0x01, 0x6b, 0xc0, 0xf3, 0x05, 0x36, 0xbe, 0x5d}, PATCH_WIFI},
    {0x315390, 16, {0x4b, 0x00, 0x46, 0xf5, 0x2c, 0xee, 0x04, 0x46, 0x00, 0x28, 0x69, 0xd0, 0x46, 0xf5, 0xcc, 0xef},
     {0x02, 0xf8, 0x01, 0x6b, 0x64, 0xb1, 0xc0, 0xf3, 0x85, 0x16, 0xbe, 0x5d, 0x02, 0xf8, 0x01, 0x6b}, PATCH_WIFI},
    {0x3153a0, 16, {0x00, 0x23, 0x2d, 0x22, 0x04, 0xe0, 0xe1, 0x56, 0x3a, 0x29, 0x08, 0xbf, 0xe2, 0x54, 0x01, 0x33},
     {0x4d, 0xb1, 0x00, 0xf0, 0x3f, 0x06, 0xbe, 0x5d, 0x02, 0xf8, 0x01, 0x6b, 0x03, 0x31, 0xdd, 0xe7}, PATCH_WIFI},
    {0x3153b0, 16, {0x83, 0x42, 0xf8, 0xdb, 0x34, 0x4a, 0x97, 0xf9, 0xa0, 0x30, 0xad, 0x58, 0x9b, 0xb9, 0x97, 0xf9},
     {0x3d, 0x26, 0x02, 0xf8, 0x01, 0x6b, 0x3d, 0x26, 0x02, 0xf8, 0x01, 0x6b, 0x00, 0x26, 0x16, 0x70}, PATCH_WIFI},
    {0x3153c0, 8, {0xa8, 0x30, 0xab, 0xb9, 0x97, 0xf9, 0xb0, 0x30},
     {0xf0, 0xbd, 0x00, 0xbf, 0x61, 0x06, 0x09, 0x00}, PATCH_WIFI},
    /* Wi-Fi calling: the next two helpers fill the unused rest of the function replaced above. */
    /* Read the address of a re-created interface. The network monitor reads each interface's address through a PPS
       reader, and on a rove-up (file 0xf9060) makes a new one only when the interface name changed. An alias that is
       destroyed and comes back with the same name takes its PPS object with it, the old reader never gets another
       event, and ims_rrm keeps sending from the old address: seen on Spark, where the gateway drops the first tunnel
       and gives the second one another prefix. The helper makes the name check also answer "different" when the
       reader holds no address (its IPv4 and IPv6 flags, +0xb0 and +0xb1), as a rove-down leaves it. */
    {0x3153c8, 16, {0xbb, 0xb9, 0x97, 0xf9, 0xb8, 0x30, 0xcb, 0xb9, 0x2e, 0x4b, 0x40, 0xf6, 0x9b, 0x41, 0x03, 0x22},
     {0x10, 0xb5, 0x04, 0x46, 0xe5, 0xf5, 0x27, 0xfb, 0x38, 0xb9, 0x94, 0xf8, 0x6c, 0x00, 0x94, 0xf8}, PATCH_WIFI},
    {0x3153d8, 12, {0x7b, 0x44, 0xb5, 0x33, 0x00, 0x93, 0x2c, 0x4b, 0x28, 0x68, 0x7b, 0x44},
     {0x6d, 0x10, 0x08, 0x43, 0x0c, 0xbf, 0x01, 0x20, 0x00, 0x20, 0x10, 0xbd}, PATCH_WIFI},
    {0xf9262, 4, {0x01, 0xf0, 0xdc, 0xfb}, {0x1c, 0xf2, 0xb1, 0xf8}, PATCH_WIFI},
    /* Keep the LTE and the tunnel's P-CSCF lists apart. The network monitor files each list the rove manager sends
       under the access current at that moment, but at a handover the list comes about a second before the access
       changes: back on LTE, ims_rrm registered with the P-CSCFs of the old connection and nobody answered (Spark,
       75 s without service twice, until our restart). So each sender now marks its list, 0x40 for LTE and 0x80 for
       the tunnel (bits the receiver ignores), and the helper turns the mark into the access. With no access yet
       (right after a start) the list still goes to all of them, as in stock. */
    {0x3153e4, 16, {0x2e, 0xe0, 0x07, 0xf1, 0xa4, 0x08, 0x07, 0xf1, 0xa0, 0x00, 0x0d, 0xe0, 0x07, 0xf1, 0xac, 0x08},
     {0x85, 0x6a, 0x3d, 0xb1, 0x23, 0x68, 0x59, 0x06, 0x48, 0xbf, 0x4f, 0xf4, 0x00, 0x15, 0x19, 0x06}, PATCH_WIFI},
    {0x3153f4, 8, {0x07, 0xf1, 0xa8, 0x00, 0x08, 0xe0, 0x07, 0xf1},
     {0x48, 0xbf, 0x02, 0x25, 0x29, 0x46, 0x70, 0x47}, PATCH_WIFI},
    {0xf3442, 4, {0x85, 0x6a, 0x29, 0x46}, {0x21, 0xf2, 0xcf, 0xff}, PATCH_WIFI},
    {0x30758e, 4, {0x43, 0xf4, 0x00, 0x53}, {0x43, 0xf4, 0x01, 0x53}, PATCH_WIFI},
    {0x30c4dc, 4, {0x43, 0xf4, 0x00, 0x53}, {0x43, 0xf4, 0x02, 0x53}, PATCH_WIFI},
    /* Both senders skip a list equal to the last one sent, and share that one copy, so a list equal to the other
       access's was never sent. The tunnel, which sends once per tunnel, now always sends and leaves the copy to LTE. */
    {0x30c496, 6, {0x80, 0x46, 0x60, 0xb1, 0x2e, 0x4a}, {0x4f, 0xf0, 0x00, 0x08, 0x0b, 0xe0}, PATCH_WIFI},
    {0x30c4ea, 2, {0x38, 0x46}, {0x17, 0xe0}, PATCH_WIFI},
    /* SDP bandwidth: always run the 3GPP RTCP formula, so b=RS and b=RR are not 0. */
    {0x1d9b16, 2, {0x55, 0xdd}, {0x00, 0xbf}, PATCH_RTCP},
    /* SDP bandwidth: read the AudioBandwidth default, since the updated value is 0 at offer time. */
    {0x1d9c1c, 2, {0xe7, 0x15}, {0xef, 0x15}, PATCH_RTCP},
    /* Wi-Fi calling: when the IMS address or interface changes while registered, register from scratch (new
       Call-ID, sec-agree back to its initial state) as after a loss of connectivity, in place of a refresh
       REGISTER. The refresh carries the old registration's security associations: after an LTE to Wi-Fi handover
       the network answered its second REGISTER with a 4xx and ims_rrm stayed unregistered, and after Wi-Fi went
       away the refreshes sent from the new LTE address got no answer at all. The site is the test for "no
       registered bindings" in the function the address-change handler calls (file 0x1fc004): without the branch
       it always takes the path that resets and registers every binding (0x1f9d38 with newCallId), and logs
       "No registrations" when it does. Untested on a phone. */
    {0x1fc032, 2, {0x53, 0xd1}, {0x00, 0xbf}, PATCH_WIFI},
    /* Wi-Fi calling: always tell the rove manager when a registration completes. ifcRegisterStatus (file
       0xf2e44) keeps one "registered" flag per access type and stays silent when the flag already holds the new
       value. A de-registration clears only the flag of the access current at that moment, so after a switch of
       access the other flag stays set, and the next registration on that access was never reported: the rove
       manager kept IMS on cellular, roved out of Wi-Fi when a call arrived, and the call was lost (seen on Koodo).
       "cmp flag, new" becomes "orrs flag, new", so only a de-registration with the flag already clear is
       skipped. */
    {0xf2ed4, 2, {0xb3, 0x42}, {0x33, 0x43}, PATCH_WIFI},
    /* Keep track of a REGISTER whose send failed, so its transaction timeout leads to a retry. Register (file
       0x1f9a16) records the transaction's branch on the registration object (0x1f7988) only when the send
       succeeded; on a failed send it still moves to AuthRegister, and the timeout that follows is dropped as
       "Branch ID ... is not the latest", so ims_rrm stays unregistered until something restarts it. Seen after an
       ims_rrm restart that keeps the address (LTE, or a tunnel): the protected REGISTER's TCP connect from the
       fixed port 50000 got "Address already in use" (the old process's connection) and privateSend() failed.
       "cbnz r0" becomes "b": the branch is always recorded, the timeout reaches onRegistrationFailed (-1 Timeout)
       and its retry plan. Confirmed on the Classic over LTE (2026-12-14): retry 32 s after the failed send,
       registered 2 s later. */
    {0x1f9a30, 2, {0x50, 0xb9}, {0x0a, 0xe0}, PATCH_ALWAYS},
    /* Retry soon when the network closes the connection of an unanswered REGISTER. The SIP client's handler for a
       closed TCP connection (file 0x14e780, vtable slot 0x461eb4) acts only once registered, so while registering
       only the 32 s transaction timeout ended the attempt. CoopVoce closes about one first connection in four (6 of
       22 radio cycles), right after accepting it and whatever we send; the next P-CSCF then answers. The slot now
       points to a helper that looks for a client REGISTER still waiting for its first answer and sets its timeout to
       3 s, after which the stock retry plan goes on with the next P-CSCF; then it runs the stock handler. An answer
       within the 3 s wins as before. Only for the unprotected connection and a REGISTER without Security-Verify,
       since a network may close the first connection after its 401 while the protected REGISTER is pending. The helper
       fills the end of the "Dumping SDP" debug string, which is cut after its first line. */
    {0x392b8d, 1, {0x09},
     {0x00}, PATCH_ALWAYS},
    {0x392b90, 16, {0x72, 0x73, 0x69, 0x6f, 0x6e, 0x20, 0x20, 0x20, 0x20, 0x20, 0x3a, 0x20, 0x25, 0x73, 0x0a, 0x09},
     {0x73, 0xb5, 0x84, 0xb0, 0xd4, 0xf8, 0xbc, 0x30, 0x8b, 0xbb, 0x05, 0x6b, 0x7d, 0xb3, 0xad, 0x68}, PATCH_ALWAYS},
    {0x392ba0, 16, {0x43, 0x72, 0x65, 0x61, 0x74, 0x6f, 0x72, 0x20, 0x20, 0x20, 0x20, 0x20, 0x3a, 0x20, 0x25, 0x73},
     {0x6d, 0xb3, 0xd5, 0xf8, 0x80, 0x60, 0x56, 0xb3, 0x02, 0x93, 0x68, 0x46, 0x31, 0x1d, 0xb6, 0xf5}, PATCH_ALWAYS},
    {0x392bb0, 16, {0x20, 0x25, 0x73, 0x20, 0x25, 0x73, 0x20, 0x25, 0x73, 0x20, 0x25, 0x73, 0x20, 0x25, 0x73, 0x0a},
     {0x07, 0xfc, 0x74, 0x69, 0xa4, 0xb1, 0xa0, 0x68, 0xd0, 0xe9, 0x03, 0x12, 0x11, 0x43, 0x82, 0x6b}, PATCH_ALWAYS},
    {0x392bc0, 16, {0x09, 0x53, 0x65, 0x73, 0x73, 0x69, 0x6f, 0x6e, 0x20, 0x4e, 0x61, 0x6d, 0x65, 0x3a, 0x20, 0x25},
     {0x11, 0x43, 0x0b, 0xd1, 0x80, 0x69, 0x10, 0x49, 0x79, 0x44, 0x85, 0xf6, 0xdc, 0xfc, 0x28, 0xb9}, PATCH_ALWAYS},
    {0x392bd0, 16, {0x73, 0x0a, 0x09, 0x53, 0x65, 0x73, 0x73, 0x69, 0x6f, 0x6e, 0x20, 0x49, 0x6e, 0x66, 0x6f, 0x3a},
     {0x02, 0xa8, 0x04, 0xf1, 0x08, 0x01, 0xe2, 0xf5, 0x11, 0xfa, 0x01, 0xe0, 0x64, 0x68, 0xe9, 0xe7}, PATCH_ALWAYS},
    {0x392be0, 16, {0x20, 0x25, 0x73, 0x0a, 0x09, 0x44, 0x65, 0x73, 0x63, 0x72, 0x2e, 0x20, 0x55, 0x52, 0x49, 0x20},
     {0x68, 0x46, 0x8b, 0xf5, 0xa9, 0xfc, 0x02, 0x9b, 0x4b, 0xb1, 0x28, 0x46, 0x02, 0xa9, 0x40, 0xf6}, PATCH_ALWAYS},
    {0x392bf0, 16, {0x20, 0x3a, 0x20, 0x25, 0x73, 0x0a, 0x09, 0x45, 0x6d, 0x61, 0x69, 0x6c, 0x20, 0x55, 0x52, 0x49},
     {0xb8, 0x32, 0x01, 0x23, 0xa2, 0xf6, 0x98, 0xf8, 0x02, 0xa8, 0xe2, 0xf5, 0xf3, 0xf9, 0x04, 0xb0}, PATCH_ALWAYS},
    {0x392c00, 12, {0x20, 0x20, 0x20, 0x3a, 0x20, 0x25, 0x73, 0x0a, 0x09, 0x50, 0x68, 0x6f},
     {0xbd, 0xe8, 0x73, 0x40, 0xbb, 0xf5, 0xbc, 0xbd, 0x5f, 0x19, 0x00, 0x00}, PATCH_ALWAYS},
    {0x461eb4, 4, {0x81, 0xe7, 0x14, 0x00},
     {0x91, 0x2b, 0x39, 0x00}, PATCH_ALWAYS},
    /* Address change: rebuild the SIP sockets as a sign-in does. onIpAddressChanged (file 0x1561cc) calls
       rebindSockets, which reopens the TCP listener on the address it already had. When LTE gives ims an IPv4
       address and the tunnel an IPv6 one (Vodafone IT), that address is gone and every later REGISTER fails with
       "Transport is not ready". initMyStack (0x1530f0, same argument) drops the sockets and the sec-agree ports
       and opens new ones on the current address, and IMS registers over the tunnel (Vodafone IT, 2.51-97).
       DO NOT SHIP, no data/ims-reinit file comes with the package: initMyStack also starts a sign-in. On a start
       that comes before any P-CSCF is known, and ims_rrm then never registers; at a move each of three events sends
       two REGISTERs, and the return to LTE fails. It needs only the socket reset, only while registered. */
    {0x15625e, 4, {0xf9, 0xf7, 0x3d, 0xff}, {0xfc, 0xf7, 0x47, 0xff}, PATCH_REINIT},
    /* First REGISTER: keep P-Access-Network-Info. With sec-agree on, the config setup (file 0xb88a4) sets
       Ipsec.RemovePANI to 1 for every carrier type but one, and the header is taken out of the unprotected
       REGISTER. Vodafone IT then files a registration over the tunnel as LTE (access-type=3GPP-E-UTRAN-FDD in
       the Path of its 200 OK) and refuses the call with 503; the header changed neither (2.51-98). */
    {0xb8d0e, 2, {0x01, 0x21}, {0x00, 0x21}, PATCH_PANI},
    /* User-Agent: "IM-client/OMA1.0 RIM-IMS" becomes "BlackBerry-VoLTE RIM-IMS", in case a network takes us for
       a chat client (Telekom DE's 503). Untested on a phone. */
    {0x359cd9, 16, {'I', 'M', '-', 'c', 'l', 'i', 'e', 'n', 't', '/', 'O', 'M', 'A', '1', '.', '0'},
     {'B', 'l', 'a', 'c', 'k', 'B', 'e', 'r', 'r', 'y', '-', 'V', 'o', 'L', 'T', 'E'}, PATCH_UA},
    /* Home domain: let the carrier config replace the IMSI-derived domain. */
    {0x8d176, 2, {0x09, 0x0e}, {0x02, 0x0e}, PATCH_HOME},
    /* Home domain, retired variant: left the base slot empty, which stopped registration. */
    {0x8d218, 2, {0x07, 0x2c}, {0x02, 0x2c}, PATCH_RETIRED},
    {0x8d220, 2, {0x22, 0x46}, {0x07, 0x22}, PATCH_RETIRED},
};

#define PATCH_COUNT (sizeof(patches) / sizeof(patches[0]))

int ims_patch_buffer(unsigned char *buf, size_t len)
{
    unsigned wanted = (g_ims_patch_home_domain ? 1u << PATCH_HOME : 0) | (g_ims_patch_rtcp_bw ? 1u << PATCH_RTCP : 0) |
                      (g_wifi_calling ? 1u << PATCH_WIFI : 0) | (g_ims_patch_reinit ? 1u << PATCH_REINIT : 0) |
                      (g_ims_patch_pani ? 1u << PATCH_PANI : 0) | (g_ims_patch_ua ? 1u << PATCH_UA : 0);

    return platform_patch_apply(patches, PATCH_COUNT, buf, len, wanted);
}

/* src and dst may be the same file: src is read fully first and dst is replaced by a rename. */
int ims_patch_file(const char *src, const char *dst)
{
    unsigned char *buf = platform_patch_read(src, IMS_RRM_SIZE);
    int rc;

    if (!buf)
        return -1;

    rc = ims_patch_buffer(buf, IMS_RRM_SIZE);
    if (rc == 1 && platform_patch_write(dst, buf, IMS_RRM_SIZE) != 0)
        rc = -2;

    free(buf);
    return rc;
}

/* The installer links SYSTEM_PATH to <init>/ims_rrm at boot, and another addon installed later can
   link its own patched copy over ours. A reinstall copies the file onto itself, which leaves it
   empty (or stale, if ims_rrm was running). So check whatever SYSTEM_PATH resolves to before each
   start and rebuild our copy if it is unusable. */
const char *ims_patch_rrm_binary(void)
{
    static char path[PATH_BUF];
    int rc;

    snprintf(path, sizeof(path), "%s/ims_rrm", g_init_path);

    rc = ims_patch_file(SYSTEM_PATH, path);
    if (rc == -1)
    {
        /* Drops a link to a broken copy. The real file on the read-only rcfs can't be deleted. */
        unlink(SYSTEM_PATH);
        rc = ims_patch_file(SYSTEM_PATH, path);
    }
    if (rc < 0)
    {
        log_msg(rc == -2 ? "[BBE] IMS_RRM: unpatched (write failed)" : "[BBE] IMS_RRM: unpatched (unknown build)");
        return SYSTEM_PATH;
    }

    /* Already carries our bytes, maybe in another addon's copy stacked on ours. */
    if (rc == 0)
    {
        log_msg("[BBE] IMS_RRM: patched");
        return SYSTEM_PATH;
    }

    /* Files written at runtime are untrusted and can't be executed.
       The addon installer trusts its own files the same way. */
    if (platform_patch_trust(path) != 0)
    {
        log_msg("[BBE] IMS_RRM: unpatched (trust failed)");
        return SYSTEM_PATH;
    }

    /* Same link the installer makes at boot. */
    unlink(SYSTEM_PATH);
    if (pathmgr_symlink(path, SYSTEM_PATH) != 0)
    {
        log_msg("[BBE] IMS_RRM: link failed: %s", strerror(errno));
        return path;
    }

    log_msg("[BBE] IMS_RRM: repaired");
    return SYSTEM_PATH;
}
