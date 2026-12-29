# How bb10-volte works, and why

This document explains how the VoLTE addon works on a BlackBerry 10 phone and why each part is built the way it is. It describes version 3.0.0-1, whose code is test build 2.51-126 (2026-12-17). Wi-Fi calling has its own document, [wifi-calling-internals.md](wifi-calling-internals.md), which assumes this one has been read.

Build numbers such as 2.51-95 name the test build that brought a change. Testers are not named: "a tester" is someone who ran a test build on their own phone and network and sent a debug report.

### How sure each claim is

| Label | Meaning |
|---|---|
| **Tested** | Seen working on one of the developer's phones (a Q10 or a Classic with a CoopVoce SIM, 222/53, or a Passport) |
| **Reported** | Seen by a tester on their own phone and network |
| **Traced** | Read from stock binaries by disassembly or strings, not seen at runtime |
| **Inferred** | The most likely explanation, not proven |

Unmarked statements describe what this repo's code does.

### Contents

1. [The problem](#1-the-problem)
2. [The pieces on the phone](#2-the-pieces-on-the-phone)
3. [Startup, in order](#3-startup-in-order)
4. [Carrier provisioning](#4-carrier-provisioning)
5. [IMS configuration](#5-ims-configuration-ims_dca-ims_service) and the [`ims_rrm` patches](#ims_rrm-patches)
6. [Making the stack actually work](#6-making-the-stack-actually-work)
7. [Staying up](#7-staying-up-daemon_monitor-ims_registration-ims_watchdog-radio_power-data_reattach-data_dns)
8. [The settings app](#8-the-settings-app-app_requests-app_status-app_dial-app_debug_report-app_parse-dial_state-dial_format-dial_sip_log)
9. [Code map](#9-code-map)
10. [Build, test, install](#10-build-test-install)
11. [Known limits](#11-known-limits)
12. [Document history](#12-document-history)

## 1. The problem

BlackBerry 10 ships a complete stack for VoLTE (Voice over LTE), but it only turns on for carriers BlackBerry configured years ago. Most SIMs today get no VoLTE, and as 2G and 3G shut down, those phones lose voice entirely.

Five things stand in the way, and the addon deals with each:

| Obstacle | Fix |
|---|---|
| The carrier list is from 2017 and misses many networks | Build a newer list from Android's data |
| Carrier configs have no IMS service, and their APNs are about 10 years old | Build a profile for the SIM on the phone |
| The IMS stack is off, or configured wrongly | Write its config, then start it as root |
| Stock processes lack privileges or expect things networks don't do | Add routes, load crypto, set the voice bit |
| The stack doesn't recover well from network changes | Supervise it and reconnect |

The addon modifies no system file. `/base` and `/radio` are read-only rcfs images, so everything it does is config in `/var`, PPS writes, or path manager links, and links disappear on reboot. The one patched system file, `ims_rrm`, is a copy in the addon's `init/ims_rrm`, and a path manager link points `/radio/bin/ims_rrm` at it. The addon's own files are the only thing it adds permanently, which is what makes it reversible.

### IMS and the VoLTE call path

**IMS** (IP Multimedia Subsystem) is the operator's architecture for services such as voice, video and messaging over Internet Protocol (IP). For a phone call, IMS registers the subscriber, routes the call and tells the phone when an incoming call arrives. VoLTE reaches IMS over the LTE radio network. In [Wi-Fi calling](wifi-calling-internals.md#the-gateway-and-the-tunnel), the phone reaches IMS through a tunnel to the operator's ePDG (Evolved Packet Data Gateway). The phone can have LTE data service, or even an open Wi-Fi tunnel, while it is still waiting for its IMS registration. [3GPP TS 23.228, IMS architecture](https://www.etsi.org/deliver/etsi_TS/123200_123299/123228/15.03.00_60/ts_123228v150300p.pdf)

On LTE, BB10 first opens the IMS data connection (usually using the `ims` APN, see section 4). The network can give it the address of a **P-CSCF** (Proxy Call Session Control Function), the first SIP server the phone talks to in IMS. `ims_rrm` sends a **SIP** (Session Initiation Protocol) `REGISTER` through that proxy so the network can authenticate the subscriber and learn where to deliver incoming requests. On the IPsec registration path, the first `401 Unauthorized` is the expected authentication challenge. The authenticated `REGISTER` gets `200 OK` when accepted, and the phone renews it before it expires. [RFC 3261, SIP](https://www.rfc-editor.org/rfc/rfc3261.html), [3GPP TS 33.203, IMS access security](https://www.etsi.org/deliver/etsi_ts/133200_133299/133203/18.00.00_60/ts_133203v180000p.pdf)

SIP controls the call. `INVITE` starts it, `180 Ringing` reports ringing and `BYE` ends it. SIP messages can carry **SDP** (Session Description Protocol), which describes the offered audio codecs and the addresses and ports for media. **RTP** (Real-time Transport Protocol) then carries the encoded voice packets. BB10's AMR and AMR-WB (Adaptive Multi-Rate and Adaptive Multi-Rate Wideband) are voice codecs. A mode-set lists the codec's allowed bit-rate modes. This is how a call can ring and connect in the SIP log while its audio still fails. [RFC 3261, SIP](https://www.rfc-editor.org/rfc/rfc3261.html), [RFC 8866, SDP](https://www.rfc-editor.org/rfc/rfc8866.html), [RFC 3550, RTP](https://www.rfc-editor.org/rfc/rfc3550.html), [GSMA IR.92, IMS voice and SMS profile](https://www.gsma.com/newsroom/all-documents/ir-92-ims-profile-for-voice-and-sms-v-13-0/)

## 2. The pieces on the phone

```
                    android.googlesource.com
                              | HTTPS, about monthly
                              v
 +----------------- ims_manager (root) ------------------+
 |  carrier list + APN table + VoLTE profile (in data/)  |
 |  DCA config, routes, voice bit, reconnect, indicator  |
 +---+--------------+-------------+-------------+--------+
     | pathmgr link | PPS         | spawns      | mount
     v              v             v             v
 /base/etc/     carriermanager/  ims_rrm      io-pkt +
 carrier/...    status_private   (IMS/SIP)    swcrypto
     |              |               ^
     v              v               |
 carrier_mgr ---> cellular-control -+-- cellular-services
```

Stock programs involved:

- **`carrier_mgr`** (uid 105): matches the SIM against `carrierIds.xml`, then publishes the result to `/pps/services/carriermanager/status_private`.
- **`cellular-control`**: owns radio and data. Its CDS part reads the carrier XML and brings up the APNs.
- **`ims_rrm`** (`/radio/bin`): the IMS client. It does SIP registration, IPsec, call control and media. It takes the carrier from `carrier_mgr` over PPS and never opens `carrierIds.xml` (traced).
- **PPS**: QNX's publish/subscribe filesystem, under `/pps`. Most inter-process state is plain text attributes in these files. As root, the addon can read and append to them.
- **DCA**: applies files from `/var/dca/sources/*` into PPS under `carrier_config`. `dca -s -a /pps` runs it.

One more piece is ours but lives in another repo: the **VoLTE Manager** app ([bb10-volte-manager](https://github.com/zsavajji/bb10-volte-manager)). It has no privileges, and talks to the daemon through a request file and a status file (section 8).

## 3. Startup, in order

`start.sh` runs `on -d -t /dev/null ims_manager -a enable`, with `-r` added after an update. `-t` gives the daemon a new session with pid 1 as its parent and none of the caller's stdio, so it never writes to a pipe nobody reads any more. `main()` in `daemon_main.c` first closes every inherited descriptor above 2: an app's navigator, GPU and screen connections leaked through once, and the system ends whoever holds them when the app exits; `ims_rrm` would inherit them too. For `enable` it then respawns as its own app if needed (see section 10), and `daemon_startup_run()` in `daemon_startup.c` does the following:

1. **`carrier_publish_link_list()`** links our carrier list if one already exists. This comes first so that any `carrier_mgr` lookup from now on sees the new list.
2. **`daemon_ready_wait()`** loops until the phone is idle, the SIM is ready and detected, and data is on. "Ready" means `uicc_state`, which is JSON (`{"state":"READY","add_info":0,"presence":"YES"}`), holds `"state":"READY"`; up to 2.51-40 any `READY` in it counted, `NOT_READY` included. A SIM status that can't be parsed leaves the stored MCC, MNC and GID1 as they were. With the `ims-without-data` switch on, which is the default, the data switch isn't checked (section 7). While it waits for data, it already answers the settings app. It also stops an `ims_rrm` that is still registered from before the start (since 3.1.1-3), as the monitor does when data goes off: no monitor runs yet, so nothing would look after it. In every such wait, a switch flipped in the app starts the daemon over at once. Boot is why it loops rather than fails: nobody is around to retry. Three steps follow:
   - **Wait for `carrier_mgr`.** When the SIM turns ready, `carrier_mgr` rebrands for it: it uninstalls the DCA and modem config, then installs the carrier's bars. On one phone IMS registered and lost it 56 s later when that uninstall ran (reported). So the daemon waits 5 s, then for as long as the newer of `carrier_mgr`'s two slog markers says a rebrand is running, up to 180 s. It logs `WAITING_FOR_CARRIER_MGR`, then `CARRIER_MGR_DONE` or `CARRIER_MGR_WAIT_TIMEOUT`.
   - **Apply the profile if access is still unavailable.** A wrong XML can keep LTE down, so the fix runs before waiting for LTE. When Wi-Fi calling can already start, the profile is applied after the rove manager attaches.
   - **Wait for access.** LTE is sufficient. With Wi-Fi calling enabled, Wi-Fi as the default interface and a known ePDG gateway are sufficient too. The daemon can look up the gateway over Wi-Fi. See [Wi-Fi calling startup](wifi-calling-internals.md#31-deciding-whether-wi-fi-calling-is-on-wifi_calling-wifi_epdg_gateway).
3. **`carrier_publish_refresh_list(0)`** downloads the Android lists if ours is missing, over 30 days old, or if `data/carrier-list.gen` differs from `CARRIER_LIST_GEN` in `carrier_list.h`. That constant is bumped when the list code would write different output from the same download (2.24 did), and an install from before the stamp has none, so it downloads once.
4. **`ims_service_enable_crypto_provider()`** loads the software crypto provider into `io-pkt`.
   Then **`app_requests_init()`** loads the dial format and the switches for this carrier (section 8). If VoLTE is off, by the user's choice or because the network refused every dial format, the daemon writes the config and the profile, stops `ims_rrm`, starts only the monitor thread and stays resident, so the app can turn VoLTE back on.
5. **Already connected?** If IMS and incoming are both up and `-r` wasn't given, it just re-applies the profile (which still forces the reload in 4.5, so the registration drops briefly), starts the monitors and stays resident.
6. Otherwise it **applies the full configuration**: DCA files, optional imsconfig edit, `dca -s -a /pps`, profile, and `voice_domain_preference_EUTRAN_override::5`.
7. **Restarts `ims_rrm`** and starts the indicator thread.
8. **`ims_registration_wait()`** waits up to 60 s, adding routes as `ims_rrm` reports them. It logs `CONNECTED` or `NOT_CONNECTED`, starts the monitor thread either way, and stays resident.

**Restart in place.** A new SIM, a carrier list that was just downloaded, and some settings-app requests need this whole path again. The monitor sets `g_restart_requested` and sends the process `SIGHUP`; the main thread stops the workers and runs `execv` on itself with `-a enable -r`. The pid stays the same. It logs `RESTARTING`.

`PROVISIONING_FAILED` and `INCOMING_NOT_READY` both appear on this phone and are harmless. `/var/ims/carrier` is empty here, so there's no imsconfig file to edit, and without one the incoming flag never goes ready. Incoming calls work regardless (tested). This is also why the health check ignores that flag: acting on it would only drop a working registration.

## 4. Carrier provisioning

This is the newest subsystem. It has four steps: build the list, look up the SIM, build the profile, serve it.

An **APN** (Access Point Name) identifies the data network the phone is asking the carrier to connect it to. An LTE **PDN connection** is the resulting IP connection to that Packet Data Network. A **bearer** carries packets for the connection with a particular quality-of-service treatment. One PDN connection has a default bearer and can have additional dedicated bearers. The internet and IMS APNs can give the phone separate IP connections, so working web browsing tells you little about the IMS APN. During setup, **PCO** (Protocol Configuration Options) lets the phone request details such as P-CSCF addresses. An IMS bearer can be up while that address list is still empty. [3GPP TS 23.401, LTE packet core](https://www.etsi.org/deliver/etsi_ts/123400_123499/123401/15.10.00_60/ts_123401v151000p.pdf), [3GPP TS 24.301, LTE signalling](https://www.etsi.org/deliver/etsi_ts/124300_124399/124301/18.07.00_60/ts_124301v180700p.pdf)

### 4.1 Building the list (`carrier_list_fetch`, `carrier_list_rows`, `carrier_list_apns`, `carrier_list`)

`carrier_list_fetch` downloads `carrier_list.textpb` and `apns-full-conf.xml` from gitiles with `?format=TEXT` (base64), using the OS `libcurl` and OpenSSL 1.0.2g.

- **TLS:** the peer stays verified against `/etc/openssl/certs`, because this data decides the phone's APN and is read as root. libcurl 7.24 can't request TLS 1.2 by name, but OpenSSL negotiates it by default (tested).
- **Trust expiry:** the chain ends at the OS's GlobalSign root, through a cross-signed GTS root. That root expires in 2028, and the fix then is to ship a CA file in `data/`.

`carrier_list_generate` then writes two files atomically (temp plus rename):

- **`carrierIds.xml`**: the stock file byte for byte, then new rows before `</rows>`. Keeping stock bytes means no stock carrier can regress, and multi-valued fields we don't understand survive.
- **`carrier-apns.tsv`**: `key, name, apn, user, password, mms_apn, mms_user, mms_password, protocol`. The key is the carrier ID for a new carrier, and `id:mcc:mnc:gid` for each row of a stock carrier (4.2); a table from before 2.51-2 has only plain IDs, which still apply until it is regenerated (`CARRIER_LIST_GEN` 2 forces that). `protocol` is Android's IP type for the internet APN, and comes last so a table written before it existed still parses. An `apn` or `mms_apn` field can be a comma-separated list (see 4.2); APN names can't contain a comma.

The stock list has to be read before the link hides it, so `carrier_list_save_stock` copies it to `carrierIds.stock.xml` whenever it isn't linked yet.

An install can empty `data/` while our path manager link from the system `carrierIds.xml` to `data/carrierIds.xml` stays until a reboot. Through the dead link the SIM was found in no list (`CARRIER_XML_NOT_FOUND`), no profile was built, and every list download failed, because the stock copy it needs was skipped while the path still looked linked (Spark NZ, twice, for hours each). Since 2.51-81 `carrier_publish_link_list()` removes our link at start when its target is gone (`CARRIER_DB_DEAD_LINK_REMOVED`), which shows the stock list again (seen working on that phone).

Rules for adding rows, each from a real failure:

| Rule | Why |
|---|---|
| New IDs are `30000 + AOSP canonical_id` | Stable across refreshes, and clear of stock IDs (max 20040) |
| Only attributes with nothing but `mccmnc_tuple` and `gid1` become rows | One also limited by SPN or IMSI describes a virtual operator. A plain row for it would capture every SIM on the host network |
| No new GID row on a network the stock list covers | A GID row outranks the network row, and the new ID has no stock config. EE SIMs would have lost their working config |
| Fewer than 100 new rows aborts, keeping the old files | It means the upstream format changed or the download was bad |

### 4.2 Choosing APNs (`carrier_list_apns`)

Android's APN wins over stock, by design: stock APNs are about 10 years old, and many are old BlackBerry-service names like `blackberry.net`. A blind swap would break things, though, so these filters apply:

- **IPv6-only entries are skipped.** Most stock configs are IPv4 only, so the phone would get no data.
- **Entries not allowed on LTE are skipped**, using `network_type_bitmask` (LTE is type 13).
- **The literal APN `default` is skipped.** It's a placeholder.
- **Malformed values are rejected.** Downloaded text ends up in a file the data service reads.

New carriers use entries tagged with their `carrier_id`, or else non-MVNO entries on their network.

Stock carriers get one answer per stock row (network code plus GID), and the profile takes the row of the SIM in the phone, by the same rule as the carrier lookup (4.3): its network, and the longest GID that starts the SIM's, else the plain network row of the same carrier ID. A row Android has nothing for keeps stock.

- A GID row takes only an exact Android GID match.
- A carrier whose own tagged APN is unusable stays on stock, and never borrows another APN on its network. T-Mobile US is the example: its APN is IPv6-only, and it was being handed a Verizon APN before this rule.
- Until 2.51-1 the answer was one per carrier ID: rows that disagreed, or answers from half of a carrier's rows or fewer, kept the whole carrier on stock, because old network codes can belong to someone else by now (Docomo Pacific and nTelos). That kept Bell (9 stock rows, Android answers on 3) on `blackberry.net` for a SIM on 302/610, where Android says `pda.bell.ca` (a tester, 2026-12-05). Per SIM the worry goes away: a SIM carrying a reassigned code belongs to the code's current operator, whose APN it then gets (T-Mobile's old 310/580 gets `VZWINTERNET`).

**One APN per plan.** Android lists several APNs for some carriers, one per plan, and the network rejects the ones a SIM isn't on. Mobily (carrier 101) has "Mobily WEB" `web1` and "Mobily WEB 2" `web2`. We took the first, stock `101.xml` has `web2`, and a tester's Q5 got `web1` rejected with `0x6001b` (read as #27, unknown APN) on LTE and fell to 3G (tested, 2.20). So the table field lists Android's pick, then the carrier's other usable APNs (`web1,web2`). When the profile is built, a stock APN that is one of the others stays, with its login, since it is BlackBerry's choice among the same plans. Otherwise the pick replaces it, and a stock APN equal to the pick takes Android's spelling and login. This changes 15 of 571 profiles: 101 becomes `web2`, 402 becomes `airtelgprs.com`, and 182 is unchanged. On the tester's phone internet came up on `web2` with 2.24 (tested).

With Android's data as of 2026-11-05, across 563 stock GSM IDs: 93 changed, 197 were already the same, 5 had no stock APN, and 268 stayed on stock. With the per-row rule and Android's data as of 2026-12-05, 382 stock IDs have at least one row answer; 83 of them kept stock under the old rule and now get Android's APN for the SIM's row, among them Bell (`pda.bell.ca`), AT&T (`nxtgenphone`, now IPv4v6 in Android, replacing stock `phone`; Cricket's 310/150 gets `endo`), O2 DE, Vodafone DE/UK/NL, Tele2 SE, Videotron, Freedom, Eastlink, C Spire and most Claro countries. T-Mobile US's own 310/260 still stays on stock (IPv6-only).

### 4.3 Looking up the SIM (`carrier_lookup`)

**MCC** (Mobile Country Code) and **MNC** (Mobile Network Code) together identify the SIM's home network. **GID1** (Group Identifier Level 1) can distinguish groups of SIMs on that network, for example a virtual operator using the same network code. The resulting BlackBerry carrier ID is a local profile number. **IMSI** (International Mobile Subscriber Identity) identifies the subscription, and **ICCID** (Integrated Circuit Card Identifier) identifies the SIM card or profile itself. [3GPP TS 23.003, identifiers](https://www.etsi.org/deliver/etsi_ts/123000_123099/123003/19.05.00_60/ts_123003v190500p.pdf), [3GPP TS 31.102, USIM files](https://www.etsi.org/deliver/etsi_ts/131100_131199/131102/16.14.00_60/ts_131102v161400p.pdf)

`carrier_lookup_id` streams the XML with SAX, using the same logic as `carrier_mgr`: the longest `efgid` that prefixes the SIM's GID1 wins, otherwise the network's row with no `efgid`. MNC is compared numerically, because the file pads it (`053`) and the SIM doesn't (`53`). Rows limited by `imsirange` or `iccidprefix` are skipped, since the daemon doesn't check those.

The older first-match lookup ignored the GID, which sent Vodafone Italy SIMs to BT Italy and Wind Italy SIMs to Wind Canada.

### 4.4 Building the profile (`carrier_profile`)

A **carrier profile** is the XML that `cellular-control` reads to decide which data connections to open. Each `ServiceConfiguration` has a name BB10 uses internally, such as `internet`, `mms` or `ims`. Its APN is the value the phone requests from the operator. A service named `ims` can therefore request a carrier-specific APN such as `vzwims`.

#### Picking the starting XML

After identifying the SIM's carrier, `ims_manager` uses `find_carrier_xml` to look for a hand-written `data/carrier-<id>-volte.xml`. If it finds one, that file supplies the service definitions. Otherwise `carrier_profile_build` reads the carrier's BlackBerry `<id>.xml`, or the generic `0.xml` when the carrier has no file, and writes `data/carrier-auto-<id>-volte.xml`. Section 4.5 explains how the daemon makes `cellular-control` load the result.

#### Setting up internet, MMS and IMS

- **Internet and MMS.** The builder takes the SIM's internet and MMS APNs from `carrier-apns.tsv` using the rules in sections 4.2 and 4.3. When it changes an APN, it drops the old login and HTTP proxy and applies any login supplied for the new APN. If the replacement internet APN has a different name and Android lists it as `IPV4V6`, BB10 requests both IPv4 and IPv6. Telekom DE's `internet.v6.telekom` refused an IPv4-only request with `0x60020` (reported). A kept or same-named APN retains the stock IP type. The builder adds an `mms` service when the table supplies an MMS APN and the profile has no such service. It sets `AppModifiable=true` on `internet` so Settings can save APN edits (see 4.6). With the generic `0.xml` and no APN from Android, the internet APN stays blank for the user to fill in.
- **IMS.** `ensure_ims_service` keeps a stock `ims` service if it contains `IMSConfiguration`. Many stock profiles use the name `ims` for a plain data service. If the service is missing or lacks that block, the builder uses the template from the working CoopVoce profile. The template requests the P-CSCF address through PCO with `RequestPCSCFViaPCO`, so `ims_rrm` can find the SIP proxy and register once the connection opens. The template defaults to the APN `ims` and carries over any non-empty APN from the old IMS service. In the original CoopVoce test, the generated profile matched the working hand-written one apart from the name and description. That test predates the configurable data gate below.

#### Choosing the LTE attach service

**LTE attach** is how the phone joins the LTE network. In these profiles, `LTEAttachService` marks the service used for the initial data connection during attach. A blank APN on that service lets the network select the subscription's default APN. [3GPP TS 23.401, initial attach procedure](https://www.etsi.org/deliver/etsi_ts/123400_123499/123401/15.10.00_60/ts_123401v151000p.pdf)

| What the starting profile says | What the builder does |
|---|---|
| An `ims` service that needs replacing holds `LTEAttachService`, as in the stock Vodafone Italy profile | `ensure_ims_service` gives the attach role to `internet`, so the rewrite still has a service for the initial LTE connection |
| `lte_admin` holds `LTEAttachService` and has its own APN | Keeps that attach setup |
| `lte_admin` holds `LTEAttachService` and has a blank APN, as in the stock Telekom DE profile | `attach_on_ims` makes `lte_admin` an alias for `ims`. The real `ims` service gets `LTEAttachService` and `AlwaysOn=true`, and its `Connectivity` gate is removed so switching off mobile data leaves the attach connection up |

Telekom DE shows why the last case matters. Its network picked the `ims` APN during attach. When the phone later brought up the IMS service, it shared the existing connection, which had been opened without requesting a P-CSCF. The phone had an IMS data connection but stayed at `Locating P-CSCF` and never sent a SIP `REGISTER`. Build 2.30 tried using `internet` for attach and lost service (reported). Giving the attach role to the configured `ims` service allowed it to request the P-CSCF during attach. The phone then registered (reported). Call results are in section 11.

#### Applying the switches and saving

**IMS signalling** uses SIP messages to register the phone and set up or end calls.

| Switch | Effect on the profile |
|---|---|
| `ims-ipv6-<id>` | Requests IPv6 only for the generated `ims` service |
| `ims-signalling-<id>` | Ensures the generated profile's LTE `IMSConfiguration` includes `RequestSignallingBearerViaPCO`. [3GPP TS 23.228, Annex E](https://www.etsi.org/deliver/etsi_TS/123200_123299/123228/15.03.00_60/ts_123228v150300p.pdf#page=214) |
| `ims-without-data` | Sets the existing `ims` connectivity rule for `NotRoaming` to `Allow` when enabled, so the Mobile Data setting can be off. When disabled, the rule is `AllowIfDataServicesEnabledOrVoLTECallActive`. The publish step applies this rule to hand-written profiles too. The attach-on-IMS case above has no `Connectivity` gate to edit |

With `ims-signalling` **off**, BB10's default LTE template still tells it to ask for the P-CSCF (SIP proxy) address. If the carrier supplies one, the phone can attempt IMS registration. With the switch **on**, BB10 also asks the carrier to treat the connection as an IMS signalling bearer. The carrier decides how to handle that request.

The two per-carrier switches were added for TBayTel (carrier 778), where the `ims` APN often opened an internet-type bearer with no P-CSCF. That leaves the phone with an IP connection but no proxy to send its registration to. The problem persisted with both changes (section 11).

The builder rewrites the output only when the XML bytes change, because `cellular-control` uses the timestamp as part of its configuration signature. Before publishing either kind of profile, `ims_manager` also applies the ePDG settings for the Wi-Fi calling switch. Details are in [the Wi-Fi calling guide](wifi-calling-internals.md#41-the-carrier-profile-carrier_profile-carrier_publish).

### 4.5 Serving the profile (`carrier_publish`)

This is the least obvious design decision in the project. The first design published the profile through `cdsc_xml` in `cds/cnice/status_persistent`, a real override that `cellular-control` honours. It works, but the override blocks APN edits entirely:

```
ProcessCNICESetAPNMsg -> CNICEUpdateService (0x1584c) -> 0x155d8
   override active: logs "Using an override XML file, updates are not
   supported in this mode" and returns 22 (traced)
```

So the addon now serves the profile as the carrier's normal config. `carrier_publish_apply` does three things:

1. `pathmgr_symlink(<profile>, /base/etc/carrier/config/<id>.xml)` (what `ln -sP` calls), unless already linked. A path manager link, so rcfs stays untouched and a reboot removes it.
2. Writes `true_home_carrier:json:{...}` to `carriermanager/status_private`, unless it already matches.
3. Forces a reload, once per daemon start, for every carrier: sets `cdsc_xml` to the profile, waits up to 15 s for `payment_profile_data_signature` to show that path, clears `cdsc_xml`, then waits up to 15 s for `/etc/carrier/config/<id>.xml`. It logs `CARRIER_RELOADED` or `CARRIER_RELOAD_TIMEOUT`, and startup carries on either way. With Wi-Fi calling on, the first of the two loads shows `data/carrier-reload.xml`, a copy of the profile without the ePDG (since 3.1.1-4; `wifi-calling-internals.md` 3.3, step 5).

**Why always reload?** `cellular-control` reads the config before the link exists and doesn't watch that file. For a carrier in the stock list, `carrier_mgr` has already written the same `true_home_carrier`, so publishing changes nothing and the stock config stays loaded. The symptom is `[ims] is actually alias to logical service [internet]`, no IMS bearer and no REGISTER, on every boot (seen on Globacom, carrier 70, on 2.18). CoopVoce never showed this, because it isn't in the stock list and the published ID really changes.

The reload was tested in steps by hand on Globacom: setting the override loaded the profile, and clearing it kept `ims` as a real service with the signature on `/etc/carrier/config/70.xml`, so the link wins over the stock file and no radio cycle looks necessary (inferred from timing). The daemon's sequence then ran twice on STC, carrier 182, on 2.19, finishing in about 2-3 s with `ims` requested with the P-CSCF flag from our template (tested). Not yet run: 2.19 or later on the Q10 or a Passport.

**The radio is off during the reload (since 2.51-100).**

- *The fault.* A reload with the internet or `ims` bearer open leaves that bearer behind: `cellular-control` sends `qct_rrm` the deconfigure before the deactivate, `qct_rrm` ignores it, and the bearer number stays taken by an object nobody owns (traced). About two of the 16 numbers died per reload.
- *The symptom.* A call whose voice bearer later got such a number never had QCI 1 and ended with 580 after 8 s, without ringing at the other end (seen on Viettel, Beeline and Vodafone IT, the last on the test Passport).
- *The fix.* With the radio off, every bearer is closed first, and leftovers of earlier reloads go too: three restarts and a boot on the Passport left none behind (tested). The reload logs `CARRIER_RELOAD: radio off meanwhile`, waits 2 s, reloads, waits 3 s and turns the radio on. It is skipped during a call and in airplane mode.
- *The cost.* About 10 s of radio at each start, Wi-Fi calling included since 2.51-105 (four of four starts registered again on the Passport).

Airplane mode on and off clears dead numbers on any build (inferred: it turns the radio off too). Whether the Viettel and Beeline 580s have stopped has not been reported.

The cost is a brief bearer rebuild at each daemon start, which also drops a working registration if IMS was already up. Daemon starts are rare, and startup waits for the phone to be idle, so it doesn't cut a call. Checking for a matching value instead is what caused this bug, so there's deliberately no such check.

**Why publish instead of asking `carrier_mgr` to look again?** Timing. `carrier_mgr` looks up the SIM within seconds of the SIM being ready, around 30 s into boot, and root isn't available until much later. In the reboot test the lookup returned `-1` at 19:40:44, and the daemon published `32452` at 19:42:47 (tested). Nothing makes `carrier_mgr` look again short of `refreshBranding`, which sits close to code that uninstalls carrier apps, though that path wasn't traced fully. So the daemon writes what the lookup would have written, copying `npc` from the current value. `cellular-control` reads `id` and `preloadedConfigFile` from this attribute, and reloaded when it changed: its signature then showed `carrierid:32452` and the linked path (tested). If `carrier_mgr` does look again, the links lead it to the same answer.

**Fallbacks.** If linking or publishing fails, it logs `CARRIER_LINK_FAILED` and uses `cdsc_xml`, since VoLTE matters more than an editable APN. A SIM with no carrier ID has no `<id>.xml` to link, so an optional `carrier-default-volte.xml` goes through `cdsc_xml` too.

### 4.6 Saving an APN

With no override, Settings saves work: `datacfg_ts_32452` recorded the save and the phone used the new APN (tested). Where the value is stored isn't established, since `overlay_dat` stayed empty.

A wrong APN drops the phone to 2G, because the `internet` APN is also the LTE attach APN. After correcting it, LTE didn't return by itself until selected by hand, and IMS then recovered through the normal path in about 190 s (tested). The modem's post-reject backoff, typically around 12 minutes, is the likely reason (inferred).

## 5. IMS configuration (`ims_dca`, `ims_service`)

**IR.92** is the GSMA profile that specifies the IMS features a phone and LTE network need for interoperable voice and SMS. **QCI** (QoS Class Identifier) identifies a bearer's quality-of-service treatment. QCI 1 is used for conversational voice, and QCI 5 for IMS signalling. [GSMA IR.92](https://www.gsma.com/newsroom/all-documents/ir-92-ims-profile-for-voice-and-sms-v-13-0/), [3GPP TS 23.203, QCI table](https://www.etsi.org/deliver/etsi_ts/123200_123299/123203/15.05.00_60/ts_123203v150500p.pdf#page=53)

**SIP preconditions** let the two sides agree on what must be ready before a call proceeds. For VoLTE, that can mean waiting for the dedicated LTE voice bearer that carries RTP audio. The SDP lines `a=des:qos` and `a=curr:qos` show what's required and what's ready. A SIP `UPDATE` can report that the bearer is ready. If a mandatory condition stays unmet, the call can fail with `580 Precondition Failure` before the other phone rings, even though IMS registration succeeded. [RFC 3312, SIP preconditions](https://www.rfc-editor.org/rfc/rfc3312.html)

`ims_dca_write` writes these, and most were found the hard way:

| Setting | Why |
|---|---|
| `amr_modeset_list::0,2,4,7`, `amrwb_modeset_list::0,1,2` | Set the speech modes BB10 offers in SDP. Answering a network offer of `0,2,4,7` with stock `7` left the far side hearing nothing, and the call died at about 30 s (tested). In stock `ims_rrm`, `AMR[WB].CopyRemoteModeSet` stays off because `onMobileTechnologyChanged` renames `3GPP` to `Vodafone` before the `3GPP` rule can enable it. `ims_patch.c` sets the default to 1 (0x24c6d8, 0x24c700) so answers carry the offered mode-set. Telus had rejected our `0,2,4,7` answer to its `7` offer with 406 and calls worked with the patch (reported) |
| `AudioConfig:json:{"HDvoice":true}` | Turns on AMR-WB. `hdvoice` is set per profile index, and `AudioConfig` is the form that works. On for every network, by design |
| `UDP_max_size:n:1300` | REGISTER is about 1900 bytes, and some routes drop it as fragmented UDP. This moves large messages to TCP. The same failing address registered in under 2 s afterwards (tested). An empty `data/sip-udp` file sets 10000 instead, keeping everything on UDP, and logs `[BBE] SIP_TRANSPORT: UDP`. It's a manual switch for Mobily, where no request from the network has been seen arriving over TCP, while a 1168-byte NOTIFY arrived over UDP. Untested on a phone. The key is always written, because one left out may keep its old value in PPS |
| `UsePreconditions:b:true` | Makes BB10 negotiate preconditions on outgoing calls. With it off, BB10 can still handle preconditions requested on an incoming call. Viettel (Vietnam) rejected some outgoing calls with `421 Extension Required` and `Require: precondition`. With the setting on, BB10 sent a precondition `UPDATE` and the same number connected (tested, one call). Enabled in the default and shipped carrier profiles |
| `voice_domain_preference_EUTRAN:n:3` | Prefers IMS voice over LTE, with circuit-switched voice as the secondary option. The four values are listed below. Also written to the `ims_defaults`, `omadm` and `test` sources, because DCA only picked the value up from those |
| `sms_over_ip_indication:b:true` or `false` | Same object as the line above. `ims_rrm` sends an SMS over IMS only when it is true: otherwise its SMS domain is CS (`ImsApiSms.cpp process … domain 1`), it refuses the send and the SMS goes out over the CS network (SGs), which a network with no 2G or 3G core doesn't have. Stock sets it for AT&T and Verizon. True with the `sms-over-ims` switch, off by default. Incoming SMS over IMS works without it (Telus). Not tested on a phone; what `qct_rrm` writes to the modem for it is not known |
| `fdd_fgi_feature_support:json:{"default":true}` | Same object. On for every carrier from 3.1.2 through the shipped `data/default-fgi-all`; `default-fgi-<id>` does the same for one carrier. Stock config for some carriers replaces the LTE feature group bits the phone reports, and there bits 3 and 7, needed for the unacknowledged radio mode voice bearers use, are off. With no `R8`, `R9` or `R10` in the key, `qct_rrm` writes its own default for the phone model to the modem, with both bits on. It has no default for some models (`getFddFgiDefault: unsupported hwid` in the log, seen on a Passport with `0x8f002c0a`) and writes nothing there, so from 3.1.3 the addon gives 12 of those models the stock values for the same hardware as explicit `R8`, `R9` and `R10`. On that Passport, LTE calls on Free Mobile France then got a voice bearer instead of 503 (tested, outgoing calls); the other 11 models are untested. LTE calls that got 503 then got a voice bearer on T-Mobile Poland, Orange Poland and Telekom Germany (tested), but only after a phone restart. If the carrier's config doesn't set this key, removing the addon probably leaves the default bits in the modem (traced). `dca` reads the `ims` and `test` sources after the carrier's `generic` one |
| `Mobility_Management_IMS_Voice_Termination:n:1`, `IMS_profilesV2`, `PCSCF_discoveryV2:["PCO"]`, `IMS_always_on` | Standard IR.92 profile with P-CSCF discovery by PCO |
| `SDK_Config::3GPP` | Quirk: `ims_rrm` logs `Unrecognized scheme name '3GPP' replaced with default 'Vodafone'`. It works, so it stays |
| `IntUrlFmt:n:`, `NatUrlFmt:n:` | The dial format. 0 dials `tel:<number>`, 1 dials `sip:<number>@<home domain>;user=phone` (traced, getter at 0x8dff0). EE and Telekom DE answered the IMSI-domain `sip:` form with 503 "(1:223)", and `tel:` works on EE (reported). `dial_state` holds the value (section 8) |
| `Home_network_domain_name::<domain>` | Only in the `sip-learned` dial format: the operator's own domain for the request URI. Stock `ims_rrm` lets the IMSI domain win over it, so this needs the home-domain patch below |
| `SilentRedial:b:true`, `SIP_Timer_CSFB:n:6` | Values from a stock carrier config that ships them. They let `ims_rrm` hand a VoLTE call the network refuses, or doesn't answer within 6 s, back to the phone service to redial over 3G or 2G. Stock `ims_rrm` does it only for a call with no answer at all: `100 Trying` stops the timer, and a refused call just fails. From 2.51-120 a patch keeps the timer running until the call rings when LTE is at one bar (-115 dBm or less), except over Wi-Fi. `SilentRedial_ErrorCodes` is read by `ims_rrm` and never used. With the `no-cs-<id>` switch they are written as `false` and `0`: on a network with no 2G or 3G the redial takes the phone off LTE, drops the registration, and the call fails anyway (TBayTel, reported) |
| `SIP_Timer_TF:n:32000` | How long an unanswered REGISTER waits. Unset, `ims_rrm` waits 64 × T1 = 128 s, so one lost REGISTER left the phone without IMS for two minutes before its own retry. 32 s is the RFC 3261 value and what the stock US carriers set |
| `SIP_instance::none` | Only with the `no-sip-instance-<id>` switch (2.51-126). The Contact then has no `+sip.instance` with the IMEI. The values are case-sensitive tokens: `IMEI`, `IMEISV` and `UUID` all keep the IMEI, because the engine only checks for a non-zero mode; only `none` (mode 0) leaves it out, and unknown values keep the default (traced). On the Classic (CoopVoce), `none` registered without the parameter, and a carrier reload rebuilds the object without a key our config no longer writes (tested). Made for Telekom DE, where it changed nothing (section 11); no carrier ships it |

**AMR mode numbers** identify speech encoding rates. The SDP `mode-set` lists the allowed rates for that codec, and the encoder can change modes during a call within the negotiated set. The bitrates below are for the encoded speech alone. The connection also carries RTP and other packet headers. [RFC 4867, AMR/AMR-WB and SDP negotiation](https://www.rfc-editor.org/rfc/rfc4867.html), [3GPP TS 26.201, AMR-WB mode table](https://www.etsi.org/deliver/etsi_ts/126200_126299/126201/18.00.00_60/ts_126201v180000p.pdf#page=8)

| Default setting | Mode number → speech bitrate in kbit/s |
|---|---|
| AMR narrowband `0,2,4,7` | `0` → 4.75, `2` → 5.90, `4` → 7.40, `7` → 12.20 |
| AMR-WB wideband `0,1,2` | `0` → 6.60, `1` → 8.85, `2` → 12.65 |

A carrier can replace the whole `@ir92` object with a `data/ir92-<id>` file, which must start with `@ir92`. Two ship. `ir92-149` offers only AMR mode `7` and AMR-WB mode `2`. `ir92-235` (Telekom DE) uses `none` to omit the SDP `mode-set` parameter, as stock carriers do.

Write booleans as `key:b:true`. `ims_rrm` parses them with `parsePpsBool`, which only accepts the string `true`, so `UsePreconditions:n:1` was read as 0 with no error. It logs `bb.cfgir92:237 UsePreconditions= <n>` with the value it kept.

**LTE voice domain preference** tells BB10 which kind of voice service to prefer while on LTE. CS means legacy circuit-switched voice on 2G or 3G, and IMS PS means packet-switched IMS voice over LTE. The DCA value follows the one-based 3GPP management setting. BB10's `qct_rrm` checks for `1` through `4` and translates the value before writing the modem's persistent setting (traced). [3GPP TS 24.167, section 5.27](https://www.etsi.org/deliver/etsi_ts/124100_124199/124167/13.01.00_60/ts_124167v130100p.pdf#page=16), [QMI voice domain preference values](https://distributions.freedesktop.org/software/libqmi/libqmi-glib/latest/enum.NasVoiceDomainPreference.html)

| DCA value | Voice preference | Modem value |
|---|---|---|
| `1` | CS voice only | `0` |
| `2` | CS voice preferred, IMS voice secondary | `2` |
| `3` | IMS voice preferred, CS voice secondary | `3` |
| `4` | IMS voice only over LTE | `1` |

Not established: what `voice_domain_preference_EUTRAN_override::5` in `escreens/config` does exactly.

`ims_service_start` launches `/radio/bin/ims_rrm -U 453:...` through `on -d` with its output sent to `ims-start.log`, which the route code reads. `ims_service_stop` waits up to 15 s and escalates. It must reap the child, since `kill(pid, 0)` succeeds on a zombie, and that once added 17 s to every stop.

A spawned child inherits the calling thread's signal mask, and the worker threads block `SIGTERM`, `SIGINT` and `SIGHUP`. Up to 2.43, every `ims_rrm` started from the monitor thread ran with `SIGTERM` blocked, so each stop waited out the 15 s and ended in `SIGKILL`. `ims_service_start` and `run_cmd_spawn` now clear those signals from the child's mask (2.45).

### ims_rrm patches

`ims_patch.c` holds the patch table: about 160 sites of 1 to 16 bytes, each with its stock and patched bytes. Most of the newer ones hold small helper functions in the tail of a log string that is cut short, or in a function nobody calls any more. `ims_rrm` is exactly 4787852 bytes on the one rooted OS build, and the offsets are file offsets in it. All of it is traced, and the newer helpers were run in an ARM emulator (unicorn) against the stock code around them before they went on a phone. The table in `ims_patch.c` has a comment per fix. The Wi-Fi calling sites (`PATCH_WIFI`) are in [wifi-calling-internals.md section 4.7](wifi-calling-internals.md#47-the-ims_rrm-wi-fi-patches-patch_wifi-in-ims_patchc); the table below has the rest. A few patches carry a letter (patch Z, AA, AB here; K to X in the Wi-Fi document): a short name both documents use to refer to them.

| Sites | What it changes | Why | When |
|---|---|---|---|
| 0x2086ae | The SDP parser skips an `e=` line it can't parse | Telus sends `e=imsstirshaken@telus.com`; stock aborted the answer and hung up | Always |
| 0xd9ffa | Caller ID always uses the user part | Numbers without `+` showed as `user@host` (Viettel national format) | Always |
| 0x24c6d8, 0x24c700 | `CopyRemoteModeSet` default 0 → 1, AMR-WB then AMR | SDP answers carried our mode-set, not the offered one (Telus 406, section 5) | Always |
| 0x111460, 0x1114f2 (helper at 0x111436) | Each thread reads PPS objects into its own buffer: 17 of 32 KB instead of one | All PPS reads shared one buffer, parsed in place without a lock. An IPsec answer read by the SIP thread overwrote the tunnel interface's state while the monitor thread parsed it: `ip_ok` was lost, `ims_rrm` stayed on the old address and did not register over Wi-Fi until a restart (MegaFon, 2 of 4 starts; 3.0.0-30, emulated with the collision) | Always |
| 0x81bb8, 0x81be2 (helpers at 0x81b42, 0x81c2c) | The speaker is closed while the mic opens, and opened again after it if the codec rate is the same | A codec change during ringing (MegaFon to MegaFon: AMR, then an UPDATE with AMR-WB) reopened the mic with the speaker still running at the old rate. `io-audio` never answered, the thread kept the audio lock, and the hangup and the dialer hung until a reboot (Passport). In all reports, 2 of 2 starts in that order failed and 44 of 44 with the mic first did not (3.0.0-29, emulated) | Always |
| 0x1b2576, 0x1b25bc, 0x1b2956, 0x1b299c | An incoming call with preconditions starts with its ignore-RTP flag set | RTP arriving before our 183 was PRACKed opened the speaker during ringing; at answer the voice path stayed dead and the mic thread later blocked hangup (MegaFon, Passport) | Always |
| 0x1a5460 | An incoming call alerts the phone once | A network precondition UPDATE after our 180 alerted again; the phone saw a second call and rejected it with 486 (Beeline) | Always |
| 0x1afb14 | An incoming INVITE without a precondition tag is answered with SDP while ringing (183, then 180) | The stack is configured for it but skipped it without the tag; on Koodo a third of incoming calls were dropped at answer (see [the Koodo report](<../reports/Calls dropped at answer on Koodo - the fix.md>)) | Always |
| 0x236c22, 0x237524 | A reliable 183 or 180, first send and retransmit, goes back on the TCP connection the INVITE came in on | Stock passed an empty transaction, so these opened a new connection to the P-CSCF's client port. Vietnamobile sends its INVITEs down the connection the phone opened and refuses that one: it never heard the phone ring and cancelled after about 10 s. Networks that open their own connection get the same answers as before (3.1.1-4, emulated; one incoming call on Vietnamobile rang and connected with it) | Always |
| 0x1a867a, 0x1a86ae to 0x1a8706, 0x1aa81a, 0x1ab27c | A PRACK that carries an SDP offer before the phone rang is handled like an UPDATE: `handleOffer` answers it and sends the 180 | Over Wi-Fi the 180 waits for the network's second offer, and stock looks for it only in an UPDATE; MTS RU often sends it in the PRACK, and the phone never rang (3.0.0-23; confirmed on a Z30) | Always |
| 0x19dc98, 0x1a7b36 | The marker "this phone already rang" stays set on an incoming call | Stock clears it after an UPDATE with SDP and when early media starts, which is meant for outgoing calls. MegaFon sends SDP again in the PRACK for our 180: the phone was alerted a second time and refused the call as busy (486; 3.0.0-30, 3 of 3) | Always (3.0.0-31, emulated with the message orders of MegaFon, MTS and Beeline) |
| 0x13c9da, 0x13c9ea | Answering an incoming call that already rang reports "answering" (4), not "remote ringing" (7) | The marker the alert patch leaves set is read as "the far side rings"; the dialer got a false REMOTE_RINGING at answer (3.0.0-25, emulated) | Always |
| 0x19f098, 0x19f0a8, 0x19f0b2 | A failed SDP negotiation is ignored when an answer is already in use | Viettel forks a second early dialog answering AMR-NB after our AMR-WB precondition UPDATE; stock hung up with 486 | Always |
| 0x19dc46 | That ignored fork doesn't count as early media | It is the network's ringback, in a codec the session drops; the phone's own tone had been stopped for it | Always |
| 0xd50cc, 0xd5102, 0xd5112 | The phone's ringback tone also starts on a 183 while dialling | Stock only started it on a 180, and Viettel's forked calls send only 183s | Always |
| 0x16f8bc | No BYE to the other early dialogs when one is answered | Viettel's SBC keeps one session per call, so that BYE ended the answered call | Always |
| 0x3da163, 0x64d90, 0xe89b8, 0xeb2c8, 0xeb2d8 | IPsec `des-ede3-cbc` asks the VPN service for `3des`, and its key is CK1‖CK2‖CK1 | Stock asked for `des` (single DES, 8-byte key) and padded keys with zeros; Bell offers only 3DES, so its protected REGISTER never connected (2.51-1, untested) | Always |
| 0x1f9a30 | A REGISTER whose send failed is still recorded, so its timeout leads to the stock retry | Register recorded the transaction only after a good send; the timeout that followed was dropped as "not the latest" and `ims_rrm` stayed unregistered until something restarted it. Seen after a restart that keeps the address: the TCP connect from the fixed port 50000 got "Address already in use" | Always. Tested on the Classic (retry 32 s after the failed send, registered 2 s later) |
| 0x461eb4 (vtable slot), helper at 0x392b90, 0x392b8d | When the network closes the TCP connection of an unprotected REGISTER still waiting for its first answer, its timeout becomes 3 s, then the stock handler runs | The stock handler acts only once registered, so the attempt waited out the 32 s timer. CoopVoce's first P-CSCF closes about one first connection in four, right after accepting it; the second always answers | Always (2.51-95). Tested on the Classic: 2 of 2 closes, registered 5 s after the close instead of 35 |
| 0xd574a to 0xd57c6, 0xd5fd0, helper at 0x392c0c, 0x3d0149 to 0x3d0189 | Weak LTE: `100 Trying` no longer stops the 6 s fallback timer while LTE is at one bar or none (read from `status_cell_public`) and the call is not over Wi-Fi; ringing and answer stop it as before. A call that ends stops the timer too | Stock redials over 2G/3G only when the INVITE gets no answer at all. On weak LTE the 100 comes and the rest stalls: a call at -123 dBm got a 183, hung 20 s and failed. One bar is RSRP -115 dBm or less. A refused call (5xx) stays a plain failure, by design, and no longer drops the registration 6 s later | Always (2.51-120). Emulated, not yet seen on a phone |
| 0x7a6e8 | USSD codes are refused over IMS, so `qct_rrm` sends them over cellular | Stock built the request from a string `qct_rrm` never fills in, so the INVITE had an empty address and timed out after 32 s (Telekom DE). One carrier type (2) already refused; T-Mobile US (3) keeps its own list | Always |
| 0x155924, helper at 0x3d01a8 (patch Z) | A renewal refused with 401 (client registered) forgets the stored challenge and logs in again with a new Call-ID 1 s later, instead of signing out | The retry plan answers 401 with "provisioning", which no phone has here, so `ims_rrm` signed out. Koodo refuses every timed renewal (about every 50 min) that way. A new login that is refused too still signs out | Always (2.51-121). Seen working on Koodo: the retry runs, but Koodo refused it the same way (next row) |
| 0x152f2c to 0x152f41 | The SIP client's RECONNECT timer skips the reconnect when the stack has no transport, and goes on to its own 15 s limit | `ims_rrm` crashed (SIGSEGV at 0x152f46, a null transport; core from Koodo, 2026-12-10). `onTimer(RECONNECT)` is also the last line logged before four crashes on Bouygues (2026-12-28). Stock checks the result of the same call at 0x150136, but not here. The check takes the 2 bytes saved by building the -1 argument from a register that holds 1 | Always (3.1.4). Emulated (`tools/check_ims_sms_reply.py`), not seen on a phone |
| 0x1f9f2e, helper at 0xf8c98 (patch AB) | That retry also gives up the old protected server port, so the new SAs use a new port pair | Koodo's second 401 repeats the first one's nonce: our answer was not taken. Every refused answer went out on the same address with the old server port kept; the one same-address success used a new pair. 3GPP keeps the server port on a renewal (TS 33.203 7.4), so the renewal itself is unchanged; only this retry and nothing else gets a new port | Always (2.51-122). Emulated, not yet on Koodo |
| 0xf8b70, 0xf8c78 to 0xf8ca8, 0x45dd2c, 0x45dd74 (patch AA) | netmon's routing pass runs under netmon's mutex; its `route delete` commands are skipped, and their bytes hold the wrapper | `ims_rrm` crashed on Spark during a move (core: SIGSEGV in `inet_pton` on a freed P-CSCF entry). The caller takes the mutex but first calls a helper that locks and unlocks it again. The mutex is not recursive: on QNX the inner lock fails with `EDEADLK` and the inner unlock really releases it (libc code, and a test program on the Passport). The pass then walked the P-CSCF list unlocked while the rove manager's thread replaced it. `ims_rrm`'s route commands always fail (it is not root), and the daemon redoes the "add" ones | Always (2.51-122). Emulated: the same route commands as stock, each with the lock held. A Koodo run where the pass repeated one `route add` 4000 times in 4 min fits the same fault, not proven |
| 0x359c93 (56 bytes), 0xc3804 | User-Agent: the first line of `data/ims-ua-<id>` if it is usable, else the line of the list `data/ims-ua` for the SIM's MCC+MNC, else its `*` line. Up to 55 printable characters without `%`, written over a Verizon-only log format (a printf format for one carrier type, hence no `%`), with the one literal that loads the User-Agent pointed to it | The list gives every carrier a Samsung User-Agent: the IMS profiles of the Samsung Galaxy S26 per operator, as collected in the MIT-licensed project github.com/4plashy-disprized/pixel-ims-apn-tuner (`res/raw/carrier_db.json`, field `ims_ua`, commit 05b9c49), with the default `SM-S948B-BZL3 Samsung IMS 6.0`. Beeline RU (25099) is reported to admit only listed devices to Wi-Fi calling and to tell them by the User-Agent; its line is instead a tester-reported string, `samsung_SM-F731B_Android14_UP1A.231005.007`, reported to work from a Pixel 4, not yet confirmed on a BlackBerry. Limits: 19 operator templates longer than 55 characters (the Orange group, the three Korean operators, Telstra) are left out, so those networks get the default; MVNO-specific templates are not included; no carrier that works today has been tested with the new User-Agent yet. It is sent on LTE too. Earlier tests on the same sites: TBayTel on the Rogers network (3.0.0-4) with `Rogers Pixel 4 QQ3A.200805.001`, the User-Agent of the Rogers Pixel 4 modem profile (`ims-ua-778`, still shipped), and Telekom DE (3.0.0-2) with `Google - Pixel 4 - QQ3A.200805.001`, which still refused the calls | With `data/ims-ua-<id>` or a matching line (or `*`) in `data/ims-ua`; both `ims-ua` and `ims-ua-778` ship, so always unless `ims-ua` is deleted |
| 0x359cd9 | Nothing: always reverted to stock | Retired test (2.51-105 to 3.0.0-1): User-Agent `BlackBerry-VoLTE RIM-IMS`; it changed nothing on Telekom DE or Vodafone IT | Never |
| 0xb8d0e | P-Access-Network-Info stays in the first, unprotected REGISTER | A test on Vodafone IT; changed nothing | With `data/ims-pani-<id>`; not shipped |
| 0x15625e, 0x1f9ec2 | Nothing: always reverted to stock | Retired tests: a socket rebuild on an address change that also started a second sign-in (2.51-97 to 2.51-100), and `ClearNonceOnNewCallId` (2.51-102) | Never |
| 0x1d9b16, 0x1d9c1c | Non-zero `b=RS`/`b=RR` in the SDP | Every SDP said RTCP off; a test for Telekom DE's 503 | With `data/rtcp-bw-<id>` |
| 0x8d176 | The `@ims` `Home_network_domain_name` replaces the IMSI domain | The `sip-learned` dial format | With that dial format |
| 0x8d218, 0x8d220 | Nothing: always reverted to stock | 2.34 to 2.37 shipped these for the home domain, and they broke CoopVoce's registration | Never |

Reported results: Telus, MegaFon and Viettel calls work with their patches. The Beeline one stopped the 486, but about half the incoming calls there still fail for another reason. The RTCP patch does what it should on Telekom DE, giving `b=RS:512 b=RR:1537`, but calls there still get 503 (1:223), so RTCP bandwidth isn't the cause; nor are the User-Agent and the IMEI in the Contact (section 11). The byte the Beeline patch uses was cleared after each SDP request in state 11, so a second network UPDATE alerted again; closed in 3.0.0-31.

A conditional site is reverted to its stock bytes when its condition is off, so turning a switch off undoes its patch at the next `ims_rrm` start.

**How they get applied.** `init/patch` lists only the first three rows (6 bytes), for `/var/rootdata/installer`. At install it copies `/radio/bin/ims_rrm` to `init/ims_rrm`, checks each old byte, writes the new one, and adds an `ln:ims_rrm:/radio/bin/ims_rrm` line to `init/links`. At every boot it removes `/radio/bin/ims_rrm`, links it to `init/ims_rrm` again, and trusts the files in `init/trusted`. The last addon scanned wins the link. An addon installed later that patches `ims_rrm` copies whatever `/radio/bin/ims_rrm` resolves to, which is our copy, and stacks its bytes on it.

The daemon applies the rest. `ims_patch_rrm_binary()` runs before every start. It reads `/radio/bin/ims_rrm`, which must have the known size, and checks every site, which must each hold the stock or the patched bytes. If some sites don't hold the bytes wanted now, it writes the corrected file to `init/ims_rrm` through a temp file and a rename, trusts it with `pathtrust`, and links `/radio/bin/ims_rrm` to it again. If every site is right already, it starts `/radio/bin/ims_rrm` as it is, which may be another addon's copy stacked on ours. It logs `[BBE] IMS_RRM: patched` when nothing had to change, `repaired` when it rewrote the copy, or `unpatched (unknown build)`, `unpatched (write failed)`, `unpatched (trust failed)`, `link failed: ...`. Only an unknown build drops our link and reads again; a failed write leaves the link alone (up to 2.51-40 it dropped it and logged "unknown build").

This also repairs a reinstall. `/radio/bin/ims_rrm` then already resolves to our `init/ims_rrm`, so the installer copies the file onto itself. If `ims_rrm` was stopped, the copy is truncated to 0 bytes. If it was running, the copy fails with `ETXTBSY` and the old file stays. When the file is unusable, `ims_patch_rrm_binary()` removes our link, so the path falls back to the stock file, and reads again. The installer behaviour was read from its disassembly. It has not been observed on the phone yet.

## 6. Making the stack actually work

### IPsec for IMS signalling

**IPsec** (Internet Protocol Security) protects IP packets. BB10 uses **ESP** (Encapsulating Security Payload), which provides integrity protection and can also encrypt the payload. On the registration path described here, SIP's `sec-agree` mechanism negotiates IPsec with the P-CSCF as part of the SIP exchange. ESP runs in **transport mode** on this path and protects the payload of the existing IP packet. Wi-Fi calling adds an outer IPsec tunnel set up by [IKEv2](wifi-calling-internals.md#the-gateway-and-the-tunnel). [RFC 4303, ESP](https://www.rfc-editor.org/rfc/rfc4303.html), [3GPP TS 33.203, IMS access security](https://www.etsi.org/deliver/etsi_ts/133200_133299/133203/18.00.00_60/ts_133203v180000p.pdf)

An **SA** (Security Association) holds the keys, algorithms and packet state for traffic in one direction. An ESP packet carries an **SPI** (Security Parameters Index) that helps the receiver select the right SA. IMS uses four SAs because either side can initiate SIP requests. One inbound/outbound pair handles requests from the phone's protected client port and their replies. A second pair handles requests to the phone's protected server port and their replies. That is how missing SAs can block an incoming `INVITE` even after a successful `REGISTER`. [RFC 4303, ESP](https://www.rfc-editor.org/rfc/rfc4303.html), [3GPP TS 33.203, sections 6–7](https://www.etsi.org/deliver/etsi_ts/133200_133299/133203/18.00.00_60/ts_133203v180000p.pdf)

### Crypto (`devnp-volte-swcrypto.c`)

A small `io-pkt` module that registers the software crypto provider already inside BB10, and can also remove it or report status. It contains no cipher code and no packet hooks. Traffic captures show IMS signalling over ESP (tested), so it's most likely needed for IMS IPsec (inferred; the code doesn't state why).

### P-CSCF routes (`ims_routes`)

`ims_rrm` drops root and then fails to add its host routes, logging `Permission denied`. Without them, replies to connections from the P-CSCF leave on the default route, so SYN-ACKs get lost and a BYE from the far side never arrives over TCP (tested).

The daemon parses that log line and adds the routes as root. Routes are removed only once their local address is gone from the phone. Clearing them earlier is unsafe, because `ims_rrm` may not report them again while its address hasn't changed. Leaving stale ones after an IP change makes REGISTER fail with `errno 249` (tested).

IPv6 P-CSCFs are handled since 2.25. Mobily gives them, and a tester's `ims-start.log` had `add host 2a02:...: gateway 2a02:...: Permission denied` on every start, which the IPv4-only parser skipped, so the routes were never added. Each field runs to the next space and ends in a colon, so the parser takes the token and checks that only hex digits, `:` and `.` remain, which also rejects anything a shell could misread. `route` needs `-inet6` before an IPv6 host, otherwise it answers `bad value` (checked on the Q10), and the stale-address check binds an IPv6 socket for IPv6 gateways. On the Q10, missing routes gave the same symptom Mobily shows: a far-end BYE over TCP never arriving. Whether the routes fix it on Mobily isn't known yet.

### Stale IPsec SAs (`ims_ipsec`)

`io-pkt` accepts 32 IPsec SAs and refuses the next with "Not enough memory" (tested on a Passport with dummy entries). An IMS registration needs four transport-mode SAs, made through `vpn_pps`. A `vpn_pps` restart, which the daemon does at each Wi-Fi calling switch change, leaves the old ones in the kernel, and so do some re-registrations over Wi-Fi. Once about 30 are stale, a registration gets two of its four: it still succeeds and the status says connected, but the SAs for the phone's server port are missing, so no INVITE arrives and the network pages the phone over 3G (seen on a tester's phone).

Before every `ims_rrm` start, when none is running, the daemon reads `setkey -D` and `setkey -DP`, and deletes the transport-mode SAs and policies with `setkey -f`. Tunnel-mode entries belong to a Wi-Fi calling or VPN tunnel and are left. It logs `[BBE] IPSEC_SA: <n> stale entries removed`. The health check counts the SAs every 10 minutes while IMS is registered and the phone is idle; at 24 or more it restarts IMS, at most three times in a row, and logs `[BBE] IPSEC_SA: <n> in the kernel, restarting IMS`. The leak itself is not fixed. `setkey`'s output holds the keys and is never logged.

### Voice bit (`ims_voice_flag`)

IMS registration tells BB10 that the phone has signed in to the carrier's IMS. **VoPS** is a separate LTE indication of whether IMS voice is supported on the current access network. BB10 uses both when deciding how to place a call. With `voice_domain_preference_EUTRAN:n:3`, BB10 prefers IMS voice when it considers it available. If BB10 sees `VoPS=0`, it can choose **circuit-switched fallback** (CSFB), moving the phone to 2G or 3G for the call where that service exists. [3GPP TS 24.301, voice domain selection](https://www.etsi.org/deliver/etsi_ts/124300_124399/124301/18.07.00_60/ts_124301v180700p.pdf), [3GPP TS 23.221, section 7.2a](https://www.etsi.org/deliver/etsi_ts/123200_123299/123221/15.01.00_60/ts_123221v150100p.pdf)

On the CoopVoce Q10, IMS was registered and `ims_rrm` logged `VoPS=0`. Outgoing calls went to 2G, and `ims_rrm` answered incoming SIP `INVITE` requests with `488 Not Acceptable Here`. Setting the **IMS voice supported** bit (`0x2000000`) in `network_service` at `/pps/services/cellular/radioctrl/status_public` changed the status that BB10 uses to select the call path. The Q10 then placed VoLTE calls, and the carrier supplied the voice bearer and carried the audio (tested). The override changes the phone's local decision. The carrier still decides whether to accept the call and provide a voice bearer.

**Enabled by default for every carrier.** The package ships the global switch file `data/force-ims-voice`. With it enabled, `ims_manager` sets the bit only when the radio reports LTE with LTE data service and IMS is registered. If LTE service or IMS registration drops, the monitor clears the bit so legacy fallback can work where available. `cellular-control` republishes its own network status, so the monitor checks the bit on every pass. Turning the switch off in the app stops the override immediately. The next radio status update replaces the last value written by the addon.

Emergency call routing with this bit set has not been checked.

## 7. Staying up (`daemon_monitor`, `ims_registration`, `ims_watchdog`, `radio_power`, `data_reattach`, `data_dns`)

The monitor thread polls the radio, SIM, data and phone status PPS objects. The phone status tells `app_requests` that a call ended. When Wi-Fi calling is on, the thread also polls the networking status to detect changes to the default interface. An object that doesn't exist yet, as the phone status right after a reboot, or that hangs up, is left out of `poll()` and opened again on the next pass, logging `PPS_OPEN_FAILED` and `PPS_OPENED`. A failing `poll()` logs `POLL_FAILED` once and is retried every second. Up to 2.51-40, a radio, SIM or data object that failed to open ended the thread silently, and a hang-up was never read.

The monitor calls `poll()` once per pass. It waits up to **1 s** when VoLTE is enabled, access, SIM and data are ready, and IMS is still pending. The timeout is **5 s** otherwise. Events on the watched PPS objects wake it sooner. Each pass runs these checks before calling `poll()` again.

1. adds missing P-CSCF routes
2. answers the settings app (section 8)
3. downloads the carrier list if it's missing, at most every 5 minutes, once the phone has service and mobile data, and restarts the daemon when it gets it
4. syncs the voice bit
5. runs the health check
6. runs the stuck-hangup watchdog
7. checks the mobile DNS override
8. checks for a data detach

Everything runs on this one thread, so a slow step delays the rest: an offline list download can block it for about 20 s.

A SIM from another carrier restarts the daemon in place (section 3). So does another SIM of the same carrier, since another contract may allow what the old SIM was refused. The SIM is told apart by a 32-bit hash of its ICCID. The ICCID itself is never stored or logged.

**Why it doesn't stop `ims_rrm` on a network drop.** This is the key recovery decision. Stopping it de-registers and drops its IPsec keys first, so its protected socket's FIN leaves in cleartext and goes unanswered. The socket then sits in `FIN_WAIT_1` for up to about 2 minutes, and the next REGISTER from the same address fails with `errno 248` (tested by capture). A surviving process just registers again on new ports. The process is stopped only for SIM loss or data being turned off, and with the `ims-without-data` switch on, the data switch doesn't count.

**IMS without mobile data.** The stock gate ties the `ims` bearer to the Mobile Data switch, so turning data off also ends VoLTE. With `data/ims-without-data`, which ships on, `radio_state_read()` reports data as on whatever the switch says, and the profile's gate is `Allow` (section 4.4). Flipping the switch in the app restarts the daemon, since both are set at start. The notes record no phone test of it yet.

**Health check.** LTE, SIM and data can all be up while IMS is dead, so this runs separately. It checks every 10 s, and requires both a live process and a connected status, since a crashed process leaves its last PPS status behind. It allows 60 s for the stack to recover by itself before acting, except when the `ims_rrm` process is gone: that one is restarted at the next check (since 2.51-122; IMS was down 2 minutes after a crash on Spark NZ).

**Reconnect.** Up to 6 attempts, backing off from 2 s to 64 s, each restarting IMS and waiting up to 60 s. After failing, it waits 300 s. A stop, a restart or VoLTE off cuts the backoff and the 60 s wait short (up to 2.51-40 the backoff ran out first, up to 64 s). An attempt first checks whether something already registered, because killing a registration made 0.4 s earlier was a real bug.

**Stuck hangup.** `ims_rrm` hangs up a call by joining its microphone thread. On a Passport, `io-audio` sometimes never answered that thread's read, so the main thread waited forever, the phone was never told the call had ended, and the dialer stayed on "ending" (reported). `ims_watchdog_check` reads the state of `ims_rrm`'s thread 1 through `/proc/<pid>/as`. A normal teardown joins in about 20 ms, so after 5 s in `STATE_JOIN` on the same thread, or in `STATE_MUTEX` on the same mutex (a thread stuck in `io-audio` with the audio lock, 3.0.0-29), it sends `SIGKILL`, since the stuck thread can't run a clean shutdown, and logs `IMS_RRM_STUCK`. The stock restarter or the health check then starts `ims_rrm` again. The early-RTP patch (section 5) removed the cause seen so far, and the watchdog stays as the backstop.

**Radio reset.** A connection rejected on 2G stays stalled after LTE returns, and restarting `ims_rrm` can't clear it. Cycling the radio does. The reset only runs while IMS is idle and no call is active, and it's limited in five more ways:

- **No LTE:** it's skipped. IMS reads idle while the network is gone too, and a phone was once reset 11 s after `carrier_mgr` reinstalled the modem config and LTE dropped (reported).
- **Stop, restart or VoLTE off:** a stop signal, a restart request from the app or VoLTE off ends the loop without starting `ims_rrm` again and without a radio reset, since a wait cut short says nothing about a stalled connection.
- **Radio already off:** it's skipped. IMS reads idle in airplane mode too, and `network_technology` can stay `lte` there, so the reconnect loop could reach this point. On 2.18 the cycle found the radio already off and sent ON 6 ms later, turning it back on (one sample; the log doesn't show who had turned it off, probably airplane mode).
- **One per failure:** no more resets until `ims_registration_check_health` sees IMS healthy, or the user asks for a restart in the app, which gives the reset back. A network that refuses the IMS APN also leaves IMS idle, and on STC this cycled a working radio about every 30 minutes for as long as the daemon ran (13:40:47 and 14:11:15 in one log), which can't help. A second stall before IMS has ever connected waits for the next daemon start.
- **Once per 30 minutes:** still applies for phones that connect and drop again.

An empty P-CSCF list doesn't trigger a reset at all, because IMS stays at `connecting`.

It waits for `power_status` to read OFF before sending ON, because an ON sent during shutdown (about 6 s) is lost, leaving the phone with no mobile network (tested). The limits have host tests only, and haven't run on a phone.

**Turning the radio back on (`radio_power`, since 2.51-122).** Two stock behaviours combine badly (both traced):

- `cellular-control` rejects every radio command while the radio is between on and off (`Radio is changing power_state. Command rejected`), and tells only the writer, which never read the answer.
- It keeps `power_requested` in `/pps/services/cellular/radioctrl/status_persistent` and powers the radio at boot only if that says ON.

So one lost ON left a tester's Classic with the radio off across a reboot, 15 minutes without service (Spark NZ, 2.51-117). Reproduced on the Passport: an ON sent 0.3 s after OFF was rejected and the radio stayed off; sent again, it was taken.

The carrier reload, the data re-attach and the radio reset now share `radio_power_off()` and `radio_power_on()`:

- Off writes the marker `data/radio-off`.
- On sends ON every 3 s until `power_status` reads ON (`RADIO_ON: after <n> s`), for 30 s at most (`RADIO_ON_FAILED`, the marker stays), then removes the marker.
- At its start the daemon turns the radio on when the marker is there (`RADIO_ON: left off by an earlier run, turning it on`).

**Stuck GPS (`radio_gps`).** After a modem reset, `qct_rrm` replays its last GPS request (`GPS modem reset recovery: replaying last gps request`), also one that was cancelled before. `location_manager` no longer knows about it: every fix is thrown away (`received position when provider was in IDLE state -- rejecting!`), no app shows up as the user, and nobody sends the stop. On a Classic this ran for 26 hours and took the screen-off drain from 2.5 to 4.2 % an hour. One minute after a reset (`/pps/services/radioctrl/modem0/ssr/ssr_status` published), outside a call, the daemon sends its own GNSS request to `/pps/services/geolocation/control` and cancels it 5 s later (`GPS_RELEASE`). `qct_rrm` takes the running session over for that request and stops it 60 s after the cancel. It does this after every reset, because no status object shows the session reliably: `provider_stats` said `tracking` the first time and `idle` in a reproduction. Only with the `gps-release` switch, off by default; the settings app has a toggle for it. Opening and closing a GPS app does the same by hand. Evidence, test and how to reproduce it: [GPS left on after a modem reset](stuck-gps.md).

**Data re-attach (`data_reattach`).** The network can detach mobile data (EMM cause 10, "implicitly detached"), and this modem stack then never attaches again. The internet interface stays down while LTE, voice and the data switch all read normal, and only a radio power cycle brought data back, in 7 s (seen on a Classic). The signal is the internet interface without an IP while `network_service` still has the LTE data bit, `0x200000`. `data_reattach_decide` is a pure function over a snapshot of the inputs, which is what the host test drives. It asks for a radio cycle only when all of this holds:

- the `data-reattach` switch is on (shipped on)
- the interface has been up at least once since the daemon started, so a SIM with no data plan or a wrong APN never gets a cycle
- the radio is on, on LTE, with the LTE data bit, and mobile data is switched on
- no call is active or ringing, and no stop or restart is pending
- all of it has held for 30 s, and the daemon has run for 5 minutes

A second cycle waits 2 minutes and every later one 5 minutes. The interface being up for a minute starts the back-off over. Each decision is logged once, as `DATA_REATTACH: ...`. The cycle is the same OFF, wait for OFF, ON sequence as the radio reset. There's no cap on attempts: a network that refuses data after it worked, such as a used-up plan, gets a cycle every 5 minutes.

"The internet interface" is found, not assumed. `data_inet_iface` takes the first connected `msmN` whose PPS object says `type::cellular`. It's `msm0` on the Q20 and `msm1` on the Classic whenever the `ims` PDN came up first, where `ims` sits on `msm0` as `type::cellular_system`. That typing was seen on the Classic only.

**Mobile DNS (`data_dns`).** The app can replace the DNS servers of the internet APN: carrier, Google, Cloudflare or a manual pair. The `ims` PDN and Wi-Fi are never touched. `net_pps` takes the servers through a `net_dyn` message on `/pps/services/networking/control` and republishes them in `interfaces/msmN`; `_CS_RESOLVE` isn't what the resolver reads, so it's left alone. Two details matter in the message:

- `"manual":"yes"` keeps `net_pps` from starting a DHCP client.
- `"dhclient_pid":0` has to be there. `net_pps` reads that field into an uninitialised variable and refuses the message unless it is 0 or the interface's DHCP client. Without it the check passed on the Q20 by luck and failed on the Classic (traced and tested).

`net_pps` puts the carrier's servers back at every reconnect, so `data_dns_check` runs on each monitor pass and applies the chosen pair again. It sends at most one message per 10 s, and one per 5 minutes once the same pair was sent 3 times without showing up. It does nothing while the interface has no IPv4 server at all. The setting is in `data/dns-mode`. The carrier's own pair is saved in `data/dns-carrier` the first time it's seen, so going back to carrier mode can restore it without a reconnect. Only IPv4 servers are handled.

**Pause of a gateway that never works (`wifi_epdg_login`).** A Wi-Fi calling login makes `cellular-control` hold bearer notices, which can break calls on LTE. After three logins in a row with no answer, or refused with the same notify, Wi-Fi calling is paused until a reboot or until the switch is set again. Notify 36 first gets its two radio cycles, for a stale LTE address. A gateway that has given this phone a tunnel before is never paused. Refusals count since 3.1.1-3.

**Log snapshots (`ims_snapshot`, since 2.51-91).** What explains a quick drop or a failed handover has left the slog buffers by the time a tester takes a report. The daemon therefore runs `volte-debug.sh snap <reason>` at a few moments: 20 s after a Wi-Fi calling tunnel comes or goes, 45 s after it when IMS is still unregistered, before `ims_rrm` is stopped, and the moment a registration that lasted 10 minutes ends on LTE (`ims-dropped`, from the indicator thread, since 2.51-121), and 3 s after a call that ended within 2 s of starting (`short-call`, since 3.1.4). Each snapshot holds the slog, SIP sockets, routes, IPsec state and 10 s of packet headers, already scrubbed, in `/var/log/bb10-volte-snaps`; the last 12 survive a reboot and go into the next report as `snap-<time>-<reason>.txt`. It logs `[BBE] SNAPSHOT: <reason>`. `volte-cleanup.sh` removes them.

Statistics (`ims_stats`) record drops, recoveries and failures. `--stats` and `--reset-stats` read and reset them across processes.

**Indicator (`daemon_indicator`).** A separate thread follows `ims/status_public?delta` and sets the red berry in the status bar to show VoLTE state. It restores the BBM state on exit, and holds a file lock so a second instance doesn't compete.

## 8. The settings app (`app_requests`, `app_status`, `app_dial`, `app_debug_report`, `app_parse`, `dial_state`, `dial_format`, `dial_sip_log`)

The Cascades app is unprivileged, so the daemon does the work for it. They share two files:

- **Request**, written by the app: `/accounts/1000/appdata/com.zsavajji.voltedomain.*/data/volte-domain.request`. It's in the app's own sandbox, where only the app and root can write. Older apps wrote it in the shared documents folder, which every app with `access_shared` can write, so a request there could have come from any app. The sandbox name ends in a signing-dependent suffix, hence the glob; the newest file wins.
- **Status**, written by the daemon: `/accounts/1000/shared/documents/volte-domain.status`. It's written to a fresh temp file (`O_EXCL`, `O_NOFOLLOW`) and renamed, so a link planted under either name is never written through.

Both are `key=value` lines. A request carries `request=<id>` plus one of:

| Line | Effect |
|---|---|
| `mode=tel`, `sip-imsi` or `sip-learned` | Manual dial format: store it, push the DCA config, restart IMS |
| `mode=auto` | Automatic selection, starting over. Turns VoLTE back on if it was off |
| `mode=off` | VoLTE off: `ims_rrm` stays stopped, calls use 3G or 2G |
| `knob=<name>:<0\|1>` | Flip a switch (below) |
| `knob=dns:<setting>` | Mobile DNS: `carrier`, `google`, `cloudflare` or `manual,<ip>[,<ip>]` |
| `action=restart` | Restart IMS through the reconnect path |
| `action=fetch` | Download the carrier list now, then restart the daemon |
| `debug=1` | Build the debug report |
| nothing else | Refresh: rescan the log and rewrite the status |

A request is handled once, by its id, and one without an id is ignored (it used to run on every pass). A request answered "still connecting" counts as handled: the app shows "try again", and the next tap carries a new id. One left from before the daemon started is ignored, which also keeps a restart request from running again after the restart it caused. Anything that stops or restarts a running IMS is refused during a call.

The monitor thread polls the request on every pass. Two loops keep it from doing so for minutes: the boot wait for mobile data and the reconnect loop. They call `app_requests_poll_busy` instead, which still handles VoLTE off, the debug report, the list download, a restart and DNS, and answers anything else with "still connecting". Without it a tester couldn't turn VoLTE off while IMS kept failing (reported).

**Dial format** controls the destination address in the first line of the outgoing SIP `INVITE`. This address is called the **Request-URI**. In the two `sip:` formats, the user part is the number being called, the domain after `@` tells IMS where to interpret that number, and `user=phone` marks it as a telephone number. BB10 sends the request through the P-CSCF it is using for IMS. [RFC 3261, SIP addressing and URI parameters](https://www.rfc-editor.org/rfc/rfc3261.html)

| Mode | Outgoing Request-URI | Where the domain comes from |
|---|---|---|
| `tel` | `tel:<number>` | BB10 gives IMS the telephone number on its own. This is the usual starting format |
| `sip-imsi` | `sip:<number>@ims.mnc<MNC>.mcc<MCC>.3gppnetwork.org;user=phone` | BB10 derives the standard IMS home domain from the SIM's home network codes. For MCC `262` and MNC `01`, the result is `ims.mnc001.mcc262.3gppnetwork.org`. The MNC is padded to three digits. [3GPP TS 23.003, section 13.2](https://www.etsi.org/deliver/etsi_ts/123000_123299/123003/19.05.00_60/ts_123003v190500p.pdf) |
| `sip-learned` | `sip:<number>@<operator domain>;user=phone` | BB10 uses the domain of the phone's registered SIP identity or a domain supplied in `data/home-domains`. For Telekom DE the shipped entry is `ims.telekom.de` |

`ims_manager` learns the domain from `ims_rrm`'s SIP log. It looks at `P-Associated-URI` in the reply to `REGISTER`, which lists the phone's associated SIP identities, or at the address of record (`aor`) in a registration-event `NOTIFY`. The parser uses those fields to identify the phone's own registered address. Reading `From`, `To` or the contact `<uri>` can pick up the other caller's domain or a contact IP, as happened on Spark NZ (reported). The daemon saves a distinct operator domain per carrier and gives it priority over the SIM-derived domain on later log scans. [RFC 7315, P-Associated-URI](https://www.rfc-editor.org/rfc/rfc7315.html#section-4.1.2)

The two SIP formats produce the same destination address if the learned domain equals the SIM-derived one. At startup, `ims_manager` uses `sip-imsi` for a saved `sip-learned` selection in that case. With a distinct learned domain selected, the daemon sets `Home_network_domain_name` and applies the home-domain patch so `ims_rrm` gives that setting priority (section 5).

The log is read with `slog2info -b ims_rrm`, capped at 768 KB, and only on a request or after a call. Never periodically.

**Automatic selection.** When the phone status changes and no call is active, the daemon reads the last outgoing call from the log. Its request URI tells which format it used, and the dialog states and final code tell how it went. The number never leaves the parser: a call is identified by a hash of its log line.

- A connected call confirms the current format.
- An outgoing LTE call that ends with 503 before connecting counts as a format refusal during automatic selection. On EE, switching from the SIM-derived SIP domain to `tel:` made calls work (reported). Telekom DE returned 503 with each tested format (section 11). The selection skips 403, 404 and 484, since a misdialled number gets those too. It also skips a 503 whose Reason or Warning names `INSUFFICIENT_BEARER_RESOURCES`: the network found no voice bearer, as T-Mobile PL did at one bar of LTE (3.0.0-34), which says nothing about the address. `INDICATION_OF_FAILED_RESOURCES_ALLOCATION` (T-Mobile PL) and `ASR: BEARER_RELEASED` (Free Mobile France, from 3.1.3) count the same.
- While no format is confirmed yet, a refusal moves to the next one: `tel`, then `sip-learned` (only if the learned domain differs from the IMSI one), then `sip-imsi`.
- When all have been refused, VoLTE goes off for that SIM. `ims_rrm` is stopped, so calls use 3G or 2G, and nothing reconnects while it's off. Calls found in the log then are ignored, since they predate it: up to 2.51-40 an old connected call, read again after a daemon restart, turned VoLTE back on.
- A status written while a reconnect runs ("Applied", "VoLTE is back on", "Saved; VoLTE restarted") is skipped if VoLTE went off meanwhile, so the off message stays. Another SIM, by ICCID hash, starts testing again.

**State files** in `data/`, one `<carrier_id> <value>` per line: `dial-modes`, `learned-domains` and `dial-auto`. The `dial-auto` values are `manual`, `forced` (turned off by the user), `ok` (confirmed), `off` or `off-<SIM hash>`, and `auto` or `auto-<letters of the refused formats>`.

**Switches.** Each is a flag file in `data/`: present means on. A per-carrier one is named `<name>-<carrier_id>`. A file shipped in the package comes back on a reinstall.

| Switch | Scope | Takes effect |
|---|---|---|
| `force-ims-voice` | All, on by default | Live. When turned off, the next radio status update replaces the overridden bit (section 6) |
| `data-reattach` | All | At once (section 7) |
| `ims-without-data` | All | Daemon restart (section 7) |
| `gps-release` | All | At once (section 7) |
| `rtcp-bw` | Carrier | IMS restart: decides how `ims_rrm` is patched (section 5) |
| `no-cs` | Carrier | DCA push, then IMS restart (section 5) |
| `sms-over-ims` | All | DCA push, then IMS restart (section 5) |
| `ims-signalling` | Carrier | Daemon restart with the profile built again from the stock config (section 4.4). Not offered for a carrier with a hand-written profile. Since 2.51-112 the daemon also answers the app while it waits for LTE, so a setting that keeps LTE away can be turned off again. On Telekom DE and STC the flag reached `qct_rrm` and changed nothing (section 11) |
| `wifi-calling` | All, shown only where a gateway is known | Daemon restart (`wifi-calling-internals.md`) |

`ims-ipv6-<id>` (section 4.4), `sip-udp`, `no-sip-instance-<id>` and `ims-pani-<id>` (section 5) are flag files too, but the app has no switch for them. `ims-ua-<id>` and `ims-ua` are not flags: the first holds the User-Agent for one carrier on its first line, the second a list of `<MCC+MNC or *> <text>` lines for every network (section 5). Both can be edited on the phone and take effect at the next daemon start; the stock User-Agent is sent with neither file, with no line for the network and no `*` line, or when the line that applies is not usable (an unusable line for the network does not fall back to `*`). The app has no switch for them either.

**Debug report.** The daemon runs the packaged `data/volte-debug.sh` into `/var/tmp/volte-debug-bundle`, then writes `volte-debug-<YYYYMMDD-HHMM>.zip` in the shared documents folder (the time is in the name since 2.51-84: with the date alone, a tester twice sent an older report of the same day). `platform_zip` deflates with the zlib the daemon already links, and stores a file that does not shrink; the phone has no reliable `zip` binary. Added since 2.51-79:

- `cpu.txt`: `pidin times` twice, 10 s apart, to compare per process (BB10 has no `top`).
- `sockets.txt`: the `netstat -an` lines on SIP ports only (`ims_rrm`'s 500xx ports, 5060-5069, the P-CSCF's 9900 and 9950), to see what holds a port. Other ports are other apps' connections and stay out.
- The log snapshots of section 7, as `snap-<time>-<reason>.txt`.
- The Digest login fields `nonce`, `response`, `cnonce`, `nc` and `auts` (since 2.51-118). Each is good for one login only, and a network that refuses a login with a second 401 can only be understood from them (Koodo). The user name (the IMSI), the keys and every other login header stay hidden. `tests/test_scrub.sh` checks both sides; it needs GNU sed, so run it in the NDK image.
- `modem.txt`, in `-debug` packages only (section 10).

The app (0.1.0.44) waits 4 minutes for the report, since `-debug` reports take longer, and falls back to running `volte-debug.sh` as root itself (not yet on a phone).

**Status keys:** the request id, carrier, mode, state, both domains, the last call's result and URI domain, the debug state and file, a message, the selection and automatic state, the switches, the DNS mode with the wanted and active servers, whether the carrier list is there, mobile data, IMS, `ims_rrm`, MCC/MNC, and the `ims` and `internet` APNs from the config `cellular-control` reads.

## 9. Code map

Each `.c`/`.h` pair has one purpose, and its name starts with its area. Areas are listed in dependency order: a file includes only files of its own area or of the areas listed before it, so the includes run one way. `tests/test_include_cycles.sh`, part of `make test`, fails when two files, or two areas, include each other in a circle. `src/README.md` has the same map and says where new code goes: a switch, a DCA key, an `ims_rrm` byte patch, a periodic check or a startup step. The target is under 500 lines per file, which one file now misses: `carrier_profile.c` (602).

| Module | Purpose | Runs on | Host test (in `tests/`) |
|---|---|---|---|
| `platform_log` | Logging (`log_msg`, slog2) | Phone | |
| `platform_file` | File I/O | Phone, Mac tests | `test_switches`, `test_mobile_dns`, `test_volte_settings` |
| `platform_proc` | Processes: spawn, capture, find, slay | Phone, Mac tests | `test_stop_sender` |
| `platform_paths` | Addon paths | Phone | |
| `platform_pps` | PPS attribute reading | Phone, Mac tests | `test_sim_carrier`, `test_system_ready` |
| `platform_pps_decoder.h` | The two PPS decoder helpers shared by `ims_status` and `daemon_indicator` (header only) | Phone, Mac tests | `test_ims_status` |
| `platform_clock.h` | `monotonic_sec()` (header only) | Phone, Mac tests | `test_radio_reset`, `test_ims_health` |
| `platform_lifecycle` | Stop, restart and reset-stats requests, monitor-running flag, worker start | Phone, Mac tests | `test_stop_signal`, `test_daemon_monitor` |
| `platform_patch` | Byte-patch engine: read, write, trust, link | Phone, Mac tests | `test_ims_patch`, `test_patched_binaries` |
| `platform_zip` | Zip for the debug report, deflated | Phone, Mac tests | `test_volte_settings` |
| `sim_identity` | The SIM's MCC, MNC, GID1 and ICCID hash (`g_sim`), SIM change check | Phone, Mac tests | `test_sim_carrier`, `test_system_ready` |
| `switches` | Registry of the on/off switches and their flag files | Phone, Mac tests | `test_switches` |
| `radio_state` | Whether LTE, SIM and data are up | Phone, Mac tests | `test_sim_carrier`, `test_system_ready` |
| `radio_power` | Radio off and on, with the ON confirmed and resent, and the `radio-off` marker (section 7) | Phone, Mac tests | `test_radio_reset`, `test_ims_health` |
| `carrier_lookup` | SIM to carrier ID | Phone, Mac tests | `test_carrier_config`, `test_carrier` |
| `carrier_ims_config` | imsconfig provisioning edit | Phone, Mac tests | `test_carrier_config` |
| `carrier_list` | Generate the list and table atomically, keep the stock copy | Phone, Mac tests | `test_carrier` |
| `carrier_list_rows` | Stock rows and Android list parsing | Phone, Mac tests | `test_carrier` |
| `carrier_list_apns` | APN filtering, choice, table | Phone, Mac tests | `test_carrier` |
| `carrier_list_fetch` | HTTPS download, base64 | Phone, Mac tests | `test_carrier` |
| `carrier_profile` | Build the VoLTE profile | Phone, Mac tests | `test_carrier` |
| `carrier_publish` | Choose, link and publish the profile, refresh the list, reload the carrier config | Phone, Mac tests | `test_carrier_reload`, `test_carrier_list_refresh` |
| `wifi_calling` | Whether a carrier offers Wi-Fi calling and whether it is on, its DCA objects | Phone, Mac tests | `test_ims_dca`, `test_wifi_epdg_vpn` |
| `wifi_alias` | Alias interface repair | Phone, Mac tests | `test_alias_repair` |
| `wifi_patches` | Patch tables and copies for the epdg adapter and `vpn_pps` | Phone, Mac tests | `test_ims_patch`, `test_patched_binaries` |
| `wifi_epdg_vpn` | `vpn_pps` with the epdg adapter, and iked | Phone, Mac tests | `test_wifi_epdg_vpn` |
| `dial_format` | Dial format, selection and automatic state: names, letters, automatic order | Phone, Mac tests | `test_dial_format` |
| `dial_sip_log` | Learned domain and last call from `ims_rrm`'s SIP log | Phone, Mac tests | `test_volte_settings` |
| `dial_state` | Stored dial state (`g_dial`): its files, the SIP log scan, the getters | Phone, Mac tests | `test_app_requests`, `test_dial_selection` |
| `data_dns` | Mobile DNS override, internet interface lookup | Phone, Mac tests | `test_mobile_dns` |
| `data_reattach` | Radio cycle after a data detach | Phone, Mac tests | `test_data_reattach` |
| `radio_gps` | Stops a GPS session left running after a modem reset | Phone, Mac tests | `test_radio_gps` |
| `ims_status` | IMS registration status decoder | Phone, Mac tests | `test_ims_status`, `test_system_ready` |
| `ims_stats` | Connection statistics | Phone, Mac tests | `test_daemon_stats` |
| `ims_voice_flag` | Forced IMS voice bit | Phone, Mac tests | `test_ims_status` |
| `ims_patch` | `ims_rrm` patch table, patched copy, trust and link | Phone, Mac tests | `test_ims_patch`, `test_patched_binaries` |
| `ims_dca` | Write and push the DCA config | Phone, Mac tests | `test_ims_dca` |
| `ims_service` | Crypto provider, start/stop `ims_rrm`, provisioning flag | Phone, Mac tests | `test_ims_dca`, `test_wifi_epdg_vpn` |
| `ims_routes` | P-CSCF routes, PDN gateway log | Phone, Mac tests | `test_routes`, `test_ims_status` |
| `ims_ipsec` | Clears stale transport-mode IPsec SAs and policies, counts SAs | Phone (by hand), Mac tests | `test_ims_ipsec`, `test_ims_health`, `test_wifi_epdg_vpn` |
| `ims_registration` | Registration wait, backoff, radio reset, health check | Phone, Mac tests | `test_radio_reset`, `test_ims_health` |
| `ims_watchdog` | Stuck-hangup watchdog | Phone, Mac tests | `test_ims_health` |
| `ims_snapshot` | Log snapshots around tunnel changes, before a stop and at a drop (section 7) | Phone, Mac tests | `test_ims_snapshot` |
| `ims_tunnel` | Closes a Wi-Fi calling tunnel before `ims_rrm` is stopped (`wifi-calling-internals.md` 4.13) | Phone, Mac tests | `test_ims_tunnel` |
| `daemon_handover_flag` | Clears the modem's ims handover flag after a tunnel (`wifi-calling-internals.md` 3.7) | Phone, Mac tests | `test_handover_flag` |
| `modem_log` | `--modem-log`: decodes the modem recorder's bearer messages into `modem.txt` (section 10) | Phone, Mac tests | `test_modem_log` |
| `app_parse` | The app's request file and a profile's APNs | Phone, Mac tests | `test_volte_settings`, `test_app_requests` |
| `app_status` | Status file, which switches the app may see | Phone, Mac tests | `test_app_requests` |
| `app_dial` | Applying a dial format, the check after a call, VoLTE off, the app's format requests | Phone, Mac tests | `test_dial_selection` |
| `app_debug_report` | Debug report zip | Phone, Mac tests | `test_app_requests` |
| `app_requests` | Reading and dispatching the app's requests, the knobs | Phone, Mac tests | `test_app_requests`, `test_dial_selection` |
| `daemon_indicator` | Status bar indicator, `--berry-check` | Phone, Mac tests | `test_ims_status` |
| `daemon_self_test` | `--self-test` checks | Phone, Mac tests | `test_ims_status` |
| `daemon_monitor` | Monitor thread, restart in place and shutdown | Phone, Mac tests | `test_daemon_monitor` |
| `daemon_ready` | Readiness checks and waits, `carrier_mgr` wait | Phone, Mac tests | `test_system_ready`, `test_sim_carrier` |
| `daemon_startup` | The `enable` sequence | Phone, Mac tests | `test_daemon_startup` |
| `daemon_main` | `main`, signals, CLI | Phone, Mac tests | `test_daemon_startup` |
| `devnp-volte-swcrypto` | `io-pkt` crypto loader, a separate `.so` | Phone | |

The carrier modules other than `carrier_publish` deliberately avoid QNX headers, which is what lets `make test` link them directly on a Mac, as it does `dial_format`, `dial_sip_log`, `app_parse`, `platform_zip` and `platform_file`. They can't catch everything, though: the NDK's libxml2 lacks `xmlNewTextChild`, so a Mac pass doesn't prove the phone build links. The other modules have host tests too. Those tests include the `.c` file directly, with a fake PPS and clock or the stub headers in `tests/qnx`, so the decision logic runs on a Mac; `test_ims_dca`, `test_wifi_epdg_vpn`, `test_app_requests` and `test_dial_selection` do it through `ims_control_fake.h` and `volte_settings_fake.h`. Most of them record every effect (files written, commands spawned, `[BBE]` lines, calls into other modules) and compare it whole. They show what the daemon writes, not how the phone reacts.

Files in `data/`, shipped:

- switches: `force-ims-voice`, `ims-without-data`, `data-reattach`, `crypto-iv` (Wi-Fi calling), `rtcp-bw-235` (Telekom DE), `no-cs-778` (TBayTel)
- User-Agent texts: `ims-ua` (the list for every network, Beeline RU's line included), `ims-ua-778` (TBayTel)
- Wi-Fi calling by network: `epdg-networks` (the gateway name to try when the network's own gives no address, PFS on the IPsec rekey, and the IMEI in the login; see `wifi-calling-internals.md`)
- hand-written profiles: `carrier-339-volte.xml` (real Vodafone UA APNs, since Android still lists the old MTS ones), `carrier-36-volte.xml`, `carrier-149-volte.xml`, `carrier-284-volte.xml`, `carrier-404-volte.xml`, `carrier-679-volte.xml`
- IR.92 objects: `ir92-149`, `ir92-235`
- `home-domains`, `volte-debug.sh` (copied in by `make`), `perms`

Files in `data/`, optional and made by hand: `sip-udp` (section 5), `carrier-default-volte.xml` (4.5), any other `carrier-<id>-volte.xml` or `ir92-<id>`.

Files in `data/`, generated: `carrierIds.xml`, `carrierIds.stock.xml`, `carrier-apns.tsv`, `carrier-list.gen`, `carrier-auto-<id>-volte.xml`, `dial-modes`, `learned-domains`, `dial-auto`, `dns-mode`, `dns-carrier`.

## 10. Build, test, install

```sh
make test     # all host tests on the Mac, then tests/test_include_cycles.sh, test_start.sh, test_update.sh and test_cleanup.sh
sh tests/test_cleanup.sh   # volte-cleanup.sh against a fake phone tree, on its own
sh tests/test_update.sh    # volte-update.sh against a fake phone tree, on its own
docker run --rm --platform linux/386 -v "$PWD":/src -w /src yamsergey/bb10-ndk:0.6 \
  bash -c 'source /root/bbndk/bbndk-env_10_3_1_995.sh; rm -f volte.zip; make'
```

Remove `volte.zip` first, because `zip -r` keeps entries for files you've deleted. Bump `Package-Version` in `pkg/MANIFEST` before every build: a test number is never reused, and the zip is copied to `volte-<version>.zip`.

### `-debug` packages: the modem recorder

`make package-debug` also writes `volte-<version>-debug.zip`: the same package plus `pkg-debug/data/` (`modem-capture.sh` and the mask `volte_esm.qcfg`).

`make package-slim` writes `volte-<version>-slim.zip`: the same package plus `data/low-log`, which stops the daemon from taking log snapshots on its own. Everything else, the debug report included, is the same. `start.sh` removes the file when another package is installed. This is the package released on GitHub, renamed to `volte-<version>.zip`: `make release` checks that and uploads it as a draft release for the tag `v<version>`, which must be pushed first.

- **What it records.** It runs the phone's own modem logger, `/base/bin/qxdmlogger-msm8960`, with a mask for the LTE bearer (ESM) messages, plus a few receiver readings as filler, since the logger writes whole 128 KB blocks only and drops the last one when it stops.
- **Where it goes.** `start.sh` starts it before the daemon (`[BBE] MODEM_CAPTURE: recording`). The debug report gets the bearer messages as text in `modem.txt`, decoded by `ims_manager --modem-log`. The raw log, which holds the IMSI, cell IDs and SMS, stays on the phone. A normal package installed over it ends the recording.
- **What it shows.** Whether the network asks for a voice channel (a QCI-1 dedicated bearer) during a call, and what the modem answers, which no other log has. In a good call on the Passport, the request and our accept come right after the INVITE, before the 183 (tested; the modem clock runs about a second behind).
- **Start quirks.** On a tester's MSM8960 phone the logger died a few seconds after its start, so since 2.51-125 it runs with `-d` (its errors go into the failure line in the install log, with the phone model) and gets one more start as root if it is not running 3 s later; that build recorded there. The start asks the logger for its mask list for up to 20 s and reads the answer only once the logger has replied, because its PPS object keeps the list of an earlier run.

### Installing

Install on the phone with `/var/rootdata/installer`; BB Installer can't install addons. The installer applies `perms`, trusts files listed in `init/trusted`, and launches `start.sh`. Three platform rules shape what happens next:

- **An app's children die with it.** When an app exits, BB10 ends every process carrying its appid (`pidin -F "%a %]"`), and children inherit it, so a daemon installed from an app would die with it. `ims_manager -a enable` therefore respawns itself with `POSIX_SPAWN_NEWAPP` when its appid is neither 1 nor its own pid.
- **The installer can't replace a running binary.** It keeps the old one and still reports success. So the package also carries the daemon as `init/ims_manager.new`, which it can always write. `start.sh` sends the old daemon `SIGTERM`, waits up to 20 s, then `SIGKILL` and 5 s more, moves the new binary into place and logs `[BBE] UPDATED`, or `[BBE] UPDATE_FAILED` if the old daemon is still there. It then starts the daemon with `-r`, so the new settings and patch bytes apply without a reboot.
- **Trust is per inode.** A moved file doesn't keep it, so `start.sh` runs `pathtrust` on the binary at every start. Until a reboot the system also refuses an inode it once refused, trusted or not, and a new file can get the inode of a deleted one: an update then installed fine and the daemon did not start. Since 2.51-95 `start.sh` tries again from a copy, which has another inode, and logs `START_FAILED: reboot` when that fails too.

The installer prints each trusted path, so `make` puts an empty `init/version-<Package-Version>` file in the package and lists it in `init/trusted`: that shows the version on the install screen. `start.sh` deletes the ones from older installs.

Four scripts in the repo root are for testers. All run as root through a pipe (`cat x.sh | sh`), since the shell refuses script files on untrusted paths:

| Script | What it does |
|---|---|
| `volte-update.sh` | Stops the daemon, waits for it to exit, installs the zip from Downloads or Documents, and checks that the binary changed. It shows up as `STOP_SIGNAL ... exe=/bin/sh` in the log |
| `volte-cleanup.sh` | Only reports by default. With `-s apply` it removes what gets in the way of a clean install: running daemons, `/var/addons/volte`, other addons carrying our files, `/var/rootdata/volte`, the `cdsc_xml` override, `imsconfig_*.xml` newer than the OS build, old logs, and the bb10-volte-vn addon, whose boot script deletes ours. It keeps a copy of what it removes and never removes stock files. It also takes the phone back to stock settings: it writes the stock content, which is headers only, back into the DCA source files the daemon changes, runs `dca`, and clears `voice_domain_preference_EUTRAN_override`. Not undone: the modem's own NV copy of the voice settings. Reboot afterwards, which ends the patched `ims_rrm` |
| `volte-debug.sh` | Collects named logs and fields into `shared/documents/volte-debug`, and scrubs credentials, SIM and device IDs, numbers and cell IDs itself. IP addresses stay, for route debugging. Run it before rebooting, since a reboot can wipe `/var/tmp`. `make` copies it into the package as `data/volte-debug.sh`, which is what the app's Debug report runs (section 8) |
| `volte-email.sh` | Prints the raw SDP `e=` lines the network sent in call replies, unscrubbed, and nothing else. Written for the Telus `e=` parser failure. Run it right after a failed outgoing call, since the log rotates fast |

To go back, install an older package and reboot, which clears the links. Deleting `data/carrierIds.xml` doesn't roll back, because the daemon downloads it again. Released zips are not kept in git.

Useful checks:

```sh
slog2info | grep -E 'CARRIER_(DB|XML|PUBLISHED|LINK|RELOAD)'
cat /pps/services/carriermanager/status_private
grep -E 'cdsc_xml|payment_profile' /pps/services/cds/cnice/status_persistent
grep STOP_SIGNAL /var/log/installer.log   # which process signalled the daemon to stop
```

`cellular_control`'s high-rate log rotates within minutes, so an empty grep there means nothing unless it runs right after the event. Avoid `ims_manager -a probe` when you only want to read state, because it writes to the installer log.

When there's no REGISTER, these slog lines separate the causes, in this order:

| Line | Meaning |
|---|---|
| `alias to logical service [internet]` for `ims` | The profile isn't loaded, so there's no IMS bearer |
| `EstablishNetDownReason` with `0x60021` on the `ims` session | The network refuses the bearer. Read as ESM #33, "not subscribed" (from memory, unchecked). `ims_rrm` logs nothing about it |
| `T_BM_PROP_PCSCF_LIST` with `valueSize=0`, then `num P-CSCF= 0` and `Locating P-CSCF` | The bearer is up but the network sent no P-CSCF |

`0x60032` on the IPv6 session only (`ip type 24`) looks harmless: IPv4 connects anyway. Read as ESM #50, "IPv4 only allowed" (from memory, unchecked). A bearer being accepted doesn't prove the APN is right: Globacom accepted `blackberry.net`, `glosecure`, `ims` and even `.`.

## 11. Known limits

- **Carrier status, from tester reports up to 2026-12-17:**
  - Calls work: CoopVoce on the Q10 and the Classic (tested), Vodafone IT on the test Passport (tested, since 2026-12-15; the old `403` went away on Vodafone's side), Viettel, Telus, Koodo, EE, Spark NZ, Vodafone UA and MegaFon (reported or in tester logs). EE needs the `tel:` format, which automatic selection starts with.
  - Beeline: about half the incoming calls fail. The precondition timer expires although the QCI-1 bearer is up.
  - Viettel and Beeline: some calls ended with 580 after 8 s because the voice bearer got a dead bearer number left by our own carrier reload (section 4.5). Fixed in 2.51-100 by turning the radio off around the reload (seen fixed on the Passport); whether the testers' 580s have stopped has not been reported.
  - Telekom DE: closed on 2026-12-17 with no fix. IMS registers, but every call in both directions gets 503 (1:223) right after `100 Trying`, on three phones with three SIMs. The modem recorder showed that Telekom never asks for a voice channel before the 503, so the call is refused inside its network, not by our modem. Ruled out: the dial format, the AMR mode-set, RTCP bandwidth, preconditions, the attach APN, the User-Agent, the IMS signalling flag and the IMEI in the Contact (a Contact without `+sip.instance` got the same 503). The SIMs make VoLTE calls in other phones. Most likely Telekom checks the device by the IMEI it has from the network, which the addon cannot and will not change; the open lead is asking Telekom to enable VoLTE for the device.
  - Koodo: every timed renewal of the registration (about every 50 minutes) is refused with a second 401, and IMS was gone for a minute or more each time. 2.51-121 logs in again at once and 2.51-122 does it on a new port pair (section 5); a renewal then took 6 s on 2.51-121 when the new login happened to use a new pair. 2.51-122 is not on that phone yet.
  - TBayTel: the `ims` PDN lands on the IMS gateway in roughly one attempt in seven, and on an internet-type bearer with no P-CSCF otherwise. IPv6-only and the signalling flag didn't fix it. Calls worked on a good PDN. The network has no 2G or 3G to fall back to.
  - Android's APNs for other carriers are unproven beyond sampling. Saving an APN in Settings is the way out when one is wrong.
- **Mobily is half working (as of 2.25):** on 2.24 the Q5 registers and makes outgoing calls, but a far-end hangup never reaches the phone. Its BYE comes over the network's inbound TCP connection, which the network then resets, and the phone's own BYE later gets `487` "Glare Bye". The one incoming test call came over 3G through CS fallback, even with IMS registered. 2.25's IPv6 routes and the `sip-udp` switch are the next two tests. Also seen once: after a reboot IMS only came up on the 60 s retry or an airplane-mode toggle, and which of the two helped isn't known.
- **Other carriers don't register yet (as of 2.25):** STC (carrier 182, MSM8960) rejects the `ims` APN with `0x60021`, with IPv4v6 and with IPv4 only, 5 times across one day, and again on 2.51-121 with the IMS signalling flag on (`qct_rrm` logged `unsupported parameter 20` next to it, so whether the flag reaches the network is not known). Mobily accepts `ims` on the same Q5, so this is STC-specific, not the phone model. Globacom (carrier 70, a Passport) accepts it but sends no P-CSCF: the list was empty both times it was logged, and an earlier bearer also got stuck at `Locating P-CSCF`. Android lists no IMS APN for Globacom, so `ims` is our default there. Both look like network or subscription limits, but neither SIM has been confirmed with VoLTE on another phone. For Globacom a block by phone model can't be ruled out. The addon has no way around either.
- **List download errors aren't logged:** `carrier_list_fetch` reports only `CARRIER_DB_FETCH_FAILED`, not the curl error. While the list is missing, the monitor tries again every 5 minutes once the phone has service and mobile data; a stale list waits for the next daemon start. That retry blocks the monitor thread for about 20 s when the phone is offline.
- **Preconditions are on for every network.** They were turned on for Viettel, and Mobily's outgoing calls on 2.24 connected with them on. The Q10 on CoopVoce made calls without them and hasn't been retested. A network that doesn't support them may reject outgoing calls.
- **Emergency calls** have not been checked with the voice bit set. This matters, since the bit now ships on for everyone.
- **First download needs a working connection.** A new SIM with no usable APN needs Wi-Fi or a manual APN once.
- **Startup can block** for up to two 60 s downloads while the list is missing or stale.
- **SIM events before the daemon runs:** if `carrier_mgr` publishes `-3` again later, the daemon only corrects it at its next start or readiness check. A watcher would fix this if it shows up.
- **MMS:** stock configs have no MMSC field, so only the MMS APN is set, and MMS on new carriers is untested.
- **CHAP-only APNs:** only PAP is written, since no stock config uses anything else.
- **Uninstalling without a reboot** leaves links pointing at missing files until the next reboot.
- **The installer never deletes:** an old `carrier-apns.tsv` or `carrier-auto-*-volte.xml` survives an update. The newer-binary rule in step 3 rebuilds the table once the download succeeds, but until then the old APNs apply, so a tester changing APNs should remove both files first.
- **The settings app can't reach the daemon during a blocking step.** The monitor thread does everything in turn, so a request waits out a list download or a radio cycle. The two long loops poll it themselves (section 8).
- **Radio cycles have no attempt cap.** Data re-attach cycles the radio every 5 minutes for as long as the internet interface stays down with LTE data service reported, as with a used-up plan. A stop signal that lands during a cycle slower than `start.sh`'s 20 s can leave the radio off.
- **The internet interface is found by its PPS type.** `type::cellular` for internet and `cellular_system` for `ims` was seen on the Classic only. A phone that types both `cellular` could have the DNS override and the re-attach check watch the `ims` PDN.
- **A second alert is still possible** on an incoming call if the network sends a second UPDATE, since `ims_rrm` clears the byte the patch uses (section 5).
- **A stored `sip-learned` shows as `sip-imsi` until the next start** when only the IMSI domain is known at start. A domain learned later doesn't switch it back; the next daemon start does.
- **The status file keeps the last call** after a call the automatic selection ignores, so the app can show an older call than the latest.
- **Deliberate shortcuts are marked** with a `ponytail:` comment in the code, naming the limit and the way out.

## 12. Document history

| Date | Builds covered | What was added |
|---|---|---|
| 2026-11-05 | 2.18 | First version, after the module split |
| 2026-11-06 | 2.19, 2.20 | The forced carrier reload, the radio reset limits |
| 2026-11-08 | 2.21 to 2.25 | Call preconditions, APN plans, IPv6 routes, the UDP switch, the tester scripts |
| 2026-12-05 | 2.26 to 2.50 | The `ims_rrm` patch table, the settings app, the switches, the stuck-hangup watchdog, mobile DNS, data re-attach, IMS without mobile data |
| 2026-12-17 | 2.51-79 to 2.51-126 | The radio off around the reload, the radio-on check, the registration retry patches, the renewal retry, netmon's lock, the weak-LTE fallback, the log snapshots, the modem recorder, Telekom DE closed |
| 2026-12-17 | 3.0.0-1 | Public edition: testers not named, private notes left out, contents and tables added |
