#include "wifi_patches.h"
#include "wifi_epdg_gateway.h"
#include "sim_identity.h"
#include "platform_patch.h"
#include "platform_paths.h"
#include "platform_file.h"
#include "platform_log.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <sys/pathmgr.h>
#include <sys/stat.h>

/* The stock epdg adapter fills an older capabilities struct than vpn_pps reads, so vpn_pps crashes
   at the first login. These patches write the current layout. */
#define EPDG_ADAPTER_SIZE 58864
enum
{
    PATCH_EPDG_PCSCF6 = 1, /* every network but those marked "ipv4" in data/epdg-networks */
    PATCH_EPDG_IPV4        /* only those */
};
static const patch_t epdg_adapter_patches[] = {
    {0x33e6, 16, {0x06, 0x21, 0x02, 0x23, 0x84, 0xe8, 0x0a, 0x00, 0x3c, 0x21, 0xa1, 0x60, 0x01, 0x23, 0x15, 0x49},
     {0x06, 0x21, 0x02, 0x23, 0x21, 0x60, 0x63, 0x60, 0xa6, 0x60, 0xe3, 0x60, 0x01, 0x23, 0x15, 0x49}, PATCH_ALWAYS},
    {0x33f6, 16, {0x63, 0x61, 0x26, 0x76, 0x79, 0x44, 0x66, 0x74, 0x23, 0x74, 0x66, 0x76, 0xa3, 0x76, 0xe1, 0x61},
     {0xe3, 0x61, 0x23, 0x76, 0x79, 0x44, 0x61, 0x62, 0x3c, 0x21, 0x21, 0x61, 0x66, 0x76, 0x84, 0xf8}, PATCH_ALWAYS},
    {0x3406, 16, {0x84, 0xf8, 0x20, 0x30, 0x84, 0xf8, 0x21, 0x30, 0x84, 0xf8, 0x22, 0x30, 0x84, 0xf8, 0x23, 0x60},
     {0x20, 0x60, 0x84, 0xf8, 0x21, 0x60, 0x84, 0xf8, 0x22, 0x30, 0x84, 0xf8, 0x28, 0x30, 0x84, 0xf8}, PATCH_ALWAYS},
    {0x3416, 12, {0x84, 0xf8, 0x24, 0x60, 0x84, 0xf8, 0x25, 0x60, 0x84, 0xf8, 0x26, 0x30},
     {0x29, 0x30, 0x84, 0xf8, 0x2a, 0x30, 0x84, 0xf8, 0x2e, 0x30, 0x00, 0xbf}, PATCH_ALWAYS},
    /* session_create: read the output pointer from the 5th argument, where vpn_pps passes it. */
    {0x9a58, 4, {0x4f, 0xf4, 0xd6, 0x71}, {0xdd, 0xf8, 0x28, 0x80}, PATCH_ALWAYS},
    /* iked IPC: use the socket directory and name this iked listens on instead of /tmp/iked.sock. */
    {0xa949, 16, {0x55, 0x6e, 0x61, 0x62, 0x6c, 0x65, 0x20, 0x74, 0x6f, 0x20, 0x61, 0x63, 0x63, 0x65, 0x73, 0x73},
     {0x2f, 0x76, 0x61, 0x72, 0x2f, 0x65, 0x74, 0x63, 0x2f, 0x6e, 0x65, 0x74, 0x73, 0x65, 0x63, 0x75}, PATCH_ALWAYS},
    {0xa959, 15, {0x20, 0x25, 0x73, 0x20, 0x69, 0x6e, 0x20, 0x25, 0x64, 0x20, 0x6d, 0x73, 0x65, 0x63, 0x2e},
     {0x72, 0x65, 0x00, 0x2f, 0x2e, 0x69, 0x6b, 0x65, 0x64, 0x2e, 0x73, 0x6f, 0x63, 0x6b, 0x00}, PATCH_ALWAYS},
    /* iked config: replace the fourth flag command, which this iked rejects, with a repeat of the third. */
    {0xc279, 16, {0x73, 0x65, 0x74, 0x20, 0x61, 0x76, 0x6f, 0x69, 0x64, 0x72, 0x65, 0x6b, 0x65, 0x79, 0x63, 0x6f},
     {0x73, 0x65, 0x74, 0x20, 0x73, 0x65, 0x6e, 0x64, 0x6e, 0x6f, 0x63, 0x65, 0x72, 0x74, 0x72, 0x65}, PATCH_ALWAYS},
    {0xc289, 8, {0x6e, 0x66, 0x6c, 0x69, 0x63, 0x74, 0x34, 0x37},
     {0x71, 0x66, 0x6c, 0x61, 0x67, 0x20, 0x31, 0x00}, PATCH_ALWAYS},
    /* iked events: listen on the event socket path iked sends to. */
    {0xa97d, 16, {0x49, 0x4b, 0x45, 0x44, 0x20, 0x66, 0x61, 0x69, 0x6c, 0x65, 0x64, 0x20, 0x74, 0x6f, 0x20, 0x6c},
     {0x2f, 0x76, 0x61, 0x72, 0x2f, 0x65, 0x74, 0x63, 0x2f, 0x6e, 0x65, 0x74, 0x73, 0x65, 0x63, 0x75}, PATCH_ALWAYS},
    {0xa98d, 16, {0x61, 0x75, 0x6e, 0x63, 0x68, 0x20, 0x25, 0x64, 0x00, 0x49, 0x4b, 0x45, 0x44, 0x20, 0x6c, 0x61},
     {0x72, 0x65, 0x2f, 0x2e, 0x76, 0x70, 0x6e, 0x5f, 0x70, 0x70, 0x73, 0x5f, 0x65, 0x70, 0x64, 0x67}, PATCH_ALWAYS},
    {0xa99d, 12, {0x75, 0x6e, 0x63, 0x68, 0x65, 0x64, 0x2c, 0x20, 0x70, 0x69, 0x64, 0x20},
     {0x5f, 0x65, 0x76, 0x65, 0x6e, 0x74, 0x2e, 0x73, 0x6f, 0x63, 0x6b, 0x00}, PATCH_ALWAYS},
    {0x38d0, 4, {0xac, 0x71, 0x00, 0x00}, {0x7d, 0x71, 0x00, 0x00}, PATCH_ALWAYS},
    /* Error mapping: report "no error" as the code this vpn_pps expects, since the adapter's code reads past its error table. */
    /* ponytail: the one error that maps to 27 shows as no error in the vpn_pps log; map the numbering fully if errors need reporting. */
    {0xb4ec, 4, {0x22, 0x00, 0x00, 0x00}, {0x1b, 0x00, 0x00, 0x00}, PATCH_ALWAYS},
    {0xb4f4, 4, {0x22, 0x00, 0x00, 0x00}, {0x1b, 0x00, 0x00, 0x00}, PATCH_ALWAYS},
    {0xb4fc, 4, {0x22, 0x00, 0x00, 0x00}, {0x1b, 0x00, 0x00, 0x00}, PATCH_ALWAYS},
    {0xb504, 4, {0x22, 0x00, 0x00, 0x00}, {0x1b, 0x00, 0x00, 0x00}, PATCH_ALWAYS},
    {0xb50c, 4, {0x22, 0x00, 0x00, 0x00}, {0x1b, 0x00, 0x00, 0x00}, PATCH_ALWAYS},
    {0xb514, 4, {0x22, 0x00, 0x00, 0x00}, {0x1b, 0x00, 0x00, 0x00}, PATCH_ALWAYS},
    {0xb51c, 4, {0x22, 0x00, 0x00, 0x00}, {0x1b, 0x00, 0x00, 0x00}, PATCH_ALWAYS},
    {0xb524, 4, {0x22, 0x00, 0x00, 0x00}, {0x1b, 0x00, 0x00, 0x00}, PATCH_ALWAYS},
    {0xb52c, 4, {0x22, 0x00, 0x00, 0x00}, {0x1b, 0x00, 0x00, 0x00}, PATCH_ALWAYS},
    {0xb534, 4, {0x22, 0x00, 0x00, 0x00}, {0x1b, 0x00, 0x00, 0x00}, PATCH_ALWAYS},
    {0xb53c, 4, {0x22, 0x00, 0x00, 0x00}, {0x1b, 0x00, 0x00, 0x00}, PATCH_ALWAYS},
    {0xb544, 4, {0x22, 0x00, 0x00, 0x00}, {0x1b, 0x00, 0x00, 0x00}, PATCH_ALWAYS},
    {0xb54c, 4, {0x22, 0x00, 0x00, 0x00}, {0x1b, 0x00, 0x00, 0x00}, PATCH_ALWAYS},
    /* EAP-AKA: send the challenge and response as vpn_request and vpn_response sub-commands, as iked requires. */
    {0xad9c, 16, {0x72, 0x65, 0x71, 0x75, 0x65, 0x73, 0x74, 0x20, 0x61, 0x6c, 0x72, 0x65, 0x61, 0x64, 0x79, 0x20},
     {0x76, 0x70, 0x6e, 0x5f, 0x72, 0x65, 0x71, 0x75, 0x65, 0x73, 0x74, 0x0a, 0x76, 0x70, 0x6e, 0x5f}, PATCH_ALWAYS},
    {0xadac, 16, {0x61, 0x63, 0x74, 0x69, 0x76, 0x65, 0x20, 0x66, 0x6f, 0x72, 0x20, 0x74, 0x68, 0x69, 0x73, 0x20},
     {0x72, 0x65, 0x74, 0x72, 0x69, 0x65, 0x76, 0x65, 0x41, 0x4b, 0x41, 0x43, 0x68, 0x61, 0x6c, 0x6c}, PATCH_ALWAYS},
    {0xadbc, 5, {0x73, 0x65, 0x73, 0x73, 0x69},
     {0x65, 0x6e, 0x67, 0x65, 0x00}, PATCH_ALWAYS},
    {0xaede, 16, {0x63, 0x6f, 0x75, 0x6c, 0x64, 0x20, 0x6e, 0x6f, 0x74, 0x20, 0x73, 0x65, 0x6e, 0x64, 0x20, 0x61},
     {0x76, 0x70, 0x6e, 0x5f, 0x72, 0x65, 0x73, 0x70, 0x6f, 0x6e, 0x73, 0x65, 0x0a, 0x76, 0x70, 0x6e}, PATCH_ALWAYS},
    {0xaeee, 16, {0x64, 0x61, 0x70, 0x74, 0x65, 0x72, 0x20, 0x73, 0x65, 0x73, 0x73, 0x69, 0x6f, 0x6e, 0x20, 0x64},
     {0x5f, 0x61, 0x73, 0x73, 0x69, 0x67, 0x6e, 0x41, 0x4b, 0x41, 0x52, 0x65, 0x73, 0x70, 0x6f, 0x6e}, PATCH_ALWAYS},
    {0xaefe, 3, {0x69, 0x73, 0x63},
     {0x73, 0x65, 0x00}, PATCH_ALWAYS},
    {0x4044, 4, {0x45, 0x6f, 0x00, 0x00}, {0x16, 0x6f, 0x00, 0x00}, PATCH_ALWAYS},
    {0x42e8, 4, {0x52, 0x6d, 0x00, 0x00}, {0x26, 0x6d, 0x00, 0x00}, PATCH_ALWAYS},
    /* Status report: hand vpn_pps the net_config struct shifted by one word, so it finds the inner IP. */
    {0x477a, 10, {0x05, 0xf1, 0x1c, 0x00, 0x04, 0x23, 0x08, 0x95, 0x07, 0x93},
     {0x05, 0xf1, 0x20, 0x00, 0x06, 0xf0, 0x15, 0xf9, 0x00, 0xbf}, PATCH_ALWAYS},
    {0xa9ac, 10, {0x2f, 0x74, 0x6d, 0x70, 0x2f, 0x76, 0x70, 0x6e, 0x5f, 0x70},
     {0x04, 0x23, 0x07, 0x93, 0x2b, 0x1d, 0x08, 0x93, 0x70, 0x47}, PATCH_ALWAYS},
    {0x3ac4, 4, {0xc4, 0x70, 0x00, 0x00}, {0xff, 0x6f, 0x00, 0x00}, PATCH_ALWAYS},
    {0x3acc, 4, {0x9f, 0x70, 0x00, 0x00}, {0xe8, 0x6f, 0x00, 0x00}, PATCH_ALWAYS},
    /* Gateway ID: with gwauth pki the adapter sends "set gwidtype ipv4" (its default), and iked then wants
       the reply IDr to be the gateway's own IPv4 address unless a CERT comes with it; Vodafone UA answers
       otherwise (8127 "IDR and data mismatch"). The default now points at the NUL after "ipv4": an empty
       type matches no table entry, so nothing is sent and iked skips the IDr check. The block still runs,
       since it stores the type table that the gwreqidtype block after it reads (skipping it crashed vpn_pps). */
    {0x8a20, 4, {0x51, 0x3a, 0x00, 0x00}, {0x55, 0x3a, 0x00, 0x00}, PATCH_ALWAYS},
    /* Load: with no iked found the adapter launches one, which fails here (EPERM), and then never opens its
       event socket. The daemon starts iked, so always take the "IKED exists" path; the pid is only logged. */
    {0x369c, 2, {0x07, 0xdd}, {0x00, 0xbf}, PATCH_ALWAYS},
    /* Profile check: accept a private_ipv6_override with any prefix up to /128, as for private_ipv6_request. Our
       ims_rrm sends the bearer's address with its /64 there, and a rejected attribute drops the whole profile
       update, so the login goes out with no request and Vodafone UA hands out a new prefix. iked uses only the
       override's 16 address bytes. (it ne -> it hi after cmp r0,#0x80) */
    {0x6bea, 2, {0x18, 0xbf}, {0x88, 0xbf}, PATCH_ALWAYS},
    /* P-CSCF: the adapter writes "set pcscf6 none" (iked then asks the ePDG for P-CSCF addresses) only when the
       profile has no private_ipv6_request, i.e. never on a handover from LTE, where ims_rrm is expected to have
       its LTE P-CSCFs already. It may have none (Spark NZ: Wi-Fi taken before any LTE registration, ims_rrm stuck
       "Locating P-CSCF"), so always ask (cbnz -> nop), and always for IPv6, since the tunnel's inner address is
       IPv6 while ipv6flag is unset in our profile (beq -> nop). */
    {0x879a, 2, {0xb9, 0xb9}, {0x00, 0xbf}, PATCH_ALWAYS},
    {0x87a4, 2, {0x02, 0xd0}, {0x00, 0xbf}, PATCH_EPDG_PCSCF6},
    /* IPv4 tunnel, a test for networks marked "ipv4" (Beeline RU): the adapter reads the profile's ipv6flag into r9
       (missing counts as true; ims_rrm writes false only for a profile named "vzwapp") and with true sends
       "set ipv6flag 1" and "set pcscf6 none", so iked asks the gateway for an IPv6 address only. Beeline's ims APN
       is IPv4 and its gateway answers our login with INTERNAL_ADDRESS_FAILURE right after the SIM's answer
       (3.0.0-14-debug). ldrb.w r9,[sp,#71] -> mov.w r9,#0: no ipv6flag line, and with the stock branch at 0x87a4
       "set pcscf4 none". Never run on a phone: no tunnel here has had an IPv4 inner address, and the default route
       net_pps adds for ipsecN (vpn_pps patch 0x414ba) may then compete with Wi-Fi's own IPv4 default. */
    {0x874a, 4, {0x9d, 0xf8, 0x47, 0x90}, {0x4f, 0xf0, 0x00, 0x09}, PATCH_EPDG_IPV4},
    /* Dead peer detection: the adapter writes "set dpddelay <profile dpd>", 0 (iked: NO_DPD) when the profile has
       none, and ims_rrm leaves its 240 s out of the profile for SIM (eap_aka) logins. With no DPD a tunnel the
       ePDG has dropped stays "up" until the next SIP refresh fails. Default 240 s, ims_rrm's own value; operator
       modem profiles use 90-4200 s (Telus 900). (movs r3, #0 -> #240) */
    {0x8e2a, 2, {0x00, 0x23}, {0xf0, 0x23}, PATCH_ALWAYS},
};

/* vpn_pps loads libvpn_adapter_<name>_g.so instead of the stock adapter when it is a newer regular
   file. The patched copy lives in the init folder (/base is read-only). The link is gone after a
   reboot, so this runs before each epdg vpn_pps start. */
#define EPDG_ADAPTER_SYSTEM "/base/usr/lib/libvpn_adapter_epdg.so.1"
#define EPDG_ADAPTER_DEBUG "/usr/lib/libvpn_adapter_epdg_g.so"

int wifi_patches_link_epdg_adapter(void)
{
    char path[PATH_BUF];

    int ipv4 = wifi_epdg_gateway_ipv4(g_sim.mcc, g_sim.mnc);

    snprintf(path, sizeof(path), "%s/libvpn_adapter_epdg_g.so", g_init_path);
    if (!platform_patch_trusted_copy(EPDG_ADAPTER_SYSTEM, EPDG_ADAPTER_SIZE, epdg_adapter_patches,
                                     sizeof(epdg_adapter_patches) / sizeof(epdg_adapter_patches[0]),
                                     1u << (ipv4 ? PATCH_EPDG_IPV4 : PATCH_EPDG_PCSCF6), path, "EPDG_ADAPTER"))
        return 0;
    if (ipv4)
        log_msg("[BBE] EPDG_IPV4: on for %s%s", g_sim.mcc, g_sim.mnc);
    unlink(EPDG_ADAPTER_DEBUG);
    if (pathmgr_symlink(path, EPDG_ADAPTER_DEBUG) != 0)
    {
        log_msg("[BBE] EPDG_ADAPTER: link failed: %s", strerror(errno));
        return 0;
    }
    log_msg("[BBE] EPDG_ADAPTER: patched copy linked");
    return 1;
}

/* vpn_uicc_event: treat the decoder's non-zero result as success, so the SIM's EAP-AKA answer reaches iked. */
#define VPN_PPS_SYSTEM "/base/usr/sbin/vpn_pps"
#define VPN_PPS_SIZE 427512
static const patch_t vpn_pps_patches[] = {
    {0x3bd72, 2, {0x38, 0xb1}, {0x38, 0xb9}, PATCH_ALWAYS},
    /* VPN status: let net_pps add a default route for ipsecN, which the alias needs to reach the tunnel. */
    /* ponytail: every VPN this vpn_pps runs gets a normal-priority default; it only runs while Wi-Fi calling is on. */
    {0x414ba, 2, {0x83, 0xb1}, {0x10, 0xe0}, PATCH_ALWAYS},
};

const char *wifi_patches_vpn_pps_binary(void)
{
    static char path[PATH_BUF];

    snprintf(path, sizeof(path), "%s/vpn_pps", g_init_path);
    if (!platform_patch_trusted_copy(VPN_PPS_SYSTEM, VPN_PPS_SIZE, vpn_pps_patches,
                            sizeof(vpn_pps_patches) / sizeof(vpn_pps_patches[0]), 0, path, "VPN_PPS_BIN"))
        return VPN_PPS_SYSTEM;
    return path;
}

/* iked asks for and reads the P-CSCF as private configuration attributes 0x4005 (IPv4) and 0x4006 (IPv6, 17 bytes:
   address and prefix length), a pre-standard form. RFC 7651 / TS 24.302 ePDGs use P_CSCF_IP4_ADDRESS (20, 4 bytes)
   and P_CSCF_IP6_ADDRESS (21, 16 bytes), and ignore the private ones. Two range checks keep the attribute API to the
   private range (0x4000-0x7fff), as do the list both use and the CP payload encoder. The list free routine still
   frees value buffers only for private types, so a type-20/21 reply value (4-16 bytes) leaks once per login. The address is handed
   on as "%s/%d"; with 16 bytes there is no prefix, so the format ends after the address, the form rovemgr passes to
   ims_rrm from an LTE bearer. */
#define IKED_SYSTEM "/usr/sbin/iked"
#define IKED_SIZE 729520
enum
{
    PATCH_IKED_VERBOSE = 1, /* only while data/iked-verbose exists: stock again at the next start once it is gone */
    PATCH_IKED_IMEI = 2     /* only for a network marked "imei" in data/epdg-networks, with the IMEI filled in */
};
#define IKED_IMEI_DATA 0x9c5bb /* the entry whose to[1..11] hold the notify data, filled in at run time */
#define IKED_IMEI_LEN 11
static const patch_t iked_patches[] = {
    /* Login (file 0x15f98): CFG_REQUEST attribute for pcscf6 / pcscf4, movw r2,#0x4006 / #0x4005 -> #21 / #20. */
    {0x1624e, 4, {0x44, 0xf2, 0x06, 0x02}, {0x40, 0xf2, 0x15, 0x02}, PATCH_ALWAYS},
    {0x162a0, 4, {0x44, 0xf2, 0x05, 0x02}, {0x40, 0xf2, 0x14, 0x02}, PATCH_ALWAYS},
    /* Request builder: drop the private-range check (bcs -> nop). */
    {0x33d12, 2, {0x1c, 0xd2}, {0x00, 0xbf}, PATCH_ALWAYS},
    /* Reply getter: the same check. */
    {0x2ed34, 2, {0x3a, 0xd2}, {0x00, 0xbf}, PATCH_ALWAYS},
    /* Attribute list add (file 0x427f0), used for the request and by the reply parser: it takes types 8, 10, 11, 15
       and the private range, and fails the rest with 0x7503 (2.51-80 on Vodafone UA: "Cannot set request for
       private CP PCSCF_ADDR_V6" and no login; a type-21 reply would also have been dropped). it cs / movwcs r7,#0x7503
       / bcs -> four nops: every type goes in. The reply list's consumer skips types it does not know. */
    {0x42838, 8, {0x28, 0xbf, 0x47, 0xf2, 0x03, 0x57, 0x50, 0xd2}, {0x00, 0xbf, 0x00, 0xbf, 0x00, 0xbf, 0x00, 0xbf},
     PATCH_ALWAYS},
    /* CP payload encoder (file 0x44190): a type from 0x10 up outside the private range fails with 0x7503, so IKE_AUTH
       was never built or sent (2.51-81, Spark NZ and Vodafone UA: "Ignoring error 0x8002", then a 30 s session
       timeout). bhi -> nop: the attribute goes out as type, length and value. */
    {0x44336, 2, {0x31, 0xd8}, {0x00, 0xbf}, PATCH_ALWAYS},
    /* Reply formatter (file 0x2a000): types 20 / 21, and a 16-byte IPv6 value (cmp r3,#17 -> #16). */
    {0x2a04a, 4, {0x44, 0xf2, 0x05, 0x03}, {0x40, 0xf2, 0x14, 0x03}, PATCH_ALWAYS},
    {0x2a05c, 4, {0x44, 0xf2, 0x06, 0x03}, {0x40, 0xf2, 0x15, 0x03}, PATCH_ALWAYS},
    {0x2a0a6, 2, {0x11, 0x2b}, {0x10, 0x2b}, PATCH_ALWAYS},
    /* Status for vpn_pps (file 0x2d04c): publish the pcscf6 / pcscf4 lists of types 21 / 20. */
    {0x2d636, 4, {0x44, 0xf2, 0x06, 0x02}, {0x40, 0xf2, 0x15, 0x02}, PATCH_ALWAYS},
    {0x2d6a0, 4, {0x44, 0xf2, 0x05, 0x02}, {0x40, 0xf2, 0x14, 0x02}, PATCH_ALWAYS},
    /* "%s/%d" -> "%s": the address alone. Only the formatter above uses this string. */
    {0xa716c, 1, {0x2f}, {0x00}, PATCH_ALWAYS},
    /* private_ipv6_override only where the gateway assigned the same /64. iked puts the override (our LTE address, see
       ims_patch.c 0x314402) on the tunnel whatever the gateway assigned. That is right for a handover: the /64 is kept
       and only the interface ID may differ (Vodafone UA). When the LTE PDN is already gone at the login, the gateway
       can assign another prefix, and packets from the old address get no answer (inferred, Spark NZ 2.51-90: the second
       tunnel of a failed handover stayed up with every REGISTER unanswered). AOSP's Iwlan keeps the old address under
       the same condition. The three places that copied the override now call a helper that copies the 16 address bytes
       only when the first 8 match; it sits in the tail of a log string this table shortens. The log line before each
       copy now prints the assigned address; "IP:" after it is the one in use.
       Tunnel status (file 0x142b4): log the assigned address (sp+660), then bl helper. */
    {0x1468a, 4, {0x01, 0xf5, 0x23, 0x71},
     {0x0d, 0xf2, 0x94, 0x21}, PATCH_ALWAYS},
    {0x146ae, 10, {0xa4, 0xa8, 0x01, 0xf5, 0x22, 0x71, 0xfc, 0xf7, 0x22, 0xff},
     {0xa5, 0xa8, 0x01, 0xf5, 0x23, 0x71, 0x92, 0xf0, 0xd8, 0xff}, PATCH_ALWAYS},
    /* ike_retrieveStatus: the same with sp+532. */
    {0x2d2f6, 4, {0x01, 0xf5, 0x23, 0x71},
     {0x0d, 0xf2, 0x14, 0x21}, PATCH_ALWAYS},
    {0x2d31a, 10, {0x84, 0xa8, 0x01, 0xf5, 0x22, 0x71, 0xe4, 0xf7, 0xec, 0xf8},
     {0x85, 0xa8, 0x01, 0xf5, 0x23, 0x71, 0x7a, 0xf0, 0xa2, 0xf9}, PATCH_ALWAYS},
    /* Security policies (file 0x2a70c): log the address in the message (r8+8), outbound and inbound, then bl helper
       instead of memcpy. */
    {0x2a8e6, 4, {0x01, 0xf5, 0x23, 0x71},
     {0x08, 0xf1, 0x08, 0x01}, PATCH_ALWAYS},
    {0x2a926, 4, {0x01, 0xf5, 0x23, 0x71},
     {0x08, 0xf1, 0x08, 0x01}, PATCH_ALWAYS},
    {0x2a950, 4, {0xe3, 0xf7, 0xee, 0xe9},
     {0x7c, 0xf0, 0x8a, 0xfe}, PATCH_ALWAYS},
    /* "gateway assigned [%s]", "gateway [%s] out %s", "gateway [%s] in %s": the end of the three log strings. */
    {0x9ea02, 16, {0x61, 0x70, 0x70, 0x6c, 0x79, 0x69, 0x6e, 0x67, 0x20, 0x70, 0x72, 0x69, 0x76, 0x61, 0x74, 0x65},
     {0x67, 0x61, 0x74, 0x65, 0x77, 0x61, 0x79, 0x20, 0x61, 0x73, 0x73, 0x69, 0x67, 0x6e, 0x65, 0x64}, PATCH_ALWAYS},
    {0x9ea12, 6, {0x5f, 0x69, 0x70, 0x76, 0x36, 0x5f},
     {0x20, 0x5b, 0x25, 0x73, 0x5d, 0x00}, PATCH_ALWAYS},
    {0xa7652, 16, {0x61, 0x70, 0x70, 0x6c, 0x79, 0x69, 0x6e, 0x67, 0x20, 0x70, 0x72, 0x69, 0x76, 0x61, 0x74, 0x65},
     {0x67, 0x61, 0x74, 0x65, 0x77, 0x61, 0x79, 0x20, 0x5b, 0x25, 0x73, 0x5d, 0x20, 0x6f, 0x75, 0x74}, PATCH_ALWAYS},
    {0xa7662, 4, {0x5f, 0x69, 0x70, 0x76},
     {0x20, 0x25, 0x73, 0x00}, PATCH_ALWAYS},
    {0xa7695, 16, {0x61, 0x70, 0x70, 0x6c, 0x79, 0x69, 0x6e, 0x67, 0x20, 0x70, 0x72, 0x69, 0x76, 0x61, 0x74, 0x65},
     {0x67, 0x61, 0x74, 0x65, 0x77, 0x61, 0x79, 0x20, 0x5b, 0x25, 0x73, 0x5d, 0x20, 0x69, 0x6e, 0x20}, PATCH_ALWAYS},
    {0xa76a5, 3, {0x5f, 0x69, 0x70},
     {0x25, 0x73, 0x00}, PATCH_ALWAYS},
    /* helper(dst, src) at 0xa7668: ldr r2,[r0]; ldr r3,[r0,#4]; ldr r12,[r1]; cmp r2,r12; itt eq; ldreq r12,[r1,#4];
       cmpeq r3,r12; it ne; bxne lr; movs r2,#16; b.w memcpy */
    {0xa7668, 16, {0x6f, 0x76, 0x65, 0x72, 0x72, 0x69, 0x64, 0x65, 0x20, 0x5b, 0x25, 0x73, 0x5d, 0x20, 0x74, 0x6f},
     {0x02, 0x68, 0x43, 0x68, 0xd1, 0xf8, 0x00, 0xc0, 0x62, 0x45, 0x04, 0xbf, 0xd1, 0xf8, 0x04, 0xc0}, PATCH_ALWAYS},
    {0xa7678, 12, {0x20, 0x6f, 0x75, 0x74, 0x62, 0x6f, 0x75, 0x6e, 0x64, 0x20, 0x53, 0x50},
     {0x63, 0x45, 0x18, 0xbf, 0x70, 0x47, 0x10, 0x22, 0x66, 0xf7, 0x54, 0xbb}, PATCH_ALWAYS},
    /* Nonce length: an IKEv2 session takes it from the policy when it is created (file 0x5577c, ldrh.w r3,[r5,#0x68a]
       stored to session+0x590, which the nonce generator at 0x381dc reads); the policy holds 64. Now movs r3,#32; nop.
       Beeline RU's gateways (85.249.16.248, 85.249.19.248) drop an IKE_SA_INIT with a 64-byte nonce without any
       answer and answer the same offer with 32 or 48 bytes (probes from a PC, 2026-12-19: 4 of 4 silent, 6 of 6
       answered; MegaFon and Telus answer both). 32 bytes is what Android and strongSwan send; RFC 7296 asks for 16
       or more and half the PRF key size, and the largest PRF offered is SHA-256. (3.0.0-11 and -12 patched 0x6cb20
       instead, the IKEv1 generator's default: a capture from a phone on 3.0.0-12 still showed 64 bytes.) */
    {0x5577c, 4, {0xb5, 0xf8, 0x8a, 0x36}, {0x20, 0x23, 0x00, 0xbf}, PATCH_ALWAYS},
    /* Toolkit log, debug package only (data/iked-verbose). The IKE toolkit inside iked logs its debug and packet lines
       (decrypted payloads as hex dumps: what an ePDG sends when it refuses a login) only for levels in its own mask,
       config word 0x668. Only "set logging" writes it and vpn_pps never sends that, so it stays 0. -v cannot help: it
       sets iked's own level, which these calls never test (so they print at -v3 too). main's default for the mask
       (movs r3,#0 -> #0xff: all), and the slog2 buffer's num_pages (movs r3,#8 -> #32, 128 KB), as one such login fills
       the stock 8. The dumps hold the IMSI as ASCII digits: volte-debug.sh scrubs them. */
    {0x18dc2, 2, {0x00, 0x23}, {0xff, 0x23}, PATCH_IKED_VERBOSE},
    /* Correction (3.0.0-13): iked reads /etc/iked.conf at start, whose "set logging status" sets the mask to 4
       ("Set logging level = 00000004" in every log), so main's default never counted and a 3.0.0-12-debug report
       had no toolkit lines. The keyword table's value for "status" (file 0xb0254, 4) becomes 0xff. */
    {0xb0254, 4, {0x04, 0x00, 0x00, 0x00}, {0xff, 0x00, 0x00, 0x00}, PATCH_IKED_VERBOSE},
    {0x1eb54, 2, {0x08, 0x23}, {0x20, 0x23}, PATCH_IKED_VERBOSE},
    /* IMEI in the login (DEVICE_IDENTITY, TS 24.302 8.2.9.2), for networks marked "imei" in data/epdg-networks.
       The IKE_AUTH request builder's call that writes the EAP payload's length (file 0x4043c) goes to new code at
       0x9c57c, written over an EAP-FAST debug format string whose first byte 0x9c57b becomes NUL, so it reads as
       empty. The new code makes the original call, then, when the EAP payload is the message's last one, appends a
       Notify payload of type 41101 through iked's own notify encoder (0x44ce8) and links the EAP payload to it. So the
       notify goes out with every IKE_AUTH request that carries an EAP payload. Its 11 data bytes (00 09 01, then the
       IMEI as BCD) sit at 0x9c5bc: bytes 1..11 of the 0x9c5bb entry's to[], zero here and filled in by
       wifi_patches_iked_binary(). Why: Beeline RU's modem profiles and Samsung's per-operator settings both send the
       IMEI there, and Beeline admits listed devices only; T-Mobile PL is marked as a test of its unexplained refusal.
       An ePDG that did not ask for it must ignore a status notify it does not expect (RFC 7296 3.10.1). Emulated with
       the real encoder (re/tools/imei/emu.py), never run on a phone; no gateway has been seen to need it yet. */
    {0x9c57b, 16, {0x2a, 0x20, 0x74, 0x6c, 0x76, 0x5f, 0x74, 0x79, 0x70, 0x65, 0x20, 0x28, 0x52, 0x65, 0x73, 0x75},
     {0x00, 0xf0, 0xb5, 0x8f, 0xb0, 0xa0, 0xf7, 0xaf, 0xfa, 0x28, 0x78, 0xb8, 0xb9, 0x02, 0xaf, 0x34}, PATCH_IKED_IMEI},
    {0x9c58b, 16, {0x6c, 0x74, 0x3d, 0x33, 0x2c, 0x4e, 0x41, 0x4b, 0x3d, 0x34, 0x2c, 0x45, 0x72, 0x72, 0x6f, 0x72},
     {0x21, 0x04, 0x39, 0x78, 0x50, 0xfc, 0xd1, 0x4a, 0xf2, 0x8d, 0x01, 0xf9, 0x80, 0x0b, 0x21, 0xb9}, PATCH_IKED_IMEI},
    {0x9c59b, 16, {0x3d, 0x35, 0x2c, 0x56, 0x65, 0x6e, 0x64, 0x6f, 0x72, 0x3d, 0x37, 0x2c, 0x45, 0x41, 0x50, 0x3d},
     {0x62, 0x07, 0xa1, 0x39, 0x63, 0x29, 0x21, 0x29, 0x70, 0x00, 0x96, 0x20, 0x46, 0x39, 0x46, 0x42}, PATCH_IKED_IMEI},
    {0x9c5ab, 16, {0x39, 0x2c, 0x49, 0x6e, 0x74, 0x52, 0x65, 0x73, 0x75, 0x6c, 0x74, 0x3d, 0x31, 0x30, 0x2c, 0x50},
     {0x46, 0x4b, 0x46, 0xa8, 0xf7, 0x9b, 0xfb, 0x08, 0xb1, 0x00, 0x21, 0x29, 0x70, 0x0f, 0xb0, 0xf0}, PATCH_IKED_IMEI},
    {0x9c5bb, 12, {0x41, 0x43, 0x3d, 0x31, 0x31, 0x2c, 0x43, 0x72, 0x79, 0x70, 0x74, 0x6f},
     {0xbd, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, PATCH_IKED_IMEI},
    {0x4043c, 4, {0xfc, 0xf7, 0x51, 0xfb}, {0x5c, 0xf0, 0x9e, 0xf8}, PATCH_IKED_IMEI},
};

#define IKED_COUNT (sizeof(iked_patches) / sizeof(iked_patches[0]))
#define DEVICE_PROPERTIES "/pps/services/private/deviceproperties"

/* The value after "<name>:" and its PPS type field in a PPS object's text ("name::value" or "name:type:value"), up to
   the line's end, or NULL. */
static const char *pps_value(const char *text, const char *name, size_t *len)
{
    size_t n = strlen(name), type;

    for (const char *p = text; p; p = strchr(p, '\n'))
    {
        p += *p == '\n';
        if (strncmp(p, name, n) != 0 || p[n] != ':')
            continue;
        type = strcspn(p + n + 1, ":\n");
        if (p[n + 1 + type] != ':')
            continue;
        p += n + 2 + type;
        *len = strcspn(p, "\n");
        return p;
    }
    return NULL;
}

/* The IMEISV's software version number (SVN), 0-99, or -1. qct_rrm's ru_GetSvnNum (radio 10.3.3, file 0x6dadc) reads
   it at start from the line of /radio/etc/sv.numbers that holds the HardwareID of /pps/system/nvram/deviceinfo (a case
   blind match), as the decimal number after the next comma, and writes it to the modem (NV 5153). The Passport's
   log: "HWID 0x87002c0a found svn 20". */
static int imeisv_svn(void)
{
    static char list[16384];
    char info[2048], hwid[32];
    const char *v;
    size_t len;

    if (read_file("/pps/system/nvram/deviceinfo", info, sizeof(info)) <= 0 || !(v = pps_value(info, "HardwareID", &len)) ||
        len == 0 || len >= sizeof(hwid) || read_file("/radio/etc/sv.numbers", list, sizeof(list)) <= 0)
        return -1;
    memcpy(hwid, v, len);
    hwid[len] = '\0';
    for (const char *p = list; *p; p++)
    {
        if (strncasecmp(p, hwid, len) != 0)
            continue;
        const char *comma = strchr(p + len, ',');
        if (!comma || memchr(p, '\n', (size_t)(comma - p)) || comma[1] < '0' || comma[1] > '9')
            return -1;
        long svn = strtol(comma + 1, NULL, 10);
        return svn <= 99 ? (int)svn : -1;
    }
    return -1;
}

/* The DEVICE_IDENTITY notify data from the phone's IMEI (the "IMEI::" line of deviceproperties, exactly 15 digits):
   length 9, identity type 1 (IMEI), then the digits as BCD, low nibble first, the last byte's high nibble 0xf. With
   sv set and the SVN known, type 2 (IMEISV): the IMEI's first 14 digits and the two of the SVN, no filler. This is
   what Android's Iwlan sends whenever the SVN is known (Ike3gppDeviceIdentityUtils, AOSP). T-Mobile PL's gateway asks
   for type 2 ("data=000102" in its IKE_AUTH answer, 3.0.0-32-debug, 2026-12-20) and refused the login with the IMEI.
   Returns 0 when there is no IMEI, 1 for an IMEI, 2 for an IMEISV. */
static int imei_notify_data(unsigned char data[IKED_IMEI_LEN], int sv)
{
    char text[512], digits[17];
    const char *p;
    size_t len;
    int i, last, svn = sv ? imeisv_svn() : -1;

    if (read_file(DEVICE_PROPERTIES, text, sizeof(text)) <= 0 || !(p = pps_value(text, "IMEI", &len)) || len != 15 ||
        strspn(p, "0123456789") < 15)
        return 0;
    memcpy(digits, p, 15);
    if (svn >= 0)
        snprintf(digits + 14, 3, "%02d", svn);
    last = svn >= 0 ? digits[15] - '0' : 0xf;
    data[0] = 0x00;
    data[1] = 0x09;
    data[2] = svn >= 0 ? 0x02 : 0x01;
    for (i = 0; i < 8; i++)
        data[3 + i] = (unsigned char)((digits[2 * i] - '0') | (i < 7 ? digits[2 * i + 1] - '0' : last) << 4);
    return svn >= 0 ? 2 : 1;
}

const char *wifi_patches_iked_binary(void)
{
    static char path[PATH_BUF];
    char verbose[PATH_BUF];
    patch_t table[IKED_COUNT];
    unsigned char data[IKED_IMEI_LEN];
    unsigned wanted;
    mode_t mask = 0;
    int have = 0, imei = 0, ok;

    snprintf(verbose, sizeof(verbose), "%s/iked-verbose", g_data_path);
    snprintf(path, sizeof(path), "%s/iked", g_init_path);
    wanted = access(verbose, F_OK) == 0 ? 1u << PATCH_IKED_VERBOSE : 0;
    memcpy(table, iked_patches, sizeof(table));
    int want = wifi_epdg_gateway_imei(g_sim.mcc, g_sim.mnc);
    if (want && !(have = imei_notify_data(data, want == 2)))
        log_msg("[BBE] IKED_IMEI: no IMEI found");
    else if (want == 2 && have == 1)
        log_msg("[BBE] IKED_IMEI: no SVN found, IMEI instead of IMEISV");
    for (size_t i = 0; have && i < IKED_COUNT; i++)
    {
        if (table[i].off == IKED_IMEI_DATA)
        {
            memcpy(table[i].to + 1, data, IKED_IMEI_LEN);
            wanted |= 1u << PATCH_IKED_IMEI;
            imei = 1;
        }
    }

    /* The copy then holds the IMEI: only root and group 0 (iked runs as 49:0) may read it. */
    if (imei)
        mask = umask(027);
    ok = platform_patch_trusted_copy(IKED_SYSTEM, IKED_SIZE, table, IKED_COUNT, wanted, path, "IKED_BIN");
    if (imei)
    {
        umask(mask);
        if (ok && (chown(path, 0, 0) != 0 || chmod(path, 0750) != 0))
            log_msg("[BBE] IKED_IMEI: could not restrict the copy (errno %d)", errno);
        /* Trusted again: whether a change of owner or mode leaves the first trust in place is not known. */
        if (ok)
            platform_patch_trust(path);
    }
    if (!ok)
        return IKED_SYSTEM;
    if (imei)
        log_msg("[BBE] IKED_IMEI: %s for %s%s", have == 2 ? "IMEISV" : "on", g_sim.mcc, g_sim.mnc);
    return path;
}
