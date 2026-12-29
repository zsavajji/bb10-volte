# Changelog

## 3.1.4

### Calls and Wi-Fi calling

- Keep Wi-Fi calling registered when the phone reads its call forwarding or call waiting settings. Doing this on 3G could make calls fail for about two minutes once LTE was back. Checked in emulation; not confirmed on a phone yet.
- Fix a crash of the phone's VoLTE service after Wi-Fi calling connected and dropped again within seconds. VoLTE came back by itself, usually in under a minute. Checked in emulation; not confirmed on a phone yet.
- Fix VoLTE staying off for minutes after Wi-Fi calling connected and dropped again. The network kept refusing the LTE connection for calls, on Bouygues Telecom for 5 minutes, until Wi-Fi calling was back. Not confirmed on a phone yet.
- Fix calls that ended when the other side put them on hold, seen on Bouygues Telecom. The phone answered with an invalid media description. Checked in emulation; not confirmed on a phone yet.
- Start Wi-Fi calling again after a reboot when its VPN service failed to start. Restarting the phone within a minute of an install could leave Wi-Fi calling off until the next install.

### Text messages over VoLTE and Wi-Fi

- Fix incoming texts that arrived twice on Bouygues Telecom. The network did not accept the phone's delivery report and sent the text again over 2G/3G.
- Send the next texts when one gets no answer. A text without an answer could block all later ones until a reboot. It now shows as failed after about 35 seconds.
- Hide silent texts, which networks send without content, for example after a missed call. They showed up as empty messages.

### Battery

- Add the `gps-release` switch, off by default. After a modem reset, GPS can stay on with no app using it, and the switch ends that. Tested on a Classic. See [GPS left on after a modem reset](docs/stuck-gps.md).

### Debug reports

- Hide more text message data.

## 3.1.3

### Calls and reliability

- Set the routes to the carrier's call servers after every IMS restart. In rare cases the addon could miss the request, and incoming calls or the other side hanging up might then not reach the phone.
- Apply the LTE voice settings of 3.1.2 on phone models it skipped, such as some Passports. The modem has no default settings for them, so the addon now supplies BlackBerry's own values for the same hardware. This fixes LTE calls that failed with SIP 503 on Free Mobile France with a Passport: outgoing calls work, incoming calls still need testing. The other models have not been tested. **Restart the phone after installing.**
- Keep the dial format and VoLTE on when Free Mobile France refuses a call because it could not set up a voice channel. The addon took this for a refused number format and ended up turning VoLTE off.

### USSD codes

- Send USSD codes such as `*100#` over the cellular network while VoLTE is connected. They got no answer and timed out after about 30 seconds. The phone may switch to 2G or 3G for a few seconds. Tested on Telekom Germany.

## 3.1.2

**Restart the phone once after installing this version.** The new LTE voice settings only take effect after a restart.

### Calls

- Fix LTE calls that failed with SIP 503 on T-Mobile Poland, Orange Poland and Telekom Germany. BlackBerry's settings for these carriers told the network that the phone can't use an LTE voice channel. The addon now uses the modem's own defaults, on every carrier. On Telekom Germany, outgoing calls ring, but an answered call and incoming calls still need testing.
- On carriers where BlackBerry's settings don't cover this, removing the addon probably leaves the modem's defaults in place.

### Wi-Fi calling

- Wi-Fi calling was reported working on Telekom Germany and Orange Poland.
- Always log in at the gateway of the SIM's own carrier. A phone camped on another carrier's network used that carrier's gateway, which refused the SIM. This case has not been tested on a phone yet.
- Sign out of IMS when Wi-Fi drops and only 2G is available, so calls go over 2G instead of hanging. This case has not been tested on a phone yet either.
- Stop turning the radio off and on when only emergency calls are available.

### Battery

- Check the phone's state less often while the screen is off and Wi-Fi calling is disabled.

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
