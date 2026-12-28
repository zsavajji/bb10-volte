# BB10 VoLTE Addon

**Enable VoLTE and Wi-Fi calling on BlackBerry 10 devices.**

An addon that enables Voice over LTE (VoLTE) and Wi-Fi calling (VoWiFi) on supported BlackBerry 10 devices, helping extend their usability as mobile carriers phase out legacy 2G and 3G networks.

![Platform](https://img.shields.io/badge/Platform-BlackBerry%2010-000000?logo=blackberry)
![OS](https://img.shields.io/badge/OS-10.3.x-blue)
![Requirements](https://img.shields.io/badge/Requires-AutoRoot%20v4%2B-orange)
![Status](https://img.shields.io/badge/Status-Experimental-yellow)

## 📑 Contents

- [About](#-about)
- [Features](#-features)
- [Installation](#-installation)
- [Compatibility](#-compatibility)
- [Wi-Fi calling](#-wi-fi-calling)
- [Carrier files and switches](#-carrier-files-and-switches)
- [Technical documentation](#-technical-documentation)
- [Building and testing](#-building-and-testing)
- [Disclaimer](#%EF%B8%8F-disclaimer)
- [Credits & Acknowledgments](#-credits--acknowledgments)
- [License](#-license)

## 📌 About

As mobile operators continue to retire older cellular networks, devices that rely on 2G or 3G for voice calls may lose their ability to make and receive calls, even when LTE data connectivity remains available.

This addon aims to address this limitation by enabling VoLTE functionality on supported BlackBerry 10 hardware. It can also carry calls and SMS over Wi-Fi, through the operator's Wi-Fi calling gateway, where the network offers one.

The project builds upon community research into the BlackBerry 10 VoLTE implementation and provides an installable addon distributed as a ZIP archive.

> **Note:** VoLTE availability depends on device hardware, firmware, carrier configuration, network compatibility, and operator provisioning. Installing this addon does not guarantee that VoLTE will work on every device or network.

## ✨ Features

- **VoLTE Enablement** — enables VoLTE-related functionality on supported BlackBerry 10 devices.
- **LTE Voice Calling** — aims to allow voice calls over LTE without relying on legacy 2G/3G networks.
- **Wi-Fi Calling** — calls and SMS over Wi-Fi through the operator's ePDG gateway, with handover to and from LTE. Experimental, off by default (see [Wi-Fi calling](#-wi-fi-calling)).
- **Extended Device Usability** — helps keep compatible BB10 devices useful as legacy cellular networks are decommissioned.
- **Self-Provisioning** — builds the carrier list and the VoLTE profile on the phone from Android's public carrier data (see [Network settings](#network-settings)).
- **Easy Installation** — a ZIP package, installed from the VoLTE Manager app or through AutoRoot's installer.
- **Community Research** — builds upon existing reverse engineering and proof-of-concept research from the BB10 community.

## 🚀 Installation

**Before installing:** back up important data and make sure you have a way to recover the phone if the addon causes unexpected behaviour. **Connect to Wi-Fi or switch Mobile Data on** before the first install: the first start downloads the carrier list.

### With the VoLTE Manager app (recommended)

1. Install **[VoLTE Manager](https://github.com/zsavajji/bb10-volte-manager/releases/latest)** on the phone (sideload the `.bar` with Sachesi or DDPB). Its install page needs AutoRoot v4 with root enabled.
2. Download `volte-<version>.zip` from the [latest release](https://github.com/zsavajji/bb10-volte/releases/latest) and copy it to the phone, for example to Downloads.
3. In the app, open **Install or clean up** and tap **Choose zip and install**, then pick the zip.

The result is saved in Documents as `volte-install-result.txt`. The same page has **Check** and **Clean up**, which remove the addon, conflicting VoLTE patches and their leftovers, and put back the stock IMS settings.

### From a terminal

1. Copy the zip to the phone, as above.
2. Open a terminal on the phone, or connect with SSH or Telnet if available.
3. Run AutoRoot's installer with the path to the zip:

   ```bash
   /var/rootdata/installer /path/to/volte-<version>.zip
   ```

### Updating

Install the new zip the same way, with the addon still running. An update normally needs no reboot (3.1.2 and 3.1.3 do, once, for LTE calls on some carriers) and keeps the carrier list and your settings; VoLTE is unavailable briefly while it registers again. If `/var/log/installer.log` shows `[BBE] UPDATE_FAILED`, reboot and install again. What the installer does is described in [How the VoLTE side works](docs/volte-internals.md#installing).

### Checking that it works

1. Reboot after a first install if the installer asks for it.
2. Open the app's **Status** page: mobile data and VoLTE (IMS) should read connected while on LTE.
3. Make and receive a call while on LTE.

## 📱 Compatibility

### Requirements

- A BlackBerry 10 phone with LTE, running OS **10.3.x**.
- **AutoRoot v4 or newer** installed on the phone.
- A SIM whose plan includes VoLTE.
- For Wi-Fi calling: a plan that includes Wi-Fi calling, on a network that offers it (see [Wi-Fi calling](#-wi-fi-calling)).

### Will it work on my network?

That depends on your phone, your network and your plan. Even when mobile data works fine over LTE, the network may still refuse calls over LTE from a BlackBerry. The only way to know is to try, and reports are welcome either way. Which networks have been tried, and with what result, is listed in [How the VoLTE side works](docs/volte-internals.md#11-known-limits).

### Network settings

Most networks need no setup: the addon works out the settings for your SIM by itself.

- **Connect to Wi-Fi or turn on mobile data before installing**, so the first start can download an up-to-date list of networks. If that fails, the app shows it and has a **Download carrier list** button.
- **The APN** (the access point name your network uses for data) is set for you. You can still change it in Settings as usual. If your network is unknown, the APN starts empty: enter the one your carrier gives you.
- **A wrong APN can drop the phone to 2G.** If that happens, correct the APN in Settings and select LTE again by hand. VoLTE reconnects by itself within a few minutes.

How this works, and how to write your own settings for a network, is in [How the VoLTE side works, section 4](docs/volte-internals.md#4-carrier-provisioning).

### Forcing voice over LTE (on by default)

Some networks accept VoLTE but tell the phone that calls over LTE are not supported, so every call would go over 2G/3G. While VoLTE is connected, the addon overrides that. It is still experimental:

- If your calls fail instead of falling back to 2G/3G, turn it off on the Advanced page of the app.
- Emergency calls have not been checked with it on.

### The VoLTE Manager app

A companion app shows whether VoLTE is working and lets you change its settings. Its pages:

- **Status**: mobile data, the VoLTE connection, your network and its APNs.
- **Call format**: how the phone addresses the number you dial. The addon finds a format your network accepts by itself; if none works, it turns VoLTE off for that SIM so calls use 3G or 2G.
- **Install or clean up** the addon.
- **Details**: the result of the last call, and the **Debug report** to send with a problem report.
- **Advanced**: the switches, including Wi-Fi calling.

The app has its own repository: **[bb10-volte-manager](https://github.com/zsavajji/bb10-volte-manager)**.

## 📶 Wi-Fi calling

The addon can carry calls and SMS over Wi-Fi, so they work where LTE coverage is poor or missing. BB10 already contains the pieces for this, but BlackBerry never turned them on for most networks, and several were broken. The addon configures and repairs them.

**How it works.** When your network has a Wi-Fi calling gateway, the VoLTE Manager app (0.1.0.41 or newer) shows a **Wi-Fi calling** switch. With it on, the phone connects to the gateway securely whenever it joins Wi-Fi, signs in with the SIM, and calls go over Wi-Fi while it is available. When Wi-Fi goes away, calls move back to LTE, usually within a few seconds. The details are in [How Wi-Fi calling works](docs/wifi-calling-internals.md).

**Status icon.** The stock Wi-Fi calling icon in the status bar is white while calls go over Wi-Fi, grey while the switch is on but IMS is on LTE, and hidden while the switch is off.

### Tested networks

| Network | Phone | Result |
| :--- | :--- | :--- |
| Koodo (Canada, Telus network) | Passport | Calls in and out, incoming SMS, handover to Wi-Fi and back, calls with no cellular service. |
| Spark (New Zealand) | Classic | Calls in and out. Back on LTE in 2 to 6 s after leaving Wi-Fi. |
| Vodafone (Ukraine) | Passport | Outgoing calls, a tunnel held for 13 hours. No incoming call tested yet. |
| Vodafone (Italy) | Passport | Registers, handovers in 1 to 5 s, outgoing calls. No incoming call tested yet. |
| T-Mobile (Poland) | Passport | Calls in and out over Wi-Fi while on LTE, on GSM only, and in airplane mode. |
| Beeline (Russia) | Passport | Calls in and out over Wi-Fi. |
| MegaFon and MTS (Russia) | Passport, Z30 | Wi-Fi calling reported working. |
| Vietnamobile (Vietnam) | Classic | Outgoing call over Wi-Fi. No incoming call tested yet. |
| Other networks | | The switch is offered when the gateway name resolves. Availability varies by carrier. |

### Turning it on and off

Use the switch on the Advanced page of the app. Each change restarts the daemon: VoLTE is unavailable briefly, the radio goes off for about 10 s while the carrier settings reload, and any VPN connection of your own drops because the VPN service restarts.

Without the app, create an empty `wifi-calling` file in `/var/addons/volte/data` to turn it on, or delete it to turn it off, then reboot.

Turning it off puts the phone's own Wi-Fi calling components back as they were (a reboot completes it).

### Known limits

Wi-Fi calling is experimental.

- **Starting without LTE.** With Wi-Fi calling enabled and a gateway available, 3.1.0 can register on Wi-Fi before LTE comes up. A fresh tunnel and calls in both directions were tested after entering airplane mode on a running phone. Booting directly into airplane mode with Wi-Fi enabled still needs testing.
- **Emergency calls over Wi-Fi have not been checked.** Do not rely on them.
- **Outgoing SMS over Wi-Fi** needs the **SMS over IMS** switch too; otherwise the phone sends SMS over 2G/3G, which a phone with only Wi-Fi does not have.
- **Weak Wi-Fi is not used.** The stock client moves to Wi-Fi only above a signal threshold, about -75 dBm.
- **VoLTE refused after leaving Wi-Fi.** On older versions, VoLTE could stay off on LTE after leaving Wi-Fi until a reboot. This is fixed; if it still happens, reboot and send a debug report.
- **Updates close the tunnel first.** Installing a new version over a running tunnel switches Wi-Fi off for a few seconds.

When reporting a Wi-Fi calling problem, take the **Debug report** within a minute or two of it: the system logs it needs wrap quickly. The full list of limits and open problems is in [How Wi-Fi calling works](docs/wifi-calling-internals.md#7-known-limits-and-open-problems).

## 📡 Carrier files and switches

The addon keeps its settings in `/var/addons/volte/data`. Most people never need to touch them: the app changes them.

**Your own carrier settings.** You can write a carrier profile or IMS settings for your network by hand, as `carrier-<carrierID>-volte.xml` or `ir92-<carrierID>` in that folder. How the addon finds your carrier, builds its settings and loads them is in [How the VoLTE side works, section 4](docs/volte-internals.md#4-carrier-provisioning), and the IMS settings in [section 5](docs/volte-internals.md#5-ims-configuration-ims_dca-ims_service).

**Switches** are empty files in the same folder: the file being there turns the switch on. The app's Advanced page flips the first seven (**SMS over IMS** from app 0.1.0.39, **Wi-Fi calling** from 0.1.0.41).

| File | What it does |
| :--- | :--- |
| `force-ims-voice` | Tells the phone voice over LTE is available while VoLTE is connected (see above). Shipped on. |
| `ims-without-data` | Keeps VoLTE working with Mobile Data switched off. Shipped on. |
| `data-reattach` | Restarts the radio when mobile data stops and doesn't come back by itself. Shipped on. |
| `no-cs-<carrierID>` | Never retries a call over 2G/3G, for networks that have none. |
| `rtcp-bw-<carrierID>` | A call-setup variant some networks may need. |
| `sms-over-ims` | Sends SMS over VoLTE instead of 2G/3G, for networks that have none. Off by default, experimental. |
| `wifi-calling` | Turns on Wi-Fi calling. Only offered when your network has a gateway. Off by default, experimental. |
| `ims-ipv6-<carrierID>` | Connects VoLTE over IPv6 only. |
| `ims-signalling-<carrierID>` | A connection variant some networks may need. Experimental. |
| `sip-udp` | A transport variant for networks that drop large messages over TCP. |

What each switch changes is in [How the VoLTE side works, section 8](docs/volte-internals.md#8-the-settings-app-app_requests-app_status-app_dial-app_debug_report-app_parse-dial_state-dial_format-dial_sip_log).

The app can also replace the mobile DNS servers (carrier, Google, Cloudflare or your own).

## 📖 Technical documentation

Two documents explain how the addon works inside and why each part is built the way it is, with what was tested on which network:

- [How the VoLTE side works](docs/volte-internals.md): startup, carrier provisioning, the IMS configuration and the `ims_rrm` patches, recovery, the settings app, the code map, building and debugging.
- [How Wi-Fi calling works](docs/wifi-calling-internals.md): the stock ePDG chain, what was broken and how it was fixed, the handover between LTE and Wi-Fi, results per carrier and how to read a debug report.
- [GPS left on after a modem reset](docs/stuck-gps.md): the battery drain it causes, how the addon ends it, and how to reproduce it.
- [Changelog](CHANGELOG.md)

## 🧪 Building and testing

`make test` runs the unit tests on a computer; `make` builds the package with the BB10 NDK. See [How the VoLTE side works, section 10](docs/volte-internals.md#10-build-test-install).

## ⚠️ Disclaimer

This project is provided for research, experimentation, and preservation of BlackBerry 10 devices.

- **Emergency calls over Wi-Fi have not been tested**.
- VoLTE functionality is not guaranteed on all devices or carriers.
- Carrier-side provisioning and network restrictions may prevent calls over LTE or Wi-Fi.
- Installation may modify system files or configuration.
- Incorrect modifications may affect device stability or cellular connectivity.
- Use this addon at your own risk.

Always maintain a backup of important data and a recovery option before modifying system components.

## 🙏 Credits & Acknowledgments

This project would not be possible without the BlackBerry 10 community and its ongoing research into the platform's cellular capabilities.

Special thanks to:

- **Oleksandr** — for **[bb10root/bb10-volte](https://github.com/bb10root/bb10-volte)**, the main source of this project, which it is built on.
- **[Qin Yu (imqinyu)](https://github.com/imqinyu)** — for the core VoLTE research and proof-of-concept work that inspired the project.
- **[Hazematman](https://github.com/Hazematman)** — for the initial findings, research, and technical insights that helped make further investigation possible.
- **The testers** — everyone who installed test builds on their own phones, sent debug reports and tried call after call on their carriers. VoLTE and Wi-Fi calling on this many networks were only possible thanks to them.

### Research references

This project is based on and inspired by the following research:

- [bb10root/bb10-volte — Oleksandr](https://github.com/bb10root/bb10-volte) — the main source of this project
- [BB10DeviceVoLTEResearch — Qin Yu](https://github.com/imqinyu/BB10DeviceVoLTEResearch)
- [Hazematman's BlackBerry 10 research](https://github.com/Hazematman)

Please refer to the original research for technical background and attribution.

## 📄 License

This project is licensed under the **GNU General Public License v3.0 (GPL-3.0)**.

You are free to use, study, modify, and redistribute this software under the terms of the license.

See the [LICENSE](LICENSE) file for the full license text.

---
