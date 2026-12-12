# Calls dropped at answer on Koodo: the fix, the quirks, the open questions

Written 2026-12-12. This closes the investigation planned in `next-steps.md` and researched in `reports/SIP 500 cause 111 at answer.md`.

## Summary

Incoming calls to a BlackBerry on Koodo (Telus network) were released by the network about a second after answer, in roughly four calls out of ten. The fix is a two-byte patch of `ims_rrm`: the phone now sends its SDP answer while ringing, in a 183, instead of in the 200 OK. With it the tester had no dropped call: 16 of 16 in the logs we read, then a further session he reported as clean.

Why the network dropped the calls is still not known. The patch changes when our answer goes out, not what it says, so the evidence points at a timing problem in the network at answer time and away from the content of our SDP.

The same work turned up a second, unrelated fault that looks like a fix to the tester and is not one: the kernel holds only 32 IPsec security associations (SAs), our daemon leaked them, and once the table was full incoming calls silently arrived over 3G. That is fixed too.

## The problem

- **On the BlackBerry:** an incoming call is answered, and 0.3 to 0.7 s later a BYE arrives. Outgoing calls always worked.
- **On the caller's phone:** it is still ringing when the call fails. A Pixel on Bell got SIP 500 with `Q.850;cause=111`. An iPhone on Telus sent the BYE itself with `Reason: SIP;cause=200;text="Received reject SDP"`.
- **Where:** over LTE and over Wi-Fi calling, with callers on Koodo, Telus and Bell.
- **How often, unpatched (2026-12-11, both phones logged):** 3 of 11 over LTE with Wi-Fi calling switched off, 5 of 8 over Wi-Fi. One more failure the same evening is in the BlackBerry log only.

## What the logs showed

- **Our SIP was the same on good and failed calls.** A failed call and a good call from the same caller, ten minutes apart, match byte for byte once call identifiers, ports and addresses are normalised.
- **The Telus flow has two exchanges at answer.** The INVITE offers `a=sendonly`. The stock stack answered in the 200 OK with `a=recvonly`. The network then sent a re-INVITE offering `a=sendrecv`, and we answered that.
- **The caller's leg is updated from our second answer.** In a good call the Pixel switched from narrowband to wideband 0.42 s after our second 200 OK. In a failed call its 500 arrived 0.42 s after our second 200 OK. So the failure is an immediate rejection at that update, not a timeout.
- **One node releases both legs.** With the Bell caller, the BYE we received carried `Reason: X.int;reasoncode=0x00000870;add-info=05EA.0248.01C7` and `Q.850;cause=31`. The Pixel got its 500 with `X.int` in the same tenth of a second.
- **The voice bearer came up late.** The network only learned our codec when we answered, so the dedicated voice bearer (QCI 1) was set up about 0.1 s after answer. On failed calls it was removed again about 30 ms before the BYE reached us.
- **Nothing on our side separated good from failed:** not the Telus entry node, the media gateway address, ring time, answer time, or when the bearer came up.

## The fix

### What the stack was doing

BlackBerry's own configuration tells `ims_rrm` to answer early. Its sign-in log shows `MediaDialog.EarlySdp = 2`, `MediaDialog.Send183Before180 = 1` and `MediaDialog.Omit200OkSdp = 1`: a 183 with the SDP answer, then the 180, then the 200 OK.

The code only does this when the INVITE lists `precondition` in `Require` or `Supported`. For an INVITE without it, `onDialogStart` passes `sendEarlyProgressMessage` a "preconditions disabled" flag, and that flag skips both the 183 and the SDP in the 18x. Telus's INVITE has no precondition tag, so the phone sent a bare 180 and answered in the 200 OK.

### The patch

One instruction at file offset `0x1afb14` of `ims_rrm`: `movs r1,#1` becomes `movs r1,#0` (`01 21` to `00 21`). It is in the patch table in `src/ims_patch.c` and applies to every carrier.

- **INVITEs with a precondition tag are not affected.** They take the other branch and never reach this instruction.
- **The phone still rings.** A call without preconditions uses the stack's "null" precondition policy, whose state is always 0, and the 180 is sent whenever that state is below 2.
- **Media still starts at answer.** The microphone opens after the answer command, also when the early answer is `a=sendrecv`. This was checked on a precondition carrier (Beeline), where the stock code already answers early that way, and on the patched Koodo calls.

### What a patched call looks like

1. INVITE in, `100 Trying` out.
2. `183 Session Progress` out with the SDP answer, sent reliably, about 60 ms after the 100.
3. PRACK in. The voice bearer comes up about 0.3 s after the 183.
4. `180 Ringing` out about 1.2 s after the 183. The phone starts ringing here.
5. On answer: `200 OK` out, ACK in, the network's re-INVITE with `a=sendrecv`, our 200, ACK.

In the `ims_rrm` log: `Sending 183 before 180`, then `Not sending SDP again because EarlySdp==2 and non-preconditions call`.

### Evidence that it works

| Build | Path | Answered | Dropped |
|---|---|---|---|
| Unpatched (2026-12-11) | LTE | 11 | 3 |
| Unpatched (2026-12-11) | Wi-Fi | 8 | 5 |
| Patched (2026-12-12) | LTE | 9 | 0 |
| Patched (2026-12-12) | Wi-Fi | 7 | 0 |

Ten of the patched calls have the caller's log alongside: all ten connected. The tester then ran a further session on the next build and reported no drops; we did not read a bundle from it.

What this does not cover: every patched call came from one caller, a Pixel on Bell. The Koodo caller and the Telus iPhone that failed before have not been retried.

## Possible culprits

None of these is proven. They are ordered by how well the evidence supports them.

1. **A race in the network at answer time (best supported).** Before the patch, three things happened in the half second after answer: the first offer/answer exchange, the set-up of our voice bearer, and the update of the caller's leg. The patch moves the first two into the ringing phase and leaves the third where it was. The content is unchanged and the calls now work, so something that was still in progress at answer was most likely being raced by the update towards the caller. Which element lost the race (the Telus access border, its application server, or the caller-side node that stamps `X.int`) cannot be told from phone logs.
2. **The caller-side node rejecting an update it was not ready for.** The 500 with cause 111 and the `X.int` reason come from a node on the caller's side of Telus. It may reject a media update that arrives while its own early dialog is in a particular state. This is the reading of the research report; it fits the single release point but does not explain why answering earlier on our leg cures it, unless the two are the same race seen from the other end.
3. **Differences between network nodes.** Calls enter through different Telus nodes and media gateways. None of the ones we could see separated good from failed calls, but nodes further in are invisible to us.
4. **The content of our answer (effectively ruled out).** The report's leading suspects were the four precondition lines in our SDP (`a=curr:qos`, `a=des:qos`) and the missing `max-red`. Both are still exactly as they were, in the 183 and in the 200 OK, and the calls work. The RTCP bandwidth lines are ruled out separately: the drops happened with `b=RS:512`/`b=RR:1537` and with `b=RS:0`/`b=RR:0`.
5. **Our Wi-Fi calling patches (ruled out).** The drops happened with the Wi-Fi calling switch off, when none of those patches are applied.

## Tradeoffs

- **It applies to every carrier whose INVITE has no precondition tag.** That was a deliberate choice: the package has to work on carriers nobody has analysed. Known to take this path are Koodo/Telus, Telekom DE and Spark NZ. On such a carrier where incoming calls work today, the call flow changes anyway. A 183 with the answer is what ordinary VoLTE phones send, so the risk is low, but only Koodo has been tested.
- **Ringing starts about 1.2 s later.** The stack waits that long between the 183 and the 180.
- **The network reserves a voice bearer for calls that are never answered.** That is normal for VoLTE phones.
- **The 200 OK still carries the SDP.** `Omit200OkSdp` is set, but the stack did not omit it in the patched calls. The network accepted the repeated, identical answer.
- **It is a binary patch.** Like every entry in the table, it only applies to the one `ims_rrm` build the daemon recognises by size and stock bytes.
- **We fixed a symptom without knowing the cause.** If Telus changes the behaviour behind it, we have no way to notice except new reports.

## The IPsec SA limit

### What happened

On the first test of the patch the tester saw no drops, then noticed that calls rang a few seconds late, the VoLTE indicator went out, and the signal jumped to full bars. The calls were arriving over 3G.

- The kernel (`io-pkt`) accepts 32 IPsec SAs and refuses the 33rd with "Not enough memory". This was measured on a stock Passport with dummy entries.
- An IMS registration needs four transport-mode SAs, made through `vpn_pps`.
- Every time our daemon restarts `vpn_pps`, which it does at each Wi-Fi calling switch change, the new `vpn_pps` no longer knows the old sessions and their SAs stay in the kernel. Some re-registrations over Wi-Fi leave SAs behind as well.
- With 30 stale SAs, the next registration got two of its four. `vpn_pps` logged `ims_cmd_setup_sa: … returned error [12]: Not enough memory` and `ims_rrm` logged `setup_sa failed, error: 12`.
- The registration still succeeded and the status said connected. The two missing SAs are the ones for our server port, where the network sends INVITEs. So no INVITE arrived, and the network paged the phone over 3G instead.

### What the daemon does now (`src/ims_ipsec.c`)

- **Before every `ims_rrm` start**, when no `ims_rrm` is running, it deletes all transport-mode SAs and transport-mode policies with `setkey`. Tunnel-mode entries are left, so a Wi-Fi calling or VPN tunnel is not touched. Log line: `IPSEC_SA: <n> stale entries removed`.
- **A watchdog** in the health check: every 10 minutes while registered and idle, if the kernel holds 24 or more SAs, it restarts IMS, which runs the cleanup. It gives up after three restarts in a row. Log line: `IPSEC_SA: <n> in the kernel, restarting IMS`.

### Tradeoffs of this fix

- **The leak is contained, not removed.** `vpn_pps` still forgets its sessions on restart, and some Wi-Fi re-registrations still leave entries behind.
- **A watchdog restart costs 10 to 20 s without registration**, at most about once a day at the leak rate seen overnight on Wi-Fi.
- **The cleanup removes every transport-mode SA on the phone.** Nothing else on BB10 is known to use transport-mode IPsec; if something does, it loses its SAs at each IMS start.
- **The cleanup code has not been seen in a log we read.** It was verified by hand on a Passport with dummy entries and by host tests; the tester ran the build that contains it and reported no drops.

## Quirks found along the way

These are things to know when reading a bundle from this network or this phone. None of them is fixed unless it says so.

- **A fallback to 3G hides IMS failures.** When the network cannot deliver a call over IMS it pages the phone on 3G, and the call works. "No drops" from a tester means nothing until the log shows the call path as `ims_cellular` or `ims_wifi`. The same trap voided the test with the Koodo SIM in another phone: its calls had gone over 3G.
- **Calls arrive over 3G for about 20 s after moving from Wi-Fi back to LTE,** while IMS re-registers.
- **A call answered at the moment LTE drops hangs for 45 s.** The 200 OK is retransmitted with no ACK, the call shows as connected and silent, and it only ends when the bearer goes. The tester's phone sits at the LTE cell edge (about -128 dBm), where LTE drops for a few seconds every minute or two.
- **A reconnect that keeps the same address can be refused with SIP 494.** After a settings change restarted `ims_rrm` on the same IMS address, it picked the same client ports as its predecessor and the protected REGISTER got `494 Security Agreement Required`, twice, 60 s apart. A new data connection cured it. The same pattern was seen earlier on Telekom DE. A carrier reload on such restarts would avoid it; not written.
- **A changed ePDG address does not reach the tunnel.** DNS returned a second Telus gateway address and the profile got it, but `iked` still logged in to the address from the previous reload. This matters if a cached gateway is ever dead.
- **Over Wi-Fi overnight, IMS dropped for 2 min 40 s about every 54 minutes.** It looks like the hourly re-registration failing once and recovering on a later try. Not looked into.
- **`cellular-control` can crash during the carrier reload that follows a Wi-Fi calling switch change.** One core: a segfault in `memcmp` called from `handleBmBearerUpdateReg`, comparing two 440-byte blocks whose pointers were both null. It is stock code; the system restarted the process and IMS registered 15 s later.
- **`ims_rrm` can crash when Wi-Fi drops just after the tunnel came up.** One core, on an older build: a null object in its registration-update handler. The daemon restarted it.
- **One freeze is unexplained.** Right after an install with Wi-Fi calling on, the tester's phone froze for 10 to 15 s and then had neither Wi-Fi nor mobile data until he restarted it. No `io-pkt` core was written, so it was not the stack overflow seen earlier on another phone. The phone then had no cellular service for about 56 minutes, which had started before the install and is also unexplained.
- **The log buffers are short.** The SIP buffer of `ims_rrm` holds about 30 s on a busy phone and its main buffer about 20 s, so a bundle has to be taken right after the call of interest. The clocks of the two phones differed by about 0.2 s.
- **The debug report now lists core files** (`/var/log/*.core`, names and times only). A core is a raw memory dump and is never collected automatically.

## What is still open

- A second caller on the patched build, above all the Telus iPhone that failed before.
- The first bundle from any other carrier whose INVITE has no precondition tag: check that the phone rings and incoming calls connect.
- The cause in the network.
- The quirks above that say "not written" or "not looked into".

## Where things are

- `src/ims_patch.c`: the patch entry at `0x1afb14`, with the reasoning in its comment.
- `src/ims_ipsec.c`, called from `src/ims_service.c` and `src/ims_registration.c`: the SA cleanup and the watchdog.
- `tests/test_ims_patch.c`, `tests/test_ims_ipsec.c`, `tests/test_ims_health.c`, `tests/test_wifi_epdg_vpn.c`: the host tests.
- Test build 2.51-78 contains both fixes.
