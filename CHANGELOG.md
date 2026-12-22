# Changelog

## 3.1.1

### Calls

- Fix incoming calls on Vietnamobile that ended after about 10 seconds. The phone sent its ringing replies on a new connection, which the network refused.
- Set up the voice channel even when a Wi-Fi calling login delays its notice. On some networks, such as Viettel and Vietnamobile, calls over LTE failed after about 8 seconds with Wi-Fi calling on.

### Wi-Fi calling

- Support Wi-Fi calling on Vietnamobile.
- Keep the tunnel when the carrier settings reload at startup. If the gateway answered quickly, Wi-Fi calling could stop working until a restart.
- Pause a gateway that refuses every login, as already done for one that never answers.
- Stop IMS when mobile data is turned off while the addon is starting, and apply setting changes during that wait.

## 3.1.0

### Wi-Fi calling

- Start Wi-Fi calling with Wi-Fi as the default connection, even when LTE is unavailable. A Passport on T-Mobile Poland registered before LTE came up. Incoming and outgoing Wi-Fi calls worked while LTE was present, on GSM only, and after the phone rebuilt the tunnel in airplane mode.
- Improve gateway compatibility with carrier-specific settings for IPv4 tunnels and gateway discovery. Wi-Fi calling worked on T-Mobile Poland and Beeline, and was reported working on MegaFon and MTS.
- Recover more reliably after a tunnel drops or the phone changes networks. This includes faster IMS registration after a move, fewer duplicate registration attempts, and tunnel rekey support for carriers that require PFS.

### Calls and reliability

- Fix incoming calls that failed to ring or were rejected as busy on some networks. Fix a dialer freeze when the remote end changed codecs while ringing.
- Keep the selected dial format when the network returns SIP 503 because it could not allocate a voice bearer.
- Improve recovery from a stuck dialer and reload the right Wi-Fi calling settings when the SIM changes.

### Packaging and diagnostics

- The standard release ZIP skips automatic diagnostic snapshots. You can still create a debug report from VoLTE Manager. The debug ZIP adds ePDG login and tunnel captures.

Cold boot directly into airplane mode with Wi-Fi enabled still needs phone testing.
