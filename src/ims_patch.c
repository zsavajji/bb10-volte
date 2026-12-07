#include "ims_patch.h"
#include "platform_patch.h"
#include "platform_paths.h"
#include "platform_log.h"
#include "platform_proc.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/pathmgr.h>

#define SYSTEM_PATH "/radio/bin/ims_rrm"
#define IMS_RRM_SIZE 4787852 /* size of ims_rrm on the only rooted build, patched or not */

/* The home-domain site is only wanted when a carrier uses its own learned domain (sip-learned).
   With this off it is reverted to the stock bytes. */
int g_ims_patch_home_domain = 0;

/* The RTCP-bandwidth site is only wanted for carriers that ship data/rtcp-bw-<id>; otherwise it is reverted to the stock bytes. */
int g_ims_patch_rtcp_bw = 0;

enum
{
    PATCH_HOME = 1, /* only with g_ims_patch_home_domain */
    PATCH_RTCP,     /* only with g_ims_patch_rtcp_bw */
    PATCH_RETIRED   /* shipped by 2.34-2.37, now always reverted to stock */
};

static const patch_t patches[] = {
    /* SDP parser: an e= line it can't parse aborted the whole answer and hung up the call
       (Telus sends e=imsstirshaken@telus.com, valid per RFC 4566).
       `cbnz r0` becomes `b`, so the line is skipped. */
    {0x2086ae, 2, {0x68, 0xb9}, {0x0d, 0xe0}, PATCH_ALWAYS},
    /* Remote numbers without a '+' were shown as user@host (Viettel national format).
       `beq` becomes `nop`, so the user part is always used. */
    {0xd9ffa, 2, {0x08, 0xd0}, {0x00, 0xbf}, PATCH_ALWAYS},
    /* The SDP answer carried our own AMR/AMR-WB mode-set instead of the offered one.
       Telus offers mode-set=7 in an UPDATE and rejects 0,2,4,7 with 406, killing the call.
       ims_rrm can copy the offered mode-set, gated on AMR[WB].CopyRemoteModeSet, but only
       the '3GPP' scheme sets those to 1, and onMobileTechnologyChanged renames an unknown
       scheme ('3GPP' included) to 'Vodafone' first, so the gate always read its default 0.
       `movs r1, #0` becomes `movs r1, #1`: the default for AMR-WB, then AMR. */
    {0x24c6d8, 2, {0x00, 0x21}, {0x01, 0x21}, PATCH_ALWAYS},
    {0x24c700, 2, {0x00, 0x21}, {0x01, 0x21}, PATCH_ALWAYS},
    /* Incoming calls with no audio either way (MegaFon, Passport). Before answer a session
       drops RTP while its ignore flag (MediaSession +0x5c0, setIgnoreRtpMedia at 0x1b1e58) is
       set, but that only happens once our 183 is PRACKed. An RTP packet arriving earlier made
       onPacket (0x1e0636) open the speaker while ringing, so at answer the mic opened second,
       the voice path stayed dead, and the mic thread's read later blocked hangup forever.
       In the session constructor's MT-INVITE-with-preconditions branch (two copies of the
       constructor; Require and Supported each), the "log MT INVITE has ..." check becomes
       `movs r0, #1; strb.w r0, [r4, #0x5c0]; b.n <after the log>`: the flag starts set, and
       answering clears it as before. Only that log line is lost. */
    {0x1b2576, 8, {0x00, 0xf0, 0x06, 0xfb, 0x00, 0x28, 0x2e, 0xd0},
     {0x01, 0x20, 0x84, 0xf8, 0xc0, 0x05, 0x2e, 0xe0}, PATCH_ALWAYS},
    {0x1b25bc, 8, {0x00, 0xf0, 0xe3, 0xfa, 0x60, 0xb1, 0x16, 0xa9},
     {0x01, 0x20, 0x84, 0xf8, 0xc0, 0x05, 0x0b, 0xe0}, PATCH_ALWAYS},
    {0x1b2956, 8, {0x00, 0xf0, 0x16, 0xf9, 0x00, 0x28, 0x2e, 0xd0},
     {0x01, 0x20, 0x84, 0xf8, 0xc0, 0x05, 0x2e, 0xe0}, PATCH_ALWAYS},
    {0x1b299c, 8, {0x00, 0xf0, 0xf3, 0xf8, 0x60, 0xb1, 0x14, 0xa9},
     {0x01, 0x20, 0x84, 0xf8, 0xc0, 0x05, 0x0b, 0xe0}, PATCH_ALWAYS},
    /* Incoming calls rejected as busy (Beeline). sendEarlyProgressMessage (0x1a4fc4) alerts
       the phone on every 180 it sends. Beeline sends a precondition UPDATE after our first
       180, handleOffer answers "Precondition filled, sending 180", and the second alert makes
       the phone service see a second incoming call and reject it: 486 for the whole call.
       The alert's log check becomes `ldrb.w r3, [r4, #0xa61]; cbnz r3, <"NOT calling Alert
       User" log>; movs r3, #1; strb.w r3, [r4, #0xa61]; b.n <alert>`. +0xa61 is the dialog's
       got180Ringing, set by handlePEM only on a received 180 (outgoing calls), so on an
       incoming call it now means "already alerted". Only the "Alert User" log line is lost.
       ponytail: onDialogRequest clears +0xa61 after each SDP request in state 11, so a
       second network UPDATE would alert again; needs a byte nothing else clears. */
    {0x1a5460, 14, {0x06, 0xf0, 0xfb, 0xfc, 0x70, 0xb1, 0x4a, 0xa9, 0x08, 0x23, 0xdf, 0xf8, 0xd8, 0x25},
     {0x94, 0xf8, 0x61, 0x3a, 0xb3, 0xb9, 0x01, 0x23, 0x84, 0xf8, 0x61, 0x3a, 0x0a, 0xe0}, PATCH_ALWAYS},
    /* Outgoing calls ended as busy (Viettel, to some callees). After the first early dialog's
       AMR-WB answer and our precondition UPDATE (offering only AMR-WB), the network forks a
       second early dialog answering AMR-NB, which our INVITE did offer. handleAnswer
       (0x19ee4e) negotiates each media against the latest local SDP (the UPDATE's), fails,
       and hangs the call up with 486. A failed negotiation leaves the session's media alone.
       The failure branch (0x19f098: the "Failed to negotiate all medias" log, then
       hangUp(this, 486, 0, 1, 0)) becomes `ldr.w r0, [r4, #0x41c]; cmp r0, #0;
       bne.n <cleanup>; hangUp(...); b.n <cleanup>`. +0x41c is the media count of the remote
       SDP last accepted (+0x298, count at +0x184), so with an answer already in use the bad
       one is ignored, and the first answer of a call still hangs up as stock. That log line
       is lost; the hang-up path still logs hangUp(). Three sites, as an entry holds 16 bytes.
       Ignoring it also sets the dialog's ignore-early-RTP byte (+0xa60, the one a 180 sets
       under MediaDialog.IgnoreEarlyMediaAfter180; a successful handleAnswer clears it): the
       bne goes to 0x19f0b2, `movs r0, #1; strb.w r0, [r4, #0xa60]; b.n <cleanup>`, over the
       dead stock hang-up. See the handlePEM entry below for why. */
    {0x19f098, 16, {0x0c, 0xf0, 0xe2, 0xfe, 0x50, 0xb1, 0x04, 0x23, 0x15, 0x93, 0x58, 0x4b, 0x15, 0xa9, 0x58, 0x4a},
     {0xd4, 0xf8, 0x1c, 0x04, 0x00, 0x28, 0x08, 0xd1, 0x00, 0x22, 0x20, 0x46, 0x4f, 0xf4, 0xf3, 0x71}, PATCH_ALWAYS},
    {0x19f0a8, 10, {0x7b, 0x44, 0x7a, 0x44, 0x03, 0xf5, 0x19, 0x73, 0xe8, 0xf7},
     {0x01, 0x23, 0x00, 0x92, 0xff, 0xf7, 0x36, 0xfa, 0x53, 0xe0}, PATCH_ALWAYS},
    {0x19f0b2, 8, {0x66, 0xfe, 0x00, 0x22, 0x20, 0x46, 0x4f, 0xf4},
     {0x01, 0x20, 0x84, 0xf8, 0x60, 0x0a, 0x4f, 0xe0}, PATCH_ALWAYS},
    /* No ringback on those calls. The ignored fork is the network's ringback (P-Early-Media:
       sendrecv, AMR-NB), whose RTP the AMR-WB session drops ("Unknown payload type 117").
       handlePEM (0x19d7bc) still started early media for it, and callmgr stopped the phone's
       own ringback tone, so the caller heard silence until the answer. Its start/stop log
       (0x19dc46) becomes `ldrb.w r3, [r5, #0xa60]; cbz r3, 1f; movs r6, #0; 1: b.n 0x19dc6a`:
       with the ignore byte set, a sendrecv no longer counts as an early media start (r6), so
       the local tone plays on and the network's RTP stays ignored. The answer's own path sets
       the media live as before. That log line is lost. */
    {0x19dc46, 10, {0x0e, 0xf0, 0x08, 0xf9, 0x70, 0xb1, 0x22, 0xa9, 0x08, 0x23},
     {0x95, 0xf8, 0x60, 0x3a, 0x03, 0xb1, 0x00, 0x26, 0x0c, 0xe0}, PATCH_ALWAYS},
    /* The phone's own ringback tone only ever started on a 180 Ringing: handleCallStateChange
       (0xd4080) sends remote-ringing with tone 4 ("Sending Ring back tone") for stack state 7
       while dialling, and with tone 1 ("Stopping Ring back tone", the network plays it) for
       state 2, a 183. Viettel's forked calls send only 183s, so with the ringback fork ignored
       the caller heard silence. Now state 2 while dialling also takes the tone-4 path. Early
       media (state 3) and the answer (state 5) still stop it. The `bne` after `cmp r3, #7`
       (0xd50cc) goes to a stub at 0xd5110, `cmp r3, #2; beq <log + play>; b.n <stock>`. Its
       room comes from the second copy of the "Sending" log (0xd5102), replaced by the tone
       call itself: `mov r0, r4; ldr r1, [sp, #0x88]; movs r2, #4; mov r3, r6;
       bl 0xcc8d4; b.n <exit>`. The slog line stays. */
    {0xd50cc, 2, {0x34, 0xd1}, {0x20, 0xd1}, PATCH_ALWAYS},
    {0xd5102, 16, {0x38, 0x46, 0x18, 0xf0, 0xfe, 0xfe, 0x05, 0x21, 0x2a, 0x46, 0x33, 0x46, 0x00, 0x95, 0x01, 0x95},
     {0x20, 0x46, 0x22, 0x99, 0x04, 0x22, 0x33, 0x46, 0xf7, 0xf7, 0xe3, 0xfb, 0x22, 0xe1, 0x02, 0x2b}, PATCH_ALWAYS},
    {0xd5112, 4, {0x02, 0x95, 0xcd, 0xf8}, {0xdc, 0xd0, 0x10, 0xe0}, PATCH_ALWAYS},
    /* Answered calls with no audio either way (Viettel, after the fork fix above). When a
       dialog leaves the early state, setDialogState (0x16f744) sends a BYE ("Transaction
       completed in another fork") to every other early dialog of the call. Viettel's SBC
       keeps one session per call, so a BYE on the ringback fork ends the answered call too:
       no RTP after the 200 OK, and our later BYE gets "sbrs session not found". The branch
       into that loop (0x16f8bc, b.n 0x16f9e2) now jumps to the loop's exit (0x16f9e8):
       other early dialogs are just dropped, and the network's own CANCEL ends them. A
       hang-up during ringing still sends its BYE and CANCEL. */
    {0x16f8bc, 2, {0x91, 0xe0}, {0x94, 0xe0}, PATCH_ALWAYS},
    /* IMS IPsec with ealg=des-ede3-cbc never worked (Bell offers only that, with hmac-md5-96).
       ims_rrm names it "des" to the VPN service's ims adapter, which maps "des" to the
       kernel's single DES (SADB id 2, 64-bit key) and "3des" to 3DES (id 3, 192 bits), so the
       SA used 8 bytes of CK and the protected REGISTER's TCP connect never completed. A
       "3des" string goes in the alignment padding before "AmrConfig" (0x3da163, unreferenced),
       and the two loads of "des" (0x64c7c: the name for the key-size query and setup_sa;
       0xe8900: the supported-algorithms check) point to it through their literals. */
    {0x3da163, 5, {0x00, 0x00, 0x00, 0x00, 0x00}, {0x33, 0x64, 0x65, 0x73, 0x00}, PATCH_ALWAYS},
    {0x64d90, 4, {0x1e, 0x44, 0x30, 0x00}, {0xe3, 0x54, 0x37, 0x00}, PATCH_ALWAYS},
    {0xe89b8, 4, {0x9a, 0x07, 0x28, 0x00}, {0x5f, 0x18, 0x2f, 0x00}, PATCH_ALWAYS},
    /* With 3DES the key is longer than CK (24 > 16), and vpnSetup_sa pads keys with zero bytes
       (0xe8e40): right for the SHA-1 key (IK || 32 zero bits), wrong for 3DES, where TS 33.203
       uses CK1 || CK2 || CK1. 3DES is the only cipher whose key outgrows CK. The enc padding
       call (0xeb2c8) becomes `ble.n 0xeb300; add.w r0, r5, r3, lsl #1; mov r1, r5;
       ldr r2, [r7, #24]; sub.w r2, r2, r3, lsl #1; blx memcpy; b.n 0xeb300`: the hex key's
       head is copied after the CK it holds (r5 = hex buffer, r3 = CK bytes, [r7+24] = hex
       length). The stub overwrites the "No padding for enc" slog call, which the ble now skips;
       only that slog line is lost. */
    {0xeb2c8, 16, {0x05, 0xdd, 0x28, 0x46, 0xb9, 0x69, 0x1a, 0x46, 0xfd, 0xf7, 0xb6, 0xfd, 0x14, 0xe0, 0xdf, 0xf8},
     {0x1a, 0xdd, 0x05, 0xeb, 0x43, 0x00, 0x29, 0x46, 0xba, 0x69, 0xa2, 0xeb, 0x43, 0x02, 0x6f, 0xf7}, PATCH_ALWAYS},
    {0xeb2d8, 4, {0x10, 0x0a, 0x78, 0x44}, {0x74, 0xed, 0x11, 0xe0}, PATCH_ALWAYS},
    /* Wi-Fi calling: generate_nai_id (0x3152d0) formats "0%s@nai.epc.mnc%03d.mcc%03d..." but
       stores MCC (r7) as the mnc argument and MNC (r0) as the mcc one, so the EAP identity's realm
       came out as mnc222.mcc010 (Vodafone IT, 2.51-8). The two stores swap: `str r0, [sp];
       str r7, [sp, #4]`. Verizon never used this NAI. */
    {0x315318, 4, {0x00, 0x97, 0x01, 0x90}, {0x00, 0x90, 0x01, 0x97}, PATCH_ALWAYS},
    /* Wi-Fi calling: the same swap in the ePDG gateway name (file 0x3151d8), which formats
       "epdg.epc.mnc%03d.mcc%03d.pub.3gppnetwork.org" with (MCC, MNC). update_vpn_sessions writes
       that name over the profile's gateway for every non-Verizon IDR, so after the first Wi-Fi
       change the tunnel went to epdg.epc.mnc222.mcc010…, which resolves to 127.0.0.1, and every
       login ended "Not connected" (2.51-39, 14:53). `mov r3, r5` … `str r0, [sp]` becomes
       `mov r3, r0` … `str r5, [sp]`: the MNC first. The right name is the carrier's own ePDG,
       resolved over Wi-Fi at each login. */
    {0x315292, 6, {0x2b, 0x46, 0x7a, 0x44, 0x00, 0x90}, {0x03, 0x46, 0x7a, 0x44, 0x00, 0x95}, PATCH_ALWAYS},
    /* Wi-Fi calling: the rove manager logs into the ePDG VPN only when the connection's
       epdg_state holds both WIFI_CONNECTED (1) and EPDG_ENABLED (2) (_handle_epdg_state_change,
       file 0x30cc64). WIFI_CONNECTED is set only by handle_wifi_connected, on a Wi-Fi connect that
       comes after the ePDG connection exists. The daemon's carrier reload always comes with Wi-Fi
       already up, so the login never started (2.51-15). After a Wi-Fi toggle it does get set, but
       then WIFI_AP_SET (set by a VPN profile response) is not restored for a non-Verizon IDR,
       whose localid never changes. handle_epdg_configure_req's `FUN_0031d6fc(conn, 2, 0, 0)`
       becomes (conn, 3, 0, 0): the configure marks Wi-Fi connected too. A Wi-Fi disconnect clears
       the bit again (handle_wifi_connected). */
    {0x30d954, 2, {0x02, 0x21}, {0x03, 0x21}, PATCH_ALWAYS},
    /* Wi-Fi calling: WIFI_AP_SET is written only from a vpn_new or vpn_update response, as "is
       Wi-Fi connected now" (process_vpn_control, file 0x31465c). A Wi-Fi disconnect sends an
       update and clears it. On the next Wi-Fi connect update_vpn_sessions (file 0x315564) sends
       one only if the gateway or localid changed or a flag at +0x110 is set, and for a
       non-Verizon IDR neither changes: the bit stayed clear and the ePDG login never came back
       until ims_rrm restarted (2.51-29 capture, 13:06 and 13:25). `bmi` over that test becomes
       `b`: every update_vpn_sessions asks again, a few times per Wi-Fi change. */
    {0x3156da, 2, {0x02, 0xd4}, {0x02, 0xe0}, PATCH_ALWAYS},
    /* Wi-Fi calling: when Wi-Fi goes away the rove manager logs the VPN out itself, and vpn_pps then
       reports "Disconnecting" and "Not connected". process_vpn_session_status (file 0x313464)
       ignores "Not connected" only while the retry count is still 10. A connect had set it to 0,
       so the report counted as a failed last retry: REQUESTED was cleared, cellular-control was
       told the ePDG is down, and neither side asked for a tunnel again when Wi-Fi came back
       (2.51-32, 13:52). On "has connected" the count now goes back to 10 instead of 0:
       `str.w r8, [r4, #0x58]` becomes `movs r3, #10; str r3, [r4, #0x58]`.
       ponytail: ten real failures still end the same way, with nothing to restart the request;
       handle that when an unreachable ePDG is seen. */
    {0x3138e0, 4, {0xc4, 0xf8, 0x58, 0x80}, {0x0a, 0x23, 0xa3, 0x65}, PATCH_ALWAYS},
    /* Wi-Fi calling: Vodafone IT answers every REGISTER over the ePDG with 403, and ims_rrm then sent
       a new REGISTER every 0.66 s, ignoring its own "delay=1800" (2.51-32, 13:57-13:59). The engine's
       setState (file 0xb1ac8) sets a "wait to confirm disconnection" flag (engine+0x270) when it
       leaves CONNECTING or CONNECTED. The deregistration makes netmon re-route and call ifcSwitch
       (file 0xc5632) right away. ifcSwitch drops that echo ("No ifc switch, engine was waiting for
       disconnected confirmation") only when the interface equals the one it last saw (the compare at
       file 0x12a784 checks name, type, RAN and name servers, not the address). For a Wi-Fi RAN (bit
       0x2) it skips the compare and always takes the "changed" path, which also clears the flag, so
       on Wi-Fi the echo became a full switch and a new sign-in. Over LTE the echo is dropped and
       ims_rrm waits.
       `bmi.w` on that RAN bit (0xc5768) becomes two nops: Wi-Fi goes through the same compare as LTE.
       Only a Wi-Fi RAN ever took the branch, so LTE is unchanged; a real move between LTE and Wi-Fi
       changes the RAN, which the compare sees, so it still switches. */
    {0xc5768, 4, {0x00, 0xf1, 0xc3, 0x87}, {0x00, 0xbf, 0x00, 0xbf}, PATCH_ALWAYS},
    /* Wi-Fi calling: vpn_pps refused the ePDG login with {"missing_attr":["localid"]} (2.51-16):
       generate_modified_nai_id (file 0x315360) builds the IKE IDi only for the Verizon IDRs
       vzwims/vzwapp and leaves it empty for any other carrier. Its non-Verizon branch (0x315454:
       log a warning, return) becomes strlcpy(localid, localakan, 0x80): localakan, the
       0<IMSI>@nai.epc.mncXXX.mccYYY.3gppnetwork.org NAI from generate_nai_id, sits 0x80 bytes after
       localid in the profile (+0x39a vs +0x31a) at both call sites, and on the explicit-profile
       path generate_nai_id runs first. That NAI is the IDi TS 24.302 asks for; Verizon's adds the
       Wi-Fi MAC. `add.w r1, r6, #0x80; mov r0, r6; movs r2, #0x80; blx strlcpy; b.n epilogue`
       (r6 = localid, strlcpy PLT 0x6b448, epilogue 0x325470). */
    {0x315454, 14, {0x0c, 0x4b, 0x40, 0xf6, 0x9b, 0x41, 0x11, 0x4a, 0xeb, 0x58, 0x7a, 0x44, 0xb5, 0x32},
     {0x06, 0xf1, 0x80, 0x01, 0x30, 0x46, 0x80, 0x22, 0x45, 0xf5, 0xf4, 0xef, 0x06, 0xe0}, PATCH_RETIRED},
    /* Wi-Fi calling: create_vpn_session (file 0x31590c) turns each IKE proposal's hash and PRF,
       and each ESP proposal's hash, into "sha1" when the carrier XML says sha1 and "none"
       otherwise (cellular-control gives 1 for "sha1", 0 for anything else). Vodafone IT's ePDG
       answered our AES/SHA1/DH 14,5,2 offer with NO_PROPOSAL_CHOSEN (tcpdump, 2.51-22), and the
       adapter and iked both take sha256. The three "none" literals (IKE hash, IKE PRF, ESP hash)
       point to "sha256" instead, the tail of "EVP_sha256" in .dynstr (file 0x435f, in the mapped
       read-only segment), so any non-sha1 hash in the XML becomes SHA-256. The ESP PFS group is
       a number the adapter turns into "none", not these literals. */
    {0x316614, 4, {0x90, 0x20, 0x03, 0x00}, {0xaf, 0xe1, 0xce, 0xff}, PATCH_ALWAYS},
    {0x31661c, 4, {0x80, 0x20, 0x03, 0x00}, {0x9f, 0xe1, 0xce, 0xff}, PATCH_ALWAYS},
    {0x316644, 4, {0xa8, 0x1e, 0x03, 0x00}, {0xc7, 0xdf, 0xce, 0xff}, PATCH_ALWAYS},
    /* That plain NAI then reached iked, which base64-decodes the IDi ("b64_decode failed for Local
       Auth ID", like the IDr, Gateway Request ID; 2.51-20): the stale epdg adapter passes profile
       values through as they are, while today's iked adapter encodes them. So the whole function
       now writes localid = base64(localakan) for any IDR, and the strlcpy above is retired (it
       sits in the old body, which is no longer reached). The encoder reads NUL-terminated
       localakan at localid + 0x80, pads with '=', and uses the alphabet already in .rodata (file
       0x3a59cf, PC-relative literal at +0x64). The NAI gives 72 characters, within localid's
       0x80. Assembled with llvm-mc; source in the Wi-Fi calling notes. */
    {0x315360, 16, {0x2d, 0xe9, 0xf0, 0x43, 0x0e, 0x46, 0x44, 0x49, 0x85, 0xb0, 0x44, 0x4d, 0x07, 0x22, 0x79, 0x44},
     {0xf0, 0xb5, 0x0a, 0x46, 0x01, 0xf1, 0x80, 0x01, 0x16, 0x4f, 0x7f, 0x44, 0x0b, 0x78, 0x2b, 0xb3}, PATCH_ALWAYS},
    {0x315370, 16, {0x04, 0x46, 0x7d, 0x44, 0x45, 0xf5, 0xc2, 0xed, 0x38, 0xb1, 0x41, 0x49, 0x20, 0x46, 0x07, 0x22},
     {0x4c, 0x78, 0x00, 0x2c, 0x0c, 0xbf, 0x00, 0x25, 0x8d, 0x78, 0x18, 0x04, 0x40, 0xea, 0x04, 0x20}, PATCH_ALWAYS},
    {0x315380, 16, {0x79, 0x44, 0x45, 0xf5, 0xbc, 0xed, 0x00, 0x28, 0x64, 0xd1, 0x3e, 0x4b, 0xef, 0x58, 0x07, 0xf1},
     {0x28, 0x43, 0x86, 0x0c, 0xbe, 0x5d, 0x02, 0xf8, 0x01, 0x6b, 0xc0, 0xf3, 0x05, 0x36, 0xbe, 0x5d}, PATCH_ALWAYS},
    {0x315390, 16, {0x4b, 0x00, 0x46, 0xf5, 0x2c, 0xee, 0x04, 0x46, 0x00, 0x28, 0x69, 0xd0, 0x46, 0xf5, 0xcc, 0xef},
     {0x02, 0xf8, 0x01, 0x6b, 0x64, 0xb1, 0xc0, 0xf3, 0x85, 0x16, 0xbe, 0x5d, 0x02, 0xf8, 0x01, 0x6b}, PATCH_ALWAYS},
    {0x3153a0, 16, {0x00, 0x23, 0x2d, 0x22, 0x04, 0xe0, 0xe1, 0x56, 0x3a, 0x29, 0x08, 0xbf, 0xe2, 0x54, 0x01, 0x33},
     {0x4d, 0xb1, 0x00, 0xf0, 0x3f, 0x06, 0xbe, 0x5d, 0x02, 0xf8, 0x01, 0x6b, 0x03, 0x31, 0xdd, 0xe7}, PATCH_ALWAYS},
    {0x3153b0, 16, {0x83, 0x42, 0xf8, 0xdb, 0x34, 0x4a, 0x97, 0xf9, 0xa0, 0x30, 0xad, 0x58, 0x9b, 0xb9, 0x97, 0xf9},
     {0x3d, 0x26, 0x02, 0xf8, 0x01, 0x6b, 0x3d, 0x26, 0x02, 0xf8, 0x01, 0x6b, 0x00, 0x26, 0x16, 0x70}, PATCH_ALWAYS},
    {0x3153c0, 8, {0xa8, 0x30, 0xab, 0xb9, 0x97, 0xf9, 0xb0, 0x30},
     {0xf0, 0xbd, 0x00, 0xbf, 0x61, 0x06, 0x09, 0x00}, PATCH_ALWAYS},
    /* SDP b=RR/b=RS. Every SDP says b=RS:0 b=RR:0 (RTCP off); Telekom DE ends calls with
       503 (1:223) as soon as it sees our SDP, and its own offers carry b=RS:600 b=RR:2000.
       calcRtcpBandwidth (0x1d9ac8) first checks the RTCP period at this+0x608 and writes
       RR = RS = 0 when it is <= 0. The period is getInt("MediaDialog.PeriodSR", 1000) only if
       the media check at vtable +0x120 (0x1db26c) passes, else 0, and on these calls it is 0.
       `ble` becomes `nop`, so the scheme-3GPP formula always runs: RR = 3.75% and RS = 1.25%
       of AudioBandwidth * 1000. The non-3GPP branch divides by the period, so this stays
       per carrier (data/rtcp-bw-<id>), on carriers known to use scheme 3GPP. */
    {0x1d9b16, 2, {0x55, 0xdd}, {0x00, 0xbf}, PATCH_RTCP},
    /* The formula reads "Updated.MediaDialog.AudioBandwidth", 0 at offer time. The literal
       read at 0x1d9b6e is moved 8 bytes on, to the string's own suffix
       "MediaDialog.AudioBandwidth" (41 from startup), giving b=RR:1537 b=RS:512. */
    {0x1d9c1c, 2, {0xe7, 0x15}, {0xef, 0x15}, PATCH_RTCP},
    /* Per-carrier home domain. The setter (0x8d0ea) keeps the domain in the base slot +0x300
       with its source; while that source is 9 (IMSI/IMPU-derived) or 2 (@ims
       Home_network_domain_name), it only accepts a new value from source 7 or 9, so the
       carrier config always lost to the IMSI domain. `sub.w lr, r4, #9` becomes `#2`: the
       accepted pair is now 7 or 2, so the config replaces the IMSI domain whichever comes
       first and the IMSI domain can't take it back. The value stays in +0x300 with the stock
       write, so every reader agrees (the dial getter, the HomeDomain dump, registration). */
    {0x8d176, 2, {0x09, 0x0e}, {0x02, 0x0e}, PATCH_HOME},
    /* 2.34-2.37 moved source 2 into the override slot +0x320 as source 7 instead. That left
       +0x300 empty, which code reading it directly can't handle: CoopVoce logged
       `HomeDomain[0]:` and looped on `route: INVALID to CELL` with no REGISTER. */
    {0x8d218, 2, {0x07, 0x2c}, {0x02, 0x2c}, PATCH_RETIRED},
    {0x8d220, 2, {0x22, 0x46}, {0x07, 0x22}, PATCH_RETIRED},
};

#define PATCH_COUNT (sizeof(patches) / sizeof(patches[0]))

int ims_patch_buffer(unsigned char *buf, size_t len)
{
    unsigned wanted = (g_ims_patch_home_domain ? 1u << PATCH_HOME : 0) | (g_ims_patch_rtcp_bw ? 1u << PATCH_RTCP : 0);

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
        rc = -1;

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
    char trust[PATH_BUF + 1];
    int rc;

    snprintf(path, sizeof(path), "%s/ims_rrm", g_init_path);

    rc = ims_patch_file(SYSTEM_PATH, path);
    if (rc < 0)
    {
        /* Drops a link to a broken copy. The real file on the read-only rcfs can't be deleted. */
        unlink(SYSTEM_PATH);
        rc = ims_patch_file(SYSTEM_PATH, path);
    }
    if (rc < 0)
    {
        log_msg("[BBE] IMS_RRM: unpatched (unknown build)");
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
    snprintf(trust, sizeof(trust), "!%s", path);
    char *argv[] = {"/proc/boot/pathtrust", trust, NULL};
    if (run_cmd_spawn(argv, NULL) != 0)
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
