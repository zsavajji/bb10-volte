# Next steps: incoming calls dropped at answer (Koodo)

Written 2026-12-11. Background and sources: `reports/SIP 500 cause 111 at answer.md`. Case details: `agent-memory/koodo-epdg.md`.

**Status, 2026-12-12: resolved by a patch that was not on this list.** The phone now sends its SDP answer while ringing (step 3 below, "new candidate"), and the tester has had no dropped call since. The full write-up, with the possible causes, the tradeoffs and what is still open, is in `reports/Calls dropped at answer on Koodo - the fix.md`. The rest of this file is the plan as it stood, kept for the record; items 6 to 8 were not needed.

## The problem

Incoming calls to the BlackBerry on Koodo are released by the network about a second after answer, intermittently. Our SIP is the same on good and failed calls. Outgoing calls always work. It happens over LTE and over Wi-Fi calling, with callers on Koodo, Telus (iPhone on Wi-Fi calling) and Bell.

- The BlackBerry gets a BYE with no Reason about 0.3 s after it answered the network's re-INVITE.
- A Pixel caller on Bell never sees the answer: it gets SIP 500 with `Q.850;cause=111` while still ringing. The narrowband-to-wideband codec switch that good calls get just before going active never arrives.
- An iPhone caller sends the BYE itself with `Reason: SIP;cause=200;text="Received reject SDP"`.

## What the research concluded

- The 500 was most likely composed by a node in the caller's own network, reacting to the SDP exchange the network runs toward the caller when we answer. Moderate confidence.
- Best-supported trigger: content of our SDP answer, led by the four precondition lines (`a=curr:qos` / `a=des:qos`) that TS 24.229 5.1.4.1 says a called phone must not send when the INVITE has no preconditions.
- Best explanation of the intermittency: a timing race between the two answer-time exchanges (the re-INVITE toward us and the update toward the caller).
- Nothing is proven. No public trace matches, and the SDP that reaches the caller on a failed call has never been captured.

## Step 1: no build, tester only

These decide whether any build is worth making.

1. **Koodo SIM in a supported phone**, 20 incoming calls from the same callers. A clean run points at our client. A drop points at the line or the network, and we stop building.
2. **iPhone console log of one failed call** (CommCenter, `sdp.session`). After `Missing audio settings!` it prints the exact SDP the iPhone rejected. This is the single observation that separates the hypotheses.
3. **BlackBerry debug bundle right after a failed call from the Pixel**, with the Pixel logcat of the same call. We have never seen our side of a call that produced the 500.
4. **Confirm Call Control is off** on the Koodo account.

## Step 2: with test build 2.51-75 as built

5. **Wi-Fi calling switch off, 20 incoming calls over LTE.** With the switch off, `ims_rrm` carries only the 2.50 patches plus the 3DES ones. The one LTE drop on record was with the switch on. If the drops vanish, our Wi-Fi patches are involved; if not, they are cleared.

## Step 3: test builds, one change each

6. **Put `max-red` back in the answer.** TS 26.114 says it "shall be included". The `ims_rrm` binary has a `MediaDialog.MaxRed0` setting and an "Adding 'max-red:0'" log line, so this is probably configuration only. Not verified: check that the key exists in the DCA objects and changes the answer before shipping it.
7. **Drop the four precondition lines** when the offer has none. Top-ranked change in the report. Needs a patch to the `ims_rrm` SDP builder: the lines stay even with `UsePreconditions` off.
8. Only if 6 and 7 both fail:
   - add `a=fmtp:<pt> 0-15` for telephone-event;
   - hold RTP until the send-receive answer has gone out;
   - answer `b=RS:0` / `b=RR:0` when offered zeros.

Leave these alone, the specifications allow them: `a=maxptime:240`, `b=AS:38`, the missing `/1`, `mode-change-capability=2`, choosing AMR-WB under an EVS-first offer, answering receive-only to a send-only offer.

## How to judge a build

20 or more incoming calls, over at least two sessions and from more than one caller. Six good calls in a row already happened with the unpatched client, so a short clean run proves nothing.

## Already checked

- A good call and a dropped call came through the same Telus P-CSCF, so that node does not separate them.
- Drops occur with both forms of the incoming offer (the caller's own SDP, and a gateway-made one with `b=RS:0` / `b=RR:0`), so the offer form does not explain them.
- Time from ringing to answer does not separate good from failed calls.
- The Pixel logcat holds no SIP or SDP and does not pass up the `X.int` reason code. Getting those needs a modem-level trace.
- Our logs do not hold the SDP origin (`o=`) or media address (`c=`) lines, so node identity cannot be compared further from them.

## Results, 2026-12-11 evening

Three BlackBerry bundles and two Pixel logcats, all on test build 2.51-75. Details: `agent-memory/koodo-epdg.md`.

- **Item 5 is answered: the Wi-Fi patches are cleared.** With the Wi-Fi calling switch off, 3 of 11 incoming calls over LTE failed, plus one more earlier the same evening. With the switch on and the phone registered over Wi-Fi, 5 of 8 failed. The two rates are not significantly different.
- **Item 3 is done.** For one failed call we have both sides. Our SIP is byte-identical to a good call from the same caller ten minutes later, once call identifiers, ports and addresses are normalised.
- The BYE we receive on a failed call from the Bell caller now carries `Reason: X.int;reasoncode=0x00000870;add-info=05EA.0248.01C7` and `Q.850;cause=31`. The Pixel gets its 500 with `X.int` in the same tenth of a second. One node releases both legs.
- The caller's leg is updated from our second answer (the send-receive one), not the first. In a good call the Pixel switches to wideband 0.42 s after our second 200 OK; in a failed call the 500 arrives 0.42 s after it. The failure is an immediate rejection at that update, not a timeout.
- Not separating good from failed: the Telus entry node, the media gateway address, ring time, answer time, and when the voice bearer comes up.

Tester's answers, 2026-12-12:

- **Item 1 is open again.** The tester first reported that the Koodo SIM in the Pixel takes every incoming call, then that those calls were falling back to 3G. A call on 3G does not test the line's VoLTE path, so the result says nothing yet. It needs VoLTE switched on for that SIM in the Pixel, or another VoLTE phone.
- **Item 4: Call Control is not active.**
- Item 2 (iPhone console log) is still open.

New candidate for step 3, ahead of the others: let `ims_rrm` send its SDP answer during ringing (183 before 180, no SDP in the 200 OK). The stack is configured for it and skips it only because the Telus INVITE has no `precondition` tag. Two bytes at file offset `0x1afb14`; details in `agent-memory/binary-patch-sites.md`. Tested on Koodo in 2.51-76 behind a per-carrier file; applied to every carrier from test build 2.51-78.

First result, 2026-12-12: the patched build answered 16 incoming calls over LTE and Wi-Fi and none was dropped (10 of them with the Pixel log alongside). The evening before, unpatched, 8 of 19 were. The voice bearer now comes up during ringing. Still to do before calling it fixed: 20 or more calls over two sessions and from more than one caller.

## Proposed order

Ask the tester for 1 and 2 now. Prepare the `max-red` build (6) in the meantime, since it is the cheap one.
