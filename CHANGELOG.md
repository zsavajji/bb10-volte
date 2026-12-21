# Changelog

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
