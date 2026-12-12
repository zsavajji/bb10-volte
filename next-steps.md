# Next steps: incoming calls dropped at answer (Koodo)

Written 2026-12-11. Background and sources: `reports/SIP 500 cause 111 at answer.md`. Case details: `agent-memory/koodo-epdg.md`.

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

## Proposed order

Ask the tester for 1 and 2 now. Prepare the `max-red` build (6) in the meantime, since it is the cheap one.
