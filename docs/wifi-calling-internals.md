# How Wi-Fi calling works on BB10, and why

This document explains how Wi-Fi calling (VoWiFi) works on a BlackBerry 10 phone with this addon, and why. It describes version 3.0.0-1, whose code is test build 2.51-126 (2026-12-17). It is the companion of [volte-internals.md](volte-internals.md) and assumes that one has been read: the daemon's startup, the carrier profile, the `ims_rrm` patch table, routes, the health check and the settings app are explained there. This document only adds what Wi-Fi calling changes.

Build numbers such as 2.51-95 name the test build that brought a change. Testers are not named: "a tester" is someone who ran a test build on their own phone and network and sent a debug report. "The test Passport" is the developer's own phone.

### How sure each claim is

| Label | Meaning |
|---|---|
| **Tested** | Seen in a log from a phone: a tester's debug report or the test Passport. The phone and build are named |
| **Seen once** | Tested, but in a single sample |
| **Reported** | A tester's word, with no log read |
| **Traced** | Read from stock binaries by disassembly, not seen at runtime |
| **Inferred** | The most likely explanation, not proven |
| **Untested** | In the code, never run on a phone |

Unmarked statements describe what this repo's code does. Offsets in stock binaries are file offsets, not Ghidra addresses. Letters such as "patch T" are short names for patches, listed in [section 4.7](#47-the-ims_rrm-wi-fi-patches-patch_wifi-in-ims_patchc).

### Contents

1. [In short](#1-in-short): goal, status per carrier, the gateway and the tunnel
2. [The stock pieces](#2-how-wi-fi-calling-is-built-on-bb10-the-stock-pieces)
3. [The path end to end](#3-the-path-end-to-end-as-it-works-now): decision, startup, tunnel, registration, calls, back to LTE, off
4. [What was broken, and how each thing was fixed](#4-what-was-broken-and-how-each-thing-was-fixed)
5. [Daemon modules](#5-daemon-modules-for-wi-fi-calling)
6. [What has been proven on real phones](#6-what-has-been-proven-on-real-phones)
7. [Known limits and open problems](#7-known-limits-and-open-problems)
8. [Debugging a debug report](#8-debugging-a-testers-bundle)
9. [History](#9-history)

## 1. In short

**Goal.** Let the phone reach the operator's IMS voice and SMS services over Wi-Fi through its ePDG (Evolved Packet Data Gateway). This is Wi-Fi calling (VoWiFi). BB10 has every piece for it, but BlackBerry never turned it on for these carriers, and most pieces were broken.

**Status for 3.1.2**

| Carrier | Phone | Result |
|---|---|---|
| Koodo (Telus network, 302/220, carrier 679) | a tester's Passport | Works (tested in bundles from 2.51-68 on): registration over Wi-Fi, outgoing and incoming calls, incoming SMS, handover LTE to Wi-Fi and back, also with no cellular service at all. Open: every timed renewal of the registration is refused (also on LTE, `volte-internals.md` section 11) |
| Spark NZ (530/05, carrier 194) | a tester's Classic | Works since 2.51-95: registration over Wi-Fi (3 of 3 tunnels that stayed up), an incoming and an outgoing call over Wi-Fi (AMR-WB, audio both ways by packet count). On 2.51-123 the hand-backs to LTE registered there in 2 to 6 s. Until 2.51-123, leaving Wi-Fi could leave LTE IMS refused until a reboot (3.7) |
| Vodafone UA (255/01, carrier 339) | a tester's Passport | Works since 2.51-79 (2026-12-14): registration over Wi-Fi, outgoing calls over Wi-Fi with audio both ways (AMR-WB), the P-CSCF from the ePDG since 2.51-82, a tunnel up for 13 h with its IPsec rekey. No incoming call over Wi-Fi in a log |
| Vodafone IT (222/10, carrier 284) | the test Passport | Registers over Wi-Fi, handovers in 1 to 5 s. An outgoing call over Wi-Fi worked on 2.51-107 (2026-12-16) with two patches every carrier now has (4.7, patches V and W). Calls on the final form of those patches (2.51-110 on) and an incoming call over Wi-Fi are not tested yet. The test Passport has had no SIM since 2026-12-16 evening |
| T-Mobile Poland (260/02) | Passport | Registered before LTE came up. Calls in and out over Wi-Fi while on LTE and on GSM. After entering airplane mode, a fresh tunnel and IMS registration came up with the radio off, and calls worked in both directions. Tested on 3.0.0-35-debug |
| Beeline, MegaFon and MTS (Russia) | Passport, Z30 | Wi-Fi calling reported working. Incoming and outgoing Wi-Fi calls also recorded on Beeline and MegaFon |
| Vietnamobile (452/05, carrier 31994) | a tester's Classic | Needs the IPv4-only login (`45205 - ipv4`). Registered over Wi-Fi, also after Wi-Fi went off and came back, and an outgoing call over Wi-Fi connected with audio packets both ways. Tested on 3.1.1-4-debug. No incoming call over Wi-Fi in a log |
| Telekom Germany (262/01, carrier 235) and Orange Poland (260/03, carrier 149) | testers' phones | Wi-Fi calling reported working on 3.1.2 test builds. In logs so far: tunnels on both, and outgoing calls that rang on Telekom |
| Any other network | | Offered where the network's ePDG name resolves in DNS. Untested |

Passports and one Classic (Spark NZ) have run a tunnel. The network stack binary (`io-pkt-v6-hc`) is byte-identical on the two, and the crypto module was exercised on a Classic and a Q10 before.

Wi-Fi calling is off by default. The settings app shows a switch for it when a gateway is known for the SIM's network.

**The path of a call.** The daemon looks up the ePDG, loads its settings and starts the services listed in section 2. When Wi-Fi is ready, the rove manager within `ims_rrm` asks for a tunnel to the ePDG. The tunnel appears as `ipsecN`, and `cellular-control` binds the logical IMS interface, called an alias, to that tunnel. `ims_rrm` then registers with the operator's IMS over Wi-Fi. When Wi-Fi goes away and LTE is available, the alias moves to an LTE bearer and `ims_rrm` registers there.

### The gateway and the tunnel

The **ePDG** is the operator's entry point from Wi-Fi into its LTE packet core (EPC, Evolved Packet Core). In 3GPP terminology, ordinary Wi-Fi is *untrusted access* here. The carrier relies on the phone-to-ePDG tunnel to protect traffic across that access. The phone's ordinary Wi-Fi address is used on the outside of the tunnel. The operator assigns an inner IP address or prefix for the IMS connection, and the ePDG can tell the phone which **P-CSCF** (IMS SIP proxy) to contact through it. [3GPP TS 23.402, non-3GPP access](https://www.etsi.org/deliver/etsi_ts/123400_123499/123402/18.03.00_60/ts_123402v180300p.pdf), [RFC 7651, P-CSCF addresses in IKEv2](https://www.rfc-editor.org/rfc/rfc7651.html), [GSMA IR.51, IMS over Wi-Fi](https://www.gsma.com/newsroom/wp-content/uploads/IR.51-v3.01.pdf)

**IKEv2** (Internet Key Exchange version 2) sets up and manages the tunnel. **IPsec** (Internet Protocol Security) protects the packets that go through it. On BB10, `iked` handles IKEv2 and passes the negotiated SAs (Security Associations) to the network stack via **PF_KEY**, the operating system interface for managing IPsec keys and SAs. `io-pkt` then applies ESP (Encapsulating Security Payload) to the traffic. [RFC 7296, IKEv2](https://www.rfc-editor.org/rfc/rfc7296.html), [RFC 2367, PF_KEY](https://www.rfc-editor.org/rfc/rfc2367.html), [RFC 4303, ESP](https://www.rfc-editor.org/rfc/rfc4303.html)

1. **`IKE_SA_INIT` agrees on the cryptography.** The phone offers supported combinations of algorithms and the peers exchange Diffie–Hellman values and fresh random values called nonces. They derive keys for the IKE control channel, called the IKE SA. [RFC 7296, sections 1.2 and 2.14](https://www.rfc-editor.org/rfc/rfc7296.html)
2. **`IKE_AUTH` authenticates and configures the connection.** BB10 uses **EAP-AKA** (Extensible Authentication Protocol with Authentication and Key Agreement). The carrier sends a challenge, the SIM checks it and computes a response using the subscription key it holds, and the carrier verifies the response. The phone identifies the subscription with a **NAI** (Network Access Identifier). Its realm, the part after `@`, identifies the home network for authentication. The exchange establishes the first **Child SA**, which supplies an ESP SA in each direction for this tunnel. The same exchange can return the inner address and P-CSCF addresses. [RFC 7296, IKE_AUTH](https://www.rfc-editor.org/rfc/rfc7296.html), [RFC 4187, EAP-AKA](https://www.rfc-editor.org/rfc/rfc4187.html), [RFC 7542, NAI](https://www.rfc-editor.org/rfc/rfc7542.html), [RFC 7651, P-CSCF configuration](https://www.rfc-editor.org/rfc/rfc7651.html)
3. **ESP carries the traffic.** In tunnel mode, ESP wraps a complete inner IP packet in a new outer packet addressed to the ePDG. IKEv2 can later replace the SAs with fresh keys, an operation called *rekeying*. [RFC 4303, ESP tunnel mode](https://www.rfc-editor.org/rfc/rfc4303.html), [RFC 7296, CREATE_CHILD_SA and rekeying](https://www.rfc-editor.org/rfc/rfc7296.html)

The IMS login follows tunnel setup. In the logs, `Finished IKE_AUTH exchange` belongs to the ePDG login, `Session ID [1] has connected` reports the VPN session, and a `200 OK` to the SIP `REGISTER` confirms IMS registration. A `403` to that `REGISTER` can therefore show that the phone reached the IMS proxy and was refused even though the tunnel is up. The LTE path is in the [IMS and SIP overview](volte-internals.md#ims-and-the-volte-call-path).

## 2. How Wi-Fi calling is built on BB10 (the stock pieces)

### 2.1 The components

Terms used below: an **SA** (security association) is one direction of one IPsec connection, with its keys, held by the kernel; **ESP** is the IPsec packet format, and **NAT-T** wraps it in UDP port 4500 to cross a home router; a **PDN** is a mobile data connection to one APN (here the `ims` APN); a **P-CSCF** is the operator's SIP proxy, the first hop of every SIP message; the **NAI** is the identity `0<IMSI>@nai.epc.mnc<MNC>.mcc<MCC>.3gppnetwork.org` the phone gives in EAP-AKA; **IDi** and **IDr** are IKE's identity payloads of the phone and of the gateway.

| Component | Where | Role in Wi-Fi calling | State as shipped (for these carriers) |
|---|---|---|---|
| `cellular-control` (its CDS part) | system | Parses the `ims` service's `<EPDGConfiguration>` in the carrier profile. Runs two accesses for `ims`: `CA{ims}`, the LTE bearer, and `EA{ims}`, the ePDG. Creates the interworking aliases `alias0` to `alias15` and binds one to the LTE interface (`msmN`) or to the tunnel (`ipsecN`). Hands the ePDG settings to the rove manager, only when it loads the carrier config | Drops the whole ePDG block unless `SupportedService` is `true` (traced); stock `538.xml` (Verizon) ships `false`. Keeps a gateway only if it fits 31 characters (traced). Two alias bugs (section 4.3) |
| Rove manager | a thread of `ims_rrm` | Decides whether IMS uses LTE or Wi-Fi ("roving"), turns the ePDG settings into a VPN profile for `vpn_pps` (adapter `epdg`, owner `RoveMgr`), logs it in, and tells `ims_rrm`'s SIP stack which interface to use | Several bugs that only show outside Verizon: MCC and MNC swapped in two names, an IKE identity generated only for Verizon, login gates that never open after a Wi-Fi change (section 4.7) |
| `ims_rrm` SIP stack | `/radio/bin/ims_rrm` | Registers over whichever interface it is given; builds SIP's own IPsec (sec-agree) through `vpn_pps`'s `ims` adapter | Re-registers after a handover with a refresh that the networks seen reject or ignore; loses the "registered over Wi-Fi" report (section 4.7) |
| `vpn_pps` | `/base/usr/sbin/vpn_pps` | The VPN service: runs adapters, holds the IMS IPsec sessions of `ims_rrm` and the ePDG session | Started by the phone as `vpn_pps -p`, whose built-in adapter list (`iked ims anyconnect p2e niap`) leaves `epdg` out, so the ePDG profile gets `vpn_new: unknown adapter type`. Adapters load once, at start. Also drops the SIM's EAP-AKA answer (section 4.4) |
| ePDG adapter | `/base/usr/lib/libvpn_adapter_epdg.so.1` | Translates a `vpn_pps` session into `iked` commands and relays `iked`'s events | Built against older `vpn_pps` and `iked` interfaces: it crashes `vpn_pps` at the first login and talks to sockets and commands this `iked` no longer has (section 4.5). Verizon's Wi-Fi calling probably never shipped on this OS build (inferred) |
| `iked` | `/usr/sbin/iked` | IKEv2, EAP-AKA through the SIM, configuration payloads (inner address, P-CSCF), MOBIKE; writes the tunnel's SAs into the kernel | Works, but the adapter cannot start it (section 4.6) |
| `io-pkt-v6-hc` | the network stack | IPsec in the kernel: SAs, ESP, NAT-T, the crypto driver | Drops SIP's nested IPsec replies when the tunnel crosses a NAT, and its stock crypto driver overruns io-pkt's small stacks on the tunnel path (section 4.8). Holds 32 SAs (section 4.12) |
| DCA objects | `/pps/services/carrier_config/...` | `@epdg` gates rove-in; `@ims` lists the networks and IMS profiles; `@wfc` is read with the WFC profile | No DCA source ships `@epdg` (traced) |


### 2.2 How they connect

```
 carrier profile: ims service + <EPDGConfiguration>     DCA: @epdg, @ims (networks WIFI,LTE; profiles IR92,WFC), @wfc
                 |                                                   |
                 v                                                   v
   cellular-control (CDS) --- ePDG settings, at a config load ---> ims_rrm
     | CA{ims}: LTE ims PDN on msmN                                  |  rove manager (thread)
     | EA{ims}: the ePDG access                                      |  SIP/IMS client
     | binds aliasN -> msmN or ipsecN                                |  VPN profile, owner RoveMgr
     v                                                               v
   aliasN  <------------ SIP and RTP sockets of ims_rrm          vpn_pps (uid 49)
     |                                                               |  adapters: iked ims anyconnect p2e niap + epdg
     +-- msmN: LTE ims PDN                                           |  ims adapter: SIP's transport-mode SAs
     +-- ipsecN: the ePDG tunnel  <----- tunnel SAs (PF_KEY) ----- iked (IKEv2, EAP-AKA through the SIM)
            |
         io-pkt: ESP, NAT-T on UDP 4500, crypto driver; the tunnel's packets leave on bcm0 (Wi-Fi)
```

Two things in this picture explain most of the bugs:

- **The IMS address lives on the alias.** `aliasN` is a logical interface that gives IMS a consistent place to bind its sockets as the underlying path changes. On a handover, `cellular-control` re-binds it between `msmN` (LTE) and `ipsecN` (the tunnel). To preserve the IMS address, the phone asks to reuse the LTE address in the ePDG login (`private_ipv6_request`, `private_ipv6_override`). Vodafone UA keeps the /64 prefix (the first 64 bits of the IPv6 address) and picks its own interface ID. BB10 then uses the requested address in that prefix (tested). Telus kept the whole address (tested).
- **Protected SIP over Wi-Fi goes through two IPsec layers.** The outer tunnel runs from the phone to the ePDG and carries IMS traffic, including RTP audio. The inner layer runs from the phone to the P-CSCF and protects SIP signalling in transport mode. `ims_rrm` negotiates it via SIP `sec-agree` after the first `401` and installs the four SAs through `vpn_pps`'s `ims` adapter, as on LTE. The ePDG unwraps the outer packet and forwards the still-protected SIP packet toward the P-CSCF. [3GPP TS 33.203, IMS access security](https://www.etsi.org/deliver/etsi_ts/133200_133299/133203/18.00.00_60/ts_133203v180000p.pdf)

### 2.3 What the stock phone did with it

Nothing, for these carriers. The chain was configured only for Verizon (carrier 538), and even its stock profile ships `SupportedService` false. On the first try (2.51-5, Vodafone IT, 2026-12-05) `cellular-control` logged `eaInvalid: ePDG not supported`. Getting to the first tunnel took test builds 2.51-5 to 2.51-27, over two days; getting to a registration over Wi-Fi took until 2.51-64 on 2026-12-09.

One visible side effect: the DCA source files the daemon writes persist in `/var`, so after a reboot the stock `ims_rrm` reads them before root arrives and publishes `WiFiCalling_enabled` true, and the Wi-Fi calling icon can show before the daemon runs (seen on the test Passport, 2026-12-06; the cause is inferred). No tunnel can start then: the profile link is a path manager link, gone at boot, so `cellular-control` has no ePDG block until the daemon reloads it.

## 3. The path end to end, as it works now

### 3.1 Deciding whether Wi-Fi calling is on (`wifi_calling`, `wifi_epdg_gateway`)

`wifi_calling_decide()` sets `g_wifi_calling` during startup. The setting is on when the following conditions hold and logins are currently allowed:

- the switch file `data/wifi-calling` exists (global, not shipped, so off by default);
- a gateway is known for the SIM's network.

The gateway comes from DNS, as Android does it: `wifi_epdg_gateway_fqdn()` builds `epdg.epc.mnc<MNC>.mcc<MCC>.pub.3gppnetwork.org` (3GPP TS 23.003), padded to three digits. `wifi_epdg_gateway_refresh()` resolves it for IPv4 on a detached thread and stops waiting after 5 s, because `getaddrinfo` has no timeout and can block for a minute with no reachable DNS; while a timed-out lookup is still running, later calls use the cache instead of stacking threads. The answer is merged into `data/epdg-gw-<mcc>-<mnc>` (one IPv4 per line, at most 4): an answer that shares any address with the cache leaves the cache alone, so a load balancer returning a different subset each time does not rewrite the profile; otherwise the answer replaces it, sorted. An empty answer keeps the cache. Addresses in 127.0.0.0/8 and 0.0.0.0/8 are not counted, in an answer or in the cache: some networks publish the name with a placeholder (CoopVoce's, 222/53, resolves to 127.0.0.1), and counting it would offer the switch where there is no gateway (in the source since 2026-12-12, after test build 2.51-78; host-tested only). When the standard name gives no address, `wifi_epdg_gateway_refresh()` resolves the name `data/epdg-networks` lists for the SIM's MCC+MNC (lines `<MCC+MNC> <name> [pfs] [imei] [ipv4]`, `-` for no name, the words after it in any order: `pfs` for the rekey, 4.1, `imei` for the IMEI in the login, 4.6, and `ipv4` for an IPv4 address inside the tunnel, 4.5) the same way and merges its answer into the same cache; each lookup logs its own `EPDG_GW:` line, so a fallback shows as the standard name `-> none` followed by the listed name. The standard name always goes first: some names of the source are wrong, and the operator's own one is the safer. 117 networks have a name, each checked on 2026-12-19 to resolve while the network's own name did not. Source: the Samsung Galaxy S26 per-operator settings as collected in github.com/4plashy-disprized/pixel-ims-apn-tuner (MIT, commit 05b9c49); its MVNO-specific gateway names are not included. Host-tested only.

1. In `daemon_ready_wait()`, the daemon reads the cached gateway after the SIM and `carrier_mgr` waits. If Wi-Fi is the default interface and the switch is on, it can look up an uncached gateway while LTE is absent. Failed lookups retry after 60 s of waiting. Once the gateway is known, the Wi-Fi path logs `[BBE] READY_ON_WIFI` and starts IMS.
2. In `daemon_startup_run()`, the daemon refreshes the gateway after the ready wait if it has yet to complete a lookup. It logs `[BBE] EPDG_GW: <name> -> <addresses>` (or `-> none (kept <n> cached)`) and, when enabled, `[BBE] WIFI_CALLING: on`.

### 3.2 The DCA objects (`wifi_calling_write_dca()`, `ims_dca_write()`)

With Wi-Fi calling on, `ims_dca_write()` writes:

| Object | Content | Why |
|---|---|---|
| `@epdg` (`.../carrier_config/epdg/epdg`) | `Enabled:b:true`, `RoveIn_Restriction::none` | The rove manager's gate. A missing `RoveIn_Restriction` means `ir94_only`: video profiles only (traced) |
| `@ims` | `IMS_services` voice networks `"WIFI","LTE"`, `supported_networks` the same, `IMS_profilesV2` `"IR92","WFC"` | The order sets rove priorities, first is preferred. With `"LTE","WIFI"` `ims_rrm` logged `Ignoring RAN up switch` with the tunnel already up (tested, 2.51-28). The WFC profile is what makes `ims_rrm` publish `WiFiCalling_enabled` true; the user setting alone never did (tested, 2.51-15) |
| `@wfc` (`.../ims/wfc`) | `SIP_TLS:b:false`, `SRTP:b:false` | These switches control SIP over TLS (Transport Layer Security) and Secure RTP. The WFC profile makes `ims_rrm` read this object, whose defaults are on for the stock T-Mobile path (traced). The ePDG path uses IPsec for tunnel protection and SIP `sec-agree` for signalling |

With it off, `@epdg` is written `Enabled:b:false` if the file exists (a key left out may keep its old value in PPS), `@wfc` is deleted, and `@ims` lists LTE and IR92 only.

The rove manager also needs Wi-Fi above a signal threshold to rove in. The daemon writes none, so the stock defaults apply: -75 dBm for the rove-in gate, and -73 dBm for `RoveIn_RSSI` in the optional `Wifi_Thresholds` key of `@epdg` (traced; which one decides was not settled).

### 3.3 Startup, in order (`start_and_register()` in `daemon_startup.c`)

The steps of `volte-internals.md` section 3 run as before up to the DCA push. With Wi-Fi calling on, the rest is:

| Step | Code | Why here | Log |
|---|---|---|---|
| 0. Close a live tunnel | `ims_tunnel_close()` | Before anything stops `ims_rrm` (4.13) | `WIFI_TUNNEL: closed, Wi-Fi is off for a moment`, then `WIFI_TUNNEL: Wi-Fi back on` |
| 1. Load the io-pkt fix module | `wifi_epdg_vpn_natt_fix()` | Once per io-pkt, before any tunnel (4.8) | `NATT_FIX: on, stock crypto with own IVs`, or `already loaded` |
| 2. Repair, create and raise the aliases | `wifi_alias_repair()`, `wifi_alias_add_fib()` | `cellular-control` needs a usable alias for either access (4.3) | `ALIAS_CREATED`, `ALIAS_FIB_ADDED`, `ALIAS_REPAIRED`, `ALIAS_UP` |
| 3. Stop `ims_rrm`, then start it: `ims_service_start()` | see below | Before the reload: the ePDG settings reach only a rove manager that is already attached | |
| 3a. `vpn_pps` with the ePDG adapter, then our patched `iked` | `wifi_epdg_vpn_prepare()` | `ims_rrm` has to be stopped for this, since its IPsec sessions live in `vpn_pps` (4.4, 4.6) | `EPDG_ADAPTER: patched copy linked`, `VPN_PPS: restarted with epdg`, `IKED: stopped`, `IKED: started` (or `IKED: second try`) |
| 3b. Clear stale transport-mode SAs | `ims_ipsec_clear()` | Only while no `ims_rrm` runs (4.12) | `IPSEC_SA: <n> stale entries removed` |
| 3c. Clear the last run's P-CSCF routes, patch `ims_rrm` with its Wi-Fi sites, start it | `ims_routes_clear()`, `ims_patch_rrm_binary()` | (4.9, 4.7) | `IMS_ROUTE_CLEARED`, `IMS_RRM: patched` or `repaired` |
| 4. Wait 3 s | | For the new rove manager to attach to `cellular-control` | |
| 5. Reload the carrier config, always, with the radio off | `carrier_publish_reload()` | `cellular-control` configures the ePDG only on a config load. A plain apply would skip the reload if the before-LTE apply already used it (seen on Koodo, 2.51-70). The radio is off meanwhile, as without Wi-Fi calling (`volte-internals.md` 4.5), since 2.51-105: `ims_rrm` already runs here, so it loses its LTE registration for about 10 s and registers again (4 of 4 starts on the Passport). Since 3.1.1-4 only the second of the two loads has the ePDG. On Vietnamobile the tunnel was up between them; the second load closed it and set the ePDG up again within a second, `vpn_pps` still held the closing profile and refused the new one (`vpn_new` error 80), and every later login failed with "Profile not found" (3.1.1-4 on the same phone: one ePDG setup, tunnel up, IMS registered over Wi-Fi; one start) | `CARRIER_RELOAD: radio off meanwhile`, `RADIO_ON: after <n> s`, `CARRIER_RELOADED` |
| 6. Raise the aliases again | `wifi_alias_raise()` | The reload leaves them down, and `ims_rrm` on a down alias builds its SIP IPsec on a garbage address (4.3) | `ALIAS_UP: <n>` |
| 7. Wait up to 60 s for a registration | `ims_registration_wait()` | IMS can register on either access | `CONNECTED` or `NOT_CONNECTED` |

There is no `ims_rrm` restart after the reload, unlike the path with Wi-Fi calling off: a restart detaches the rove manager, and `cellular-control` hands it the ePDG settings again only at the next reload (tested, Vodafone IT, 2.51-7). Every later `ims_rrm` start with Wi-Fi calling on is followed by `ims_registration_configure_epdg()` (3 s, reload, raise), for the same reason: the `INCOMING_RETRY` path, every reconnect attempt and `wifi_calling_restart()`.

The VoLTE-off start and the "already connected" start (IMS registered and incoming ready, no `-r`) run none of these steps.

### 3.4 After the reload: IMS access and the tunnel

What follows is the stock chain with our patches. The log lines are `cellular-control`, rove manager (`rovemgr` buffer), `vpn_pps`, `iked` and `ims_rrm` slog lines, all collected by `volte-debug.sh`.

1. `cellular-control` parses the block (`ims: Access type CELLULAR and ePDG`) and configures the ePDG for the rove manager (`RmiConfigureEpdgConnection`, then `CMD_ROVE_EPDG_CONFIGURE_REQ`). The earlier `WifiAndCellular` setting held `EA{ims}` until `CA{ims}` connected. The `WifiOrCellular` setting in 3.1.0 lets the ePDG connect independently.
2. Where LTE is available, `cellular-control` can bring up the LTE `ims` PDN through an alias (`Bound: alias0 <~~~> msm0`, `CA{ims} ... +<Bearer Ready>`) and `ims_rrm` can register over LTE.
3. The rove manager builds the VPN profile (`load_vpn_profile: {"adapter":"epdg",...}`) and, with Wi-Fi up and its gates open, logs in (`Sent vpn_login`).
4. `vpn_pps` hands the login to the ePDG adapter, which configures `iked` (`set gwip ...`, `set gwreqidtype fqdn`, the proposals) and starts the session.
5. `iked` sends IKE_SA_INIT with the profile's proposals (`ike group/cipher/hash/prf: ...` per proposal), then IKE_AUTH with the NAI. The ePDG answers with an EAP-AKA challenge. The challenge goes `iked` → adapter (event socket) → `vpn_pps` → SIM, and the SIM's answer comes back the same way (`ike_assignAKAResponse`). `Finished IKE_AUTH exchange`.
6. `iked` writes the tunnel SAs; `vpn_pps` publishes `ipsecN` with the inner IPv6 address and the P-CSCF from the configuration payload (rove manager `Session ID [1] has connected`). The P-CSCF comes with the standard attributes only since our `iked` copy asks for them (4.6); before, `ims_rrm` had a P-CSCF over Wi-Fi only if it had registered on LTE first. The address is the LTE one when the gateway kept its /64, otherwise the gateway's own (4.6, patch K).
7. `cellular-control` binds the alias to the tunnel (`Bound: alias0 <~~~> ipsec2`, `ePDG net_if assoc true`) and releases the LTE `ims` PDN; the profile's `DisableCellularWhenConnected` is `true`. `qct_rrm` tells the modem that the next LTE request on the ims APN is a handover (`rim_vendor_epdg_set_handover_flag`, 3.7).

A race sits in steps 6 and 7 on every carrier (traced, not patched on purpose). About 10 ms after the network releases the LTE PDN, `cellular-control`'s bearer logic asks for the ims bearer on LTE again, before it has processed "ePDG connection up". Some gateways then delete the first tunnel (`Disconnected by the Gateway error=0x808b`), the LTE request is refused with ESM #54 (no PDN left to hand over), and the rove manager logs in a second time; that second tunnel gets a new prefix and stays (Spark NZ, every bad case read). Also normal on Spark: at each rove-in the access goes Established, Ended within 0.4 s, Establishing again, and one LTE request gets 0x60036 before the tunnel settles. A config key would stop the re-request (`<NoRetryOnNetworkInitiatedDeactivation>`, as Verizon's profile has), but it changes plain LTE behaviour for every Wi-Fi calling carrier, so the patches below make the second tunnel work instead.
8. The rove manager tells `ims_rrm` (`Wifi is ready for [ims]`, `interface up sent to IMS`); `ims_rrm`'s network monitor logs `route: ... WLAN`.

### 3.5 The registration over Wi-Fi

With patch 0x1fc032, `ims_rrm` answers the change of interface with a registration from scratch, not a refresh (4.7): `sip.secagree: Invalid state 4`, then `0`, then `2`. Four later patches make that registration go to the right place (4.7, patches N, P, T, U): the SIP sockets move to the new address, the address reader follows an alias that was destroyed and re-created, the P-CSCF list is filed under the access it belongs to, and the two or three address events of one move send one REGISTER, not three (Vodafone IT answered three with `491` and a 32 s wait). REGISTER, `401` with the P-CSCF's security parameters, SIP's IPsec SAs built on the alias's address (`createSAs`), then the protected REGISTER with `P-Access-Network-Info: IEEE-802.11n`, answered `200 OK` with `+g.3gpp.accesstype="wlan"` in the Contact. On Koodo this took about 1 s after `interface up sent to IMS` (tested, 2.51-73).

Then, in this order:

- rove manager: `Wifi IF has been registered for [ims]` (patch 0xf2ed4), `ePDG handover is complete`;
- `/pps/services/ims/status_public`: `status::connected`, `default_ran::WIFI`, which `ims_status_parse()` counts as registered (4.10);
- daemon: `[BBE] IMS_ROUTE_MOVED: msm0 to alias0` (or `to ipsec2` when the address was briefly on the tunnel only), and the P-CSCF routes are added again on the interface that now holds the address (4.9).

### 3.6 Calls and SMS over Wi-Fi

- **Outgoing:** the INVITE carries `P-Access-Network-Info: IEEE-802.11n` and, since 2.51-109, `Cellular-Network-Info: <last LTE cell>;cell-info-age=<seconds>` (4.7, patch V): without it Vodafone IT answered every call over the tunnel with `503` in about 45 ms. A call with SIP preconditions no longer waits for an LTE voice bearer, which a tunnel never gets (patch W): it ended with `580` after 8 s and the other phone never rang. The rove manager logs the call path `ims_wifi`.
- **Incoming:** on Koodo the P-CSCF opens a TCP connection to the phone's protected server port, inside the tunnel, and sends the INVITE (`NOTIFY_PHONE_INCOMING` in `ims_rrm`). The rove manager logs `Wifi on [ims] will not transition to BLOCKED`; the stock bug that roved the call out to LTE and lost it is patch 0xf2ed4. The answer goes out early (`183` with SDP while ringing, patch 0x1afb14 in `volte-internals.md` section 5, always on since 2.51-78); why is in [the Koodo report](<../reports/Calls dropped at answer on Koodo - the fix.md>).
- **Media:** RTP carries audio through the ePDG tunnel. The tunnel SA counters include all packets protected by that tunnel, including signalling. On Koodo they counted about 7,700 packets out and 5,900 in over two calls of about 150 s together, with 0 failed authentications (tested, 2.51-68). Calls over Wi-Fi with RTP both ways are also logged on Vodafone UA (2.51-79, 2.51-85), Spark NZ (2.51-95) and Vodafone IT (2.51-107, reported working). Audio quality was not otherwise reported.
- **A refusal over Wi-Fi does not count against the dial format** (since 2.51-100): the automatic selection used to take it as a refusal of the format, switch to the next one and restart `ims_rrm` with the tunnel up. It is now only logged.
- **Incoming SMS:** `MESSAGE` in, `200`, then the RP-ACK `MESSAGE` out, answered `202` (tested once over Wi-Fi with cellular switched off, Koodo, 2.51-69).
- **Outgoing SMS:** `ims_rrm` sends SMS over IMS only with the `sms-over-ims` switch (`volte-internals.md` section 5); otherwise it uses the CS network, which a phone with only Wi-Fi does not have (inferred). An outgoing SMS over Wi-Fi is not in any log read.

### 3.7 Back to LTE

When Wi-Fi goes away, `vpn_pps` logs the tunnel out (`vpn_force_logout`), the rove manager moves IMS to cellular (`Cellular for [ims] is now associated ... handover finished`), `cellular-control` brings up a new LTE `ims` PDN, usually with a new address and sometimes another P-CSCF, and `ims_rrm` registers from scratch there (patch 0x1fc032). On Koodo that took 4 s from the loss of Wi-Fi (seen once, 2.51-73). If it does not register, the health check restarts IMS after 60 s while Wi-Fi is not the default interface (4.11). Once, after the radio came back on and IMS moved from Wi-Fi to LTE, it was unregistered for 22 s and an incoming call came over 3G meanwhile (seen once, 2.51-76).

**ESM** (EPS Session Management, where EPS is the Evolved Packet System) is the LTE signalling that manages packet-data connections and bearers. Cause 54 means the network has no record of the PDN connection the phone asked to hand over. In this case it appears in the modem path as `0x60036`, before any SIP registration on the new LTE connection. [3GPP TS 24.301, section 6.5.1](https://www.etsi.org/deliver/etsi_ts/124300_124399/124301/18.07.00_60/ts_124301v180700p.pdf)

Up to 2.51-100 the return often stalled for a minute or more: `ims_rrm`'s SIP TCP transport stayed on the tunnel's address (`servertcp: setLocal(): unable to listen on [old]`, `Transport is not ready`), so no REGISTER left the phone (Spark NZ 2 of 3, Vodafone IT), and from an IPv6 tunnel to IPv4 LTE the Contact said `[::]` and the P-CSCF hung up. Section T fixes both (2.51-101 and 2.51-103), patch U sends one REGISTER per move (2.51-104), and patch P keeps the tunnel's P-CSCFs out of the LTE registration. On the Passport with Vodafone IT the return then took 1 to 2 s (tested, 2.51-108 to -110); on Spark NZ 2 to 6 s (2.51-123).

**The modem's handover flag (`daemon_handover_flag`, 2.51-123).**

- *What it is.* On a rove-in, `qct_rrm` tells the modem that the next LTE request on the ims APN is a handover (RIM vendor QMI service, message 0x1c).
- *Why it gets stuck.* `cellular-control` asks for the clear only after the LTE request of the hand-back has started, and `qct_rrm` applies the flag only to an idle bearer. So the clear is dropped and the flag stays until a reboot; radio off and on and a carrier reload keep it.
- *The symptom.* Every later fresh ims request goes out as a handover, and a network with no Wi-Fi PDN to hand over refuses it with ESM #54 (0x60036) on every retry (Spark NZ, after Wi-Fi was turned off). While LTE was stuck that way, turning Wi-Fi on again did not help: the rove manager never asked for a tunnel (`[WIFI_AP_SET]` without `REQUESTED`), so nothing roved back in (seen on Spark NZ and on Koodo).
- *Proof.* Reproduced on the Classic by setting the flag with the same message, and cleared the same way: the next retry connected (CoopVoce, 2026-12-17).
- *The fix.* The daemon clears the flag 30 s after the tunnel is gone (the hand-back's own request goes out about a second after the tunnel and must stay a handover), and once 30 s after its start; never while a tunnel is up. The clear runs in a child, `ims_manager --handover-flag-clear <ims APN>`, which loads the phone's QMI libraries (`/lib/libencdec.so`, `/radio/lib/libqmi_client_qmux.so`, `/lib/libqcci_ext.so`, `/radio/lib/libqmi_rim_vs.so`) and logs `HANDOVER_FLAG: set to 0 for APN ims (rc 0, resp 0)`, or `HANDOVER_FLAG: not cleared` on a failure, with no retry until the next tunnel. Up to 3.1.3 only the monitor loop did this, and it stands still while the daemon restarts IMS. From 3.1.4 the registration wait does it too (`while_registering()` in `daemon_startup.c`).
- *Seen stuck again.* Bouygues, 2026-12-28, 3.1.3-11: a tunnel lasted 2 s, the daemon restarted IMS 26 s later, before the clear was due, and every LTE `ims` request got #54 from 20:46:11 until the next tunnel at 20:51:06. The log shows the flag set once, at 20:45:51, and no clear.
- *Results.* On the Classic the child cleared the flag after an install and after a reboot, with IMS staying registered (tested). On Spark NZ (2.51-123) the start-time clear and the clears after three hand-backs all returned rc 0 and IMS stayed up. A stuck #54 has not recurred there since, so the clear has not yet been seen rescuing one.

After a Wi-Fi off and on with LTE still up, the rove manager logs in again by itself, thanks to patches 0x3156da and 0x3138e0 (tested, Vodafone IT, 2.51-39: `Sent vpn_login` after the reconnect; those logins then failed on the gateway-name bug that 0x315292 fixed in 2.51-40).

### 3.8 Turning it off

The settings app writes `knob=wifi-calling:0`; the daemon removes `data/wifi-calling` and restarts itself (`[BBE] KNOB: wifi-calling off`, `RESTARTING`), since only the start sets up or removes the adapter, the aliases and the reload, in that order. On the new start `wifi_calling_decide()` returns off, and:

- the DCA objects go back as in 3.2;
- `carrier_profile_set_epdg()` sets an existing block's `SupportedService` to `false`, which makes `cellular-control` drop it (4.1);
- `vpn_pps_drop_epdg()` stops our `vpn_pps` and `iked`, removes the `"owner":"RoveMgr"` lines from `/var/etc/netsecure/vpn_pps.conf`, and starts the stock `vpn_pps` if none runs (`VPN_PPS: ePDG profile removed`, `VPN_PPS: stock adapters back`);
- `ims_rrm` gets its Wi-Fi sites back to stock bytes, so it is the 2.50 binary plus the always-on patches.

The io-pkt module stays loaded until the next reboot: io-pkt cannot unload modules, so its hook and its crypto change remain (harmless without a tunnel, inferred).

## 4. What was broken, and how each thing was fixed

### 4.1 The carrier profile (`carrier_profile`, `carrier_publish`)

**`SupportedService` false.** Symptom: `eaInvalid: ePDG not supported`, `WiFiCalling_enabled` 0. Cause: `cellular-control` passes the ePDG settings on only when the block's `SupportedService` is parsed and `true` and `AccessConfiguration` is parsed (`construct_request_load_service_tlv`, traced). Fix: the block says `true`. Tested (Vodafone IT, 2.51-6).

**`SupportedService` true with Wi-Fi calling off.** Symptom: VoLTE stopped registering on Koodo with the switch off (2.51-43). Cause: with an ePDG block, `cellular-control` runs the `ims` service through an interworking alias even when Wi-Fi calling is not used, and the aliases fail on first use (4.3), which only the Wi-Fi code repairs. Fix: every `carrier_publish_apply()` calls `carrier_profile_set_epdg()`: with Wi-Fi calling on, the `ims` service gets exactly one block, the generic one; with it off, an existing block's `SupportedService` becomes `false` and nothing is added. A hand-written profile is edited the same way, and saved only when something changed. Tested: VoLTE registers with the switch off on Vodafone UA (2.51-44) and Koodo (2.51-68).

**The gateway as an IP address.** Symptom: `create_vpn_session: [ERROR] incomplete VPN profile`. Cause: `cellular-control` keeps a `<gwIp>` only if it fits 31 characters; the 3GPP name is 42, so it was dropped silently, and the rove manager calls a profile with some fields but no gateway incomplete (traced). Fix: the daemon resolves the name itself and writes up to four `<gwIp>` entries with IPv4 addresses (3.1). Tested (Vodafone IT, 2.51-7).

**One generic block for every carrier.** The block is `k_epdg_template` in `carrier_profile.c`, the hand-written Koodo block that carried the first Wi-Fi calls. Each field:

| Field | Value | Why |
|---|---|---|
| `IDR` | `aW1z` | The gateway ID `iked` asks for, base64 of `ims`; this `iked` base64-decodes IDs (tested, 2.51-21) |
| `AccessConfiguration` | `WifiOrCellular` | Either access can start independently |
| `AddressContinuity`, `DisableCellularWhenConnected` | `true` | Keep the IMS address across the handover; drop the LTE bearer once the tunnel serves IMS |
| `routingDomain`, `gwAuth`, `gwLabel`, `gwPerimeter` | `epdg`, `pki`, `rim_trusted`, `global` | `pki`, `rim_trusted` and `global` are the rove manager's own defaults (traced) |
| `gwReqIdType` | `fqdn` | The requested IDr as a name, as Android does |
| `localAuth`, `localIdType` | `eap_aka`, `rfc822` | EAP-AKA with the NAI as IDi |
| `epdgType` | `verizon-cisco` | The only type the adapter accepts (`epdg_profile_validate`, traced). It also makes the adapter tell `iked` not to check the gateway's certificate |
| 12 `ikeProposals`, 4 `ipsecProposals` | AES-256/128, SHA-256/SHA-1, DH 14 first, then DH 2 and 5 | See below |

A **proposal** is a combination of algorithms the peer can accept as a unit. The IKE proposals govern the IKE control channel, and the IPsec proposals govern ESP for the tunnel traffic. In the IKE log's `group/cipher/hash/prf` tuple, the DH (Diffie–Hellman) group selects the parameters for the key exchange, the cipher encrypts messages, the hash field selects the integrity algorithm, and the PRF (pseudorandom function) derives key material. AES-128 and AES-256 indicate the cipher's key length in bits. A `NO_PROPOSAL_CHOSEN` in `IKE_SA_INIT` means the gateway rejected the offered IKE combinations before SIM authentication. [RFC 7296, algorithm negotiation](https://www.rfc-editor.org/rfc/rfc7296.html)

The proposals are limited by `cellular-control`'s parser, not by `iked`: cipher only `aes-128` or `aes-256`, hash and PRF `sha1` or else SHA-256, DH groups 1, 2, 5, 14 and 19 to 26 (traced). `iked` sends every entry as its own proposal in one IKE_SA_INIT, about 44 bytes each, with no fragmentation, so the list stays at 16 or fewer. The key exchange uses the first entry's group, DH 14; `iked` retries with the group a gateway asks for (`INVALID_KE_PAYLOAD`, traced, not seen on a phone). Against a public scan of ePDGs (vowifi.mobileatlas.eu, 2026-12-10) the list covers about 94% of gateway and network pairs; entry 4, AES-128 with SHA-1 integrity and a SHA-256 PRF, is what Telus picks. In the one log read with this list, `iked` listed 8 proposals, the first eight in order, and Telus answered in 0.2 s (seen once, Koodo, 2.51-75).

**PFS on the rekey.** For a network that `data/epdg-networks` marks with `pfs`, and only with Wi-Fi calling on, the block gets `pfsFlag` true, DH 14 on every IPsec proposal (`iked` refuses PFS when a proposal names no group) and `ipseclt` 7200, and `carrier_publish_apply()` logs `EPDG_PFS: on for <MCC+MNC>` once per daemon start. The list decides (before it, 302/220 was hard-wired in `carrier_publish.c`) and marks 57 networks. Telus (302/220, also Koodo) is the proven one: its ePDG answered a rekey without a key exchange with `NO_PROPOSAL_CHOSEN` and the tunnel ended every 2 h 42 min; with PFS the first rekey succeeded on a Koodo phone (3.0.0-4, with a 600 s test lifetime). MTS RU (25001) is marked for the same refusal: iked error 0x80a5 at the first rekey, tunnels ended after 9721 and 9724 s (3.0.0-27, PFS not yet seen on a phone there). The other 55 come from Samsung's per-operator settings and are untested here.

Hand-written per-carrier ePDG blocks and the `data/epdg-<id>` files of earlier builds are gone since 2.51-75; a hand-written profile's own block is replaced while Wi-Fi calling is on.

**The gateway cache.** `data/epdg-gw-<mcc>-<mnc>` is read by `carrier_publish_apply()` at every apply, and by `wifi_calling_offered()` for the settings app. On 2026-12-11 Telus answered 207.219.233.33 on every recorded lookup but one, which gave 205.206.160.112; the profile got it, but `iked` still logged in to the old address (seen once, 2.51-75, cause not looked at).

### 4.2 Start order and the ePDG configure

`cellular-control` hands the ePDG settings to the rove manager only when it loads the carrier config, and the rove manager is a thread of `ims_rrm`. So:

- A reload before the `ims_rrm` restart configures a rove manager that is about to die (tested, Vodafone IT, 2.51-13); hence restart, 3 s, reload (3.3).
- Any later `ims_rrm` restart without a reload leaves Wi-Fi calling dead while LTE IMS looks healthy: rove manager `No ePDG conn info for [ims]`, `EA{ims} [UNINITIALIZED]`. Seen on Koodo when the reconnect path restarted `ims_rrm` after a crash (2.51-68), and when an install with no LTE had already spent the start's one reload (2.51-70). Fixed by `ims_registration_configure_epdg()` after every start (2.51-69) and by `carrier_publish_reload()` in the startup (2.51-71). The startup fix is tested (Koodo, 2.51-71: `CARRIER_RELOADED` after the `ims_rrm` start); the reload after a reconnect has not been seen in a log.
- Each reload drops mobile data for a few seconds, so the Wi-Fi restarts are not done during a call and back off (4.11).

### 4.3 The interworking aliases (`wifi_alias`)

`cellular-control` uses `alias0` to `alias15` in FIB 15 (its routing table), binding one to `msmN` or `ipsecN`. Three stock faults:

**Fresh aliases fail on first use.** Symptom: `createInterworkingIf: Created interworking IFN(aliasN), index 0`, then `Get interworking IFN(aliasN) index failed` for all 16, then `Connect BR(n) ... failed (-6)`: no LTE IMS bearer, the ePDG on hold forever. Seen on 4 of 4 fresh starts (Vodafone IT twice, Koodo, Vodafone UA). Cause: `createInterworkingIf` reads the new alias's index before its own setup adds it to FIB 15; the failed attempt leaves the aliases in FIB 15, so the next attempt works (inferred from that order, not read). Fix: `wifi_alias_repair()` creates missing aliases with `ifconfig aliasN create` and `addfib 15`, and `wifi_alias_add_fib()` adds any alias missing from FIB 15. Tested: first-try `index 59` on the test phone (2.51-47).

**An alias with an input and no output.** Symptom: `SuConfigureInterworkingIf: [CRITICAL] bind IFI(37) to interworking IFN(alias0) failed (File exists)`, the LTE IMS bearer never connects. Cause: a tunnel teardown racing a re-bind; io-pkt's alias detach clears the output without checking which child left (traced). The state survives reloads and reinstalls. Fix: `wifi_alias_repair()` parses `ifconfig -v -a` (`wifi_alias_scan()`), and drops the inputs of an alias without output (`ifconfig aliasN -aliasif <input> in`) only when two scans a second apart agree, since `ifconfig` reads output and inputs with separate calls. Logs `ALIAS_REPAIRED: alias0 had input msm0 and no output`. Tested (Vodafone IT, 2.51-32).

**Aliases left down.** Symptom: after the `401`, `createSAs` on a garbage local address (`68.129.0.92` instead of the alias's, on the test phone), the protected REGISTER never answered, `ims_rrm` stuck in Registering until a restart. Cause: `cellular-control` never marks an alias up, and `ims_rrm`'s `getLocalAddress` skips interfaces without `IFF_UP` (traced). The SIP stack itself sends fine on a down alias. Fixes: `ifconfig aliasN up` for every alias (`ALIAS_UP: <n>`) in the repair, after every reload (`wifi_alias_raise()`, which only raises, since `cellular-control` is re-binding at that moment), and in the monitor; plus `ims_rrm` patch 0x25692a, which makes `getLocalAddress` ignore `IFF_UP` (untested). The raise is racy: on Vodafone UA `cellular-control` downed `alias0` seconds after the startup raise, and IMS waited for the 60 s monitor check and a restart (seen once, 2.51-64). That is what 0x25692a is for; the raise calls stay until a phone confirms it.

While IMS is unregistered with Wi-Fi calling on, the monitor runs the full repair every 60 s, and a repair triggers `WIFI_CALLING_RESTART: interworking alias repaired`, since `cellular-control` does not retry a failed bind.

### 4.4 `vpn_pps` (`wifi_epdg_vpn`, `wifi_patches`)

**The adapter list.** Adapters load once, at start, from `-a`, and the phone's `vpn_pps -p` leaves `epdg` out. Fix: `vpn_pps_add_epdg()` restarts it with `-a "iked ims anyconnect p2e niap epdg"`:

- `ims_rrm` is stopped first, since its IPsec sessions live in `vpn_pps`; user VPNs drop for the restart.
- `iked` is stopped too: an `iked` left from the old `vpn_pps` keeps its event socket, and the new adapter then fails to load (seen on Vodafone UA, 2.51-53; the stop works, 2.51-54).
- It waits for `/pps/services/vpn/status` to disappear, which marks the old process fully gone.
- The new one must still run 3 s later. Its pid goes to `/var/tmp/bb10-volte/vpn_pps.pid`, so later starts leave it alone. A pid file older than `init/ims_manager` means an install since then, and the old adapter patches are still loaded, so it is restarted once (tested, Vodafone UA, 2.51-53). The file also holds the login settings it was started with (1 `imei` or `imeisv`, 2 `ipv4`, 4 `imeisv`): the first is in the running `iked`, the second in the loaded adapter, so a SIM of a network with other settings restarts both (`VPN_PPS: other login settings`, 3.0.0-27). Before, a SIM swap without a reboot kept the old network's settings.
- If it does not stay up, the stock list is started again and `data/vpn-pps-epdg-failed` stops further attempts until the next install (the marker counts only when it is at least as new as the daemon binary). The phone is never left without `vpn_pps` by design; `VPN_PPS: down, a reboot restores it` is the one case where even the stock start failed.

**Who it runs as.** `on -d -u 49:0,<the stock process's groups> -A nonroot,allow`. Each part was a failed build: as root, `csm_service_initialize 89` (authman only lets uid 49 register `vpn_pps`'s service); with gid 49 it cannot exec the binary (`root:nto`, mode 0750); without the stock supplementary groups `certmgr_Init` fails with `EACCES`; with `inherit`, `iked` inherited the abilities `vpn_pps` denies after loading its adapters (2.51-9 to 2.51-14). The group list was read on a Passport; other models were not checked. All non-root abilities are allowed, more than stock (a `ponytail:` in the code). Output of `on`, `vpn_pps` and `iked` goes to `/var/tmp/bb10-volte/vpn-start.log`; after a failed start its tail goes to the daemon log (`VPN_PPS: start output: ...`).

**At boot.** The boot hook starts the daemon with real group 32 and effective group 0, and with that mix `on -u` refused to switch users, so every boot start of `vpn_pps` and `iked` failed silently. `main()` now sets the real group to the effective one (`[BBE] REAL_GID: 32 to 0 ok`). Tested by a reboot (test Passport, 2.51-38).

**The patched copies.** `wifi_patches_link_epdg_adapter()` patches `/base/usr/lib/libvpn_adapter_epdg.so.1` (58864 bytes) into `init/libvpn_adapter_epdg_g.so`, trusts it and links it at `/usr/lib/libvpn_adapter_epdg_g.so`, because `vpn_pps` loads a `_g` ("debug") adapter instead of the stock one when it is a regular file newer than the stock (traced). The link is gone after a reboot, so this runs before each epdg start; no patched adapter, no epdg. `wifi_patches_vpn_pps_binary()` writes `init/vpn_pps` the same way from `/base/usr/sbin/vpn_pps` (427512 bytes); the epdg start uses it, the stock list the system binary. Trust (`pathtrust`) holds for an inode until reboot, so both are rewritten and trusted before each use. A different build size or unexpected bytes log `EPDG_ADAPTER: unknown build` or `VPN_PPS_BIN: unknown build`.

| `vpn_pps` site | Change | Why | Status |
|---|---|---|---|
| 0x3bd72 | `cbz` → `cbnz` in `vpn_uicc_event` | The decoder returns a length on success, which was taken as failure: the SIM's EAP-AKA answer never reached `iked` | Tested: first tunnel (Vodafone IT, 2.51-27) |
| 0x414ba | No `"rtprio":"none"` for the tunnel | io-pkt routes alias traffic twice, once on the alias and once on its child, so `ipsecN` needs its own default route; with that key `net_pps` added none: `No route to host` | Tested (2.51-32). Every VPN this copy runs gets a normal-priority default; it only runs while Wi-Fi calling is on |

**The saved profile.** `vpn_pps` saves the rove manager's profile in `vpn_pps.conf` as it exits, and a `vpn_pps` without the epdg adapter exits at start on it (`Adapter type 0 not implemented`, `profile_mgr_initialize 22`) and is not restarted: no VPNs and no IMS IPsec until the daemon acts (tested, 2026-12-06). It rewrites the file without the profile on the way out, so the next start works. Hence the off path in 3.8. The file is replaced whole (temp file and rename) and given back its owner and mode, re-read after `vpn_pps` stopped, and never rewritten from a read that filled the buffer (65536 bytes), which may hold the user's own VPN profiles. `volte-cleanup.sh` does the same in its `--- VPN service` step.

### 4.5 The epdg adapter patches (`epdg_adapter_patches[]` in `wifi_patches.c`)

All `PATCH_ALWAYS` in the adapter copy, all tested by the tunnels on Vodafone IT, Vodafone UA and Telus. Most rewrite log strings that can no longer be printed, to hold new paths or code.

The build in brackets is the one that added the fix.

| Sites | Change | Why |
|---|---|---|
| 0x33e6, 0x33f6, 0x3406, 0x3416 | `epdg_adapter_get_capabilities` fills today's struct | It filled an older layout missing two words; `vpn_pps` read the interface list pointer from flag bytes and crashed at the first login (2.51-18) |
| 0x9a58 | `session_create` takes its output pointer from the 5th argument | Same drift; every login refused (2.51-19) |
| 0xa949, 0xa959, 0x3ac4, 0x3acc | Commands go to `/var/etc/netsecure/.iked.sock` | The adapter sent to `/tmp/iked.sock`; a path manager link does not work for a socket (2.51-20) |
| 0xc279, 0xc289 | The fourth `verizon-cisco` flag command becomes a repeat of the third | This `iked` rejects `set avoidrekeyconflict4718flag 1` (2.51-22) |
| 0xa97d, 0xa98d, 0xa99d, 0x38d0 | Listen on `/var/etc/netsecure/.vpn_pps_epdg_event.sock` | Where `iked` sends the adapter's events; the EAP-AKA challenge went nowhere (2.51-24) |
| 0xb4ec to 0xb54c (13 entries) | Error code "no error" 34 becomes 27 | This `vpn_pps` numbers it 27 and its string table ends there; reporting 34 crashed it on the EAP-AKA event (2.51-25) |
| 0xad9c, 0xadac, 0xadbc, 0xaede, 0xaeee, 0xaefe, 0x4044, 0x42e8 | AKA commands sent as `vpn_request\nvpn_retrieveAKAChallenge` and `vpn_response\nvpn_assignAKAResponse` | This `iked` takes them only as sub-commands (2.51-26) |
| 0x477a, 0xa9ac | The status report hands `vpn_pps` the net_config struct shifted by 4 bytes | Old layout again: `save_net_config: no private ips in net_config`, no inner address (2.51-28) |
| 0x8a20 | The default gateway ID type points at an empty string | With `gwAuth pki` the adapter sent `set gwidtype ipv4`, and `iked` then wants the IDr to be the gateway's IPv4 address unless a certificate comes with it; Vodafone UA answered otherwise: `authentication IDR and data mismatch`, 8127. The block still runs, since a later block reads its table; skipping it crashed `vpn_pps` in 2.51-55, core-confirmed (2.51-56) |
| 0x369c | Always take the "IKED exists" path at load | With no `iked` found the adapter launches one, which fails with `EPERM`, and then never opens its event socket. It also failed to see the daemon's `iked` on Vodafone UA (cause open) (2.51-55) |
| 0x6bea | `private_ipv6_override` may carry any prefix up to /128 | `ims_rrm` sends the bearer address with its /64 (4.7); a rejected attribute drops the whole profile update, the login went out with no address request, and Vodafone UA handed out a new prefix (2.51-59) |
| 0x879a, 0x87a4 | Always ask the ePDG for an IPv6 P-CSCF (`set pcscf6 none`) | The adapter asked only when the profile had no `private_ipv6_request`, so never on a handover from LTE, and for IPv4 since our profile leaves `ipv6flag` unset. On Spark NZ Wi-Fi was taken before any LTE registration and `ims_rrm` stayed at `Locating P-CSCF` over a working tunnel (2.51-80) |
| 0x874a (with 0x87a4 left stock) | Ask the gateway for an IPv4 inner address and an IPv4 P-CSCF: no `set ipv6flag 1`, and `set pcscf4 none` | A test for a network whose `ims` APN is IPv4. Beeline RU's gateway answers the SIM's EAP-AKA answer with `INTERNAL_ADDRESS_FAILURE` (notify 36) while the login asks for IPv6 only (3.0.0-14-debug) | Only for networks with the word `ipv4` in `data/epdg-networks` (Beeline RU, 3.0.0-16; MegaFon RU, 3.0.0-27; T-Mobile PL as a test, 3.0.0-34: its gateway refuses the IPv6 login with a bare `AUTHENTICATION_FAILED` after a correct EAP answer whatever device identity is sent, and its `ims` APN on LTE is IPv4). Works on Beeline RU: registration and calls over an IPv4 tunnel, with the phone's own Wi-Fi traffic unaffected |

### 4.6 `iked`

**Our copy.** Since 2.51-80 the daemon starts a patched copy of `/usr/sbin/iked` (729520 bytes, `iked_patches[]` in `wifi_patches.c`, written and trusted like the other copies) in place of the stock one. What it changes:

| Change | Why | Status |
|---|---|---|
| The P-CSCF is asked for and read as the standard attributes `P_CSCF_IP4_ADDRESS` (20) and `P_CSCF_IP6_ADDRESS` (21, 16 bytes), and handed on as the bare address | Stock `iked` used the private attributes 0x4005 and 0x4006 (IPv6 as 17 bytes with a prefix length), which RFC 7651 ePDGs ignore | Tested: Vodafone UA's ePDG answered with both P-CSCFs and IMS registered over the tunnel (2.51-82); Spark NZ too (`PCSCF 6 address encoding`, 2.51-83) |
| The private-range checks are gone from the request builder, the reply getter, the attribute list and the CP payload encoder | Each refused types 20 and 21 in turn: `Cannot set request for private CP PCSCF_ADDR_V6` dropped the login (2.51-80), then the encoder failed IKE_AUTH silently, `Ignoring error 0x8002` and a 30 s timeout (2.51-81, Spark NZ and Vodafone UA) | Tested (2.51-82). The list free routine still frees values only for private types, so a type-20/21 reply value (4 to 16 bytes) leaks once per login |
| `private_ipv6_override` is applied only when the gateway assigned the same /64 (patch K: a helper at 0xa7668 called from the three places that copied it; the log lines before them now print the assigned address, `gateway assigned [...]`) | Right for a handover, where the /64 is kept; but when the LTE PDN is already gone at the login (the race in 3.4) the gateway assigns another prefix, and packets from the old address got no answer: a second tunnel stayed up with every REGISTER unanswered (Spark NZ, 2 of 2 on 2.51-91) | Tested with patch N: the second tunnel with a new prefix registers (Spark NZ, 3 of 3 on 2.51-95) |
| IKEv2 nonces are 32 bytes instead of 64 (0x5577c: the length a new session takes from the policy, now the constant 32) | Beeline RU's gateways drop an `IKE_SA_INIT` that carries a 64-byte nonce without any answer, and answer the same offer with 32 or 48 bytes; on the phone that showed as `Session timeout` on every login (3.0.0-1). MegaFon and Telus answer both lengths. 32 bytes is what Android and strongSwan send | Always (3.0.0-13; 3.0.0-11 and -12 patched the IKEv1 default at 0x6cb20 instead and still sent 64 bytes). The gateway's behaviour is shown with probes from a PC; the patch is not yet seen on a phone: the first packet must log as 740 bytes instead of 772 |
| For a network marked `imei` in `data/epdg-networks`, every IKE_AUTH request that carries an EAP payload also carries a Notify of type 41101 (DEVICE_IDENTITY, TS 24.302 8.2.9.2) with the phone's IMEI (`00 09 01` and the 15 digits as BCD). The builder's call that writes the EAP payload's length (0x4043c) goes to new code at 0x9c57c, over an EAP-FAST debug format string cut to empty; it makes that call, then appends the notify through `iked`'s own notify encoder (0x44ce8) when the EAP payload is the last one and links the two. The daemon reads the IMEI from `/pps/services/private/deviceproperties` (`IMEI::` and exactly 15 digits) and writes its 11 data bytes into the copy; that copy is then mode 0750 root:0 (`iked` runs as 49:0), because it holds the IMEI, and the log says only `IKED_IMEI: on for <MCC+MNC>` | Beeline RU's modem profiles and Samsung's per-operator settings both send the IMEI there, and Beeline admits listed devices only; T-Mobile PL is marked as a test of its unexplained refusal. An ePDG that did not ask for it must ignore a status notify it does not expect (RFC 7296 3.10.1). The debug report masks the IMEI bytes (`volte-debug.sh`) | Emulated with the real encoder (`re/tools/imei/emu.py`), works on Beeline RU; marked networks only: Beeline RU, MegaFon RU and, as a test, T-Mobile PL. MegaFon RU ended 15 of 15 logins with an EAP failure (0x80fb) without `imei` and `ipv4`, and let in the one that had both, left over from a Beeline SIM; which of the two it wants is not separated |
| For a network marked `imeisv` instead, the same notify carries the IMEISV (`00 09 02`, the IMEI's first 14 digits and the two-digit software version number, SVN, as 8 BCD bytes). The SVN is the one `qct_rrm` gives the modem at start (`ru_GetSvnNum`, radio 10.3.3 file 0x6dadc): the number after the comma on the line of `/radio/etc/sv.numbers` that holds the `HardwareID` of `/pps/system/nvram/deviceinfo` (20 on a Passport, `HWID 0x87002c0a found svn 20`). Without it the IMEI goes out (`IKED_IMEI: no SVN found, IMEI instead of IMEISV`); with it the log says `IKED_IMEI: IMEISV for <MCC+MNC>` | T-Mobile PL's gateway asks for the identity in its first IKE_AUTH answer, with type 2 (`DEVICE_IDENTITY` notify, data `00 01 02`), and refused the login with `AUTHENTICATION_FAILED` after a good SIM answer both with no identity (3.0.0-3) and with the IMEI (3.0.0-32). Android's Iwlan sends the IMEISV whenever the SVN is known, the IMEI otherwise (`Ike3gppDeviceIdentityUtils`, AOSP), with the same BCD layout. No other gateway seen has asked | T-Mobile PL only (3.0.0-33). Not on a phone; whether the refusal was about the identity type is not known |

**Who starts it.** The adapter spawns `iked -F -v3` only when none runs, and from `vpn_pps` that spawn fails with `EPERM`, most likely because of the ability `vpn_pps` denies and locks after start (inferred). `start_iked()` starts it as the same user (`on -d -u 49:0,... -A nonroot,allow /usr/sbin/iked -F -v3`) after `vpn_pps`, and the adapter attaches (`IKED exists`). It is started once per `ims_rrm` start; if it dies, nothing starts another until the next `ims_service_start()` (a `ponytail:` in the code). A start that fails gets one more try 5 s later (`IKED: second try`, since 2.51-81: right after an install on Vodafone UA the new `iked` was gone within 2 s with no output, and Wi-Fi calling stayed down until a reboot). Logs `IKED: started`, `IKED: exited at start` plus the output tail.

**Proposals.** See 4.1. Their hash and PRF pass through `ims_rrm`, which needs patch 0x316614 to send SHA-256 (4.7).

### 4.7 The `ims_rrm` Wi-Fi patches (`PATCH_WIFI` in `ims_patch.c`)

`PATCH_WIFI` sites are applied only when `g_wifi_calling` is set and are reverted to stock bytes otherwise, so with Wi-Fi calling off `ims_rrm` is the 2.50 binary plus the always-on patches (since 2026-12-11; earlier builds applied most of them always). The engine and its checks are in `volte-internals.md` section 5.

| Sites | What it changes | Why | Status |
|---|---|---|---|
| 0x315318 | NAI realm: MCC and MNC arguments in the right order | `generate_nai_id` wrote `mnc<MCC>.mcc<MNC>`, so the EAP identity's realm was wrong | Tested (Vodafone IT, 2.51-9) |
| 0x315292 | ePDG gateway name: same swap fixed | After any Wi-Fi change the rove manager rewrites the gateway with the 3GPP name; swapped, it resolved to 127.0.0.1 and every login ended `Not connected` | In since 2.51-40; the corrected name in a login was not checked in a log |
| 0x30d954 | The ePDG configure also marks Wi-Fi connected | The rove manager logs in only with both "Wi-Fi connected" and "ePDG enabled"; the first was set only by a Wi-Fi connect after the configure, and our reload always comes with Wi-Fi already up | Tested (2.51-16: `Sent vpn_login`) |
| 0x3156da | Every Wi-Fi change asks `vpn_pps` for a session update | The "Wi-Fi AP set" bit comes back only with such an answer, and for a non-Verizon identity none was asked: no login after a Wi-Fi reconnect | Tested (2.51-32: `Set AP_SET TRUE` after Wi-Fi came back) |
| 0x3138e0 | The retry count goes back to 10 on connect | The logout at Wi-Fi loss reported `Not connected`, counted as a failed last retry; neither side asked for a tunnel again | Tested (2.51-34). Ten real failures still end with nothing to restart the request |
| 0xc5768 | Wi-Fi goes through the same interface compare as LTE in `ifcSwitch` | After a `403` over Wi-Fi, `ims_rrm` re-sent REGISTER every 0.66 s without end (Vodafone IT, 2.51-34) | Partly confirmed (2.51-40: no storm in 3.5 min, but no `403` came over the tunnel in that run) |
| 0x3179b2 | No rove-in on plain Wi-Fi for a service without an ePDG | Before the reload, the rove manager registered `bcm0` itself and dropped the LTE REGISTER in progress (Vodafone UA, 2.51-44) | In since 2.51-46; its effect not checked in a log |
| 0x25692a | `getLocalAddress` ignores `IFF_UP` | Down aliases (4.3) | Untested |
| 0x3155e8 (helper at 0x315448), 0x313832 | While the rove manager waits to log in again after a dropped tunnel, a new LTE address goes into the VPN profile, and the wait is 5 s instead of 2 s | The update was skipped (`Updating VPN profile details skipped, since session already connecting/connected`): the "VPN requested" flag stays set during the wait. The login then asked for the old address. Koodo refuses it (notify 36). MTS RU assigns one next to LTE's new address, so `ipsecN` and the alias differ by one and every REGISTER fails with `No route to host`. LTE's new address came 1.4 to 2.5 s after the drop. The helper lets the update through only while the session's retry timer runs | Emulated (`re/tools/ims_rrm-2026-12-20/emu_retry.py`: 20 cases, only that state changes), not on a phone (3.0.0-28). On Spark NZ LTE is refused after the drop and the second tunnel gets a new address, so there only the longer wait applies |
| 0x306758, 0x304e02, 0x304d96, 0x305920 (helpers at 0x304d6a, 0x305944, 0x3059b6, 0x3062b2; name at 0x3cc670) | A QCI 1 bearer in no service's list counts for the service of the bearer that names it in `RELATED_BEARER_ID` | Around an ePDG login `cellular-control` holds a bearer's notices for 600 ms and starts watching the call's new voice bearer too late, so it never enters the `ims` list, `ims_rrm` is not told, and the call ends with `580 Preconditions failed` after 8 s (Viettel, Vietnamobile). The `ims` bearer's PPS object is written without that delay. 3.1.1-2, emulated, not yet run on a phone |
| 0x314402, 0x31440a, 0x314414, 0x314424, 0x314430 | The bearer's current address goes out as `private_ipv6_override` too, with its /64 | The override was the `local_ip` of the last registration, stale once our reload re-creates the PDN; `iked` puts the override on the tunnel, so tunnel and `ims_rrm` disagreed (`privateSend() failed`) | Tested (Vodafone UA, 2.51-59: request, override, tunnel and `ims_rrm` agree) |
| 0x316614, 0x31661c, 0x316644 | Any hash or PRF other than sha1 becomes `sha256`, not `none` | `cellular-control` gives a number that `ims_rrm` mapped to `none`; Vodafone IT answered SHA-1-only offers with `NO_PROPOSAL_CHOSEN` | Tested (Vodafone IT accepted SHA-256, 2.51-23) |
| 0x315360 to 0x3153c0 (7 entries) | `generate_modified_nai_id` replaced: IDi = base64 of the NAI, for any carrier | The IDi was built only for Verizon's `vzwims`/`vzwapp` (`Unknown NAI generation for non-Verizon`), and this `iked` base64-decodes it | Tested (every tunnel since 2.51-21) |
| 0x1fc032 | Register from scratch when the IMS address or interface changes | The refresh REGISTER carried the old registration's IPsec state: LTE to Wi-Fi got a `4xx` (`Second REGISTER (refresh) received a 4xx`) and no retry; Wi-Fi to LTE got no answer | Tested (Koodo, 2.51-73: 1 s and 4 s) |
| 0xf2ed4 | Every completed registration is reported to the rove manager | `ifcRegisterStatus` keeps one flag per access and stays silent when it already holds the new value; a stale Wi-Fi flag swallowed the report, and the first incoming call after the handover roved out and was lost | Tested (Koodo, 2.51-74: `Wifi IF has been registered` 1 s after a re-registration) |
| 0xf9262, helper at 0x3153c8 (patch N) | netmon treats an alias with neither address flag as a new interface and opens a new address reader | An alias destroyed and re-created under the same name kept its old PPS reader, which never sees the new object: `ims_rrm` kept binding the old address every 5 s (`Bind failed`, `Stack initialization failed`), 0 packets on the tunnel, until a reboot (Spark NZ, 2 of 2 on 2.51-91) | Tested: `up switch alias0 to alias0`, new address read, registered (Classic, 2.51-92; Spark NZ, 2.51-95) |
| 0x30758e, 0x30c4dc, 0x30c496, 0x30c4ea, 0xf3442, helper at 0x3153e4 (patch P) | Each P-CSCF list from the rove manager is marked LTE or tunnel and filed under that access; the tunnel always sends its list and no longer overwrites the LTE one | The list of the new access arrives 0.1 to 1 s before the access changes and was filed under the old one: back on LTE, `ims_rrm` registered to the tunnel's P-CSCFs and nobody answered (Spark NZ, 75 s) | Tested on LTE (Classic, 2.51-92) and on the Spark NZ returns of 2.51-95 (the new P-CSCFs were used). Log: `conn info 0x00002040 ... RAN 0x00200000` = LTE list, `0x00002080 ... RAN 0x00000002` = tunnel list |
| 0x2104f4, helper at 0x3153fc and 0x315462 (patch T) | After an address change while registered, the SIP UDP and TCP transports and the kept protected server port move to the stack's new address; the UDP peer is cleared so it connects to the current proxy | The transports reopened on their own old address (`unable to listen on [old]`, no REGISTER left), and the UDP one rebound to the wildcard of its old family, so the Contact said `[::]` or `0.0.0.0` and Vodafone IT's LTE P-CSCF hung up | Tested on the Passport, both ways (2.51-103); Spark NZ hand-backs on 2.51-123 |
| 0x15677e, helper at 0x204a18 (patch U) | A repeated address event within 3 s, with the same interface, address and proxy and a socket already bound there, sends no REGISTER | A move fires two or three events in 0.2 s, each sent a REGISTER, and Vodafone IT answered `491` with `Retry-After: 32` (the server sets that wait, so it is not shortened) | Tested on the Passport: one REGISTER per move from 2.51-104. The helper space comes from the SDP printer (0x204a14), which now returns at once; it ran only at trace level 16 |
| 0x224bf0, helper at 0x204bc4; 0x212be0, helper at 0x204ad8 (patch V) | After each `P-Access-Network-Info: IEEE-...` header adds `Cellular-Network-Info: <last LTE cell>;cell-info-age=<seconds>` (the age from a monotonic stamp kept in a free `.bss` word); none before any LTE cell is known; both left out of the unprotected first REGISTER, as stock does with the first | Vodafone IT answered every call over the tunnel with `503`; with the header, calls went through (2.51-106). Stock has a disabled cousin, `Client.PLANI` (`P-Last-Access-Network-Info`) | Tested with the age fixed at 0 and the old `ims-pani-284` test switch on (2.51-106, -107). The final form for every carrier (2.51-109) has not carried a call yet |
| 0xef2d8, helper at 0x204b5c (patch W) | A call over Wi-Fi does not wait for the QCI-1 bearer: the local QoS counts as reserved at once | Stock waits only for the `volte` precondition policy and never selects its own `vowifi` one; the 8 s precondition timer then ended the call with `580` before the other phone rang | Tested: an outgoing call over Wi-Fi on Vodafone IT (2.51-107) |
| 0x15663c, helper at 0x204b7c (patch X) | A registration in progress whose P-CSCF was replaced meanwhile starts again | On a move to Wi-Fi the first REGISTER went to the LTE list's P-CSCF, the tunnel's list replaced it in the same 5 ms, and the protected REGISTER to the new server waited 32 s for an answer (Vodafone IT, 2 of 2 such cases) | Emulated and replayed over 14 saved logs; the case has not come up on a phone since |
| 0x156450, helpers at 0x204c68 and 0x204c88 | A REGISTER sent at once after a move takes the place of the pending retry timer | Stock set the timer again for 1 s and sent the REGISTER as well; patch X left the timer running. It fired while the SIM was answering the 401, the second REGISTER took new ports, and the answer to the first went out from ports the P-CSCF did not know (MegaFon, 2 of 2: 40 and 66 s without IMS, against 1 to 3 s without a pending timer). The timer stays when the stack holds no registration to send | Emulated against the build before (3.0.0-32), not yet on a phone |
| 0x315454 | Retired: copy of the NAI into the IDi | Superseded by 0x315360 | Always stock bytes |

0x1fc032 and patches N to X were left Wi-Fi-only: an LTE-only phone could have the same problems after an address change, but nobody has reported them. Three always-on patches made for this work are in `volte-internals.md` section 5: the failed-send retry (0x1f9a30), the netmon lock (patch AA, after an `ims_rrm` crash on Spark NZ during a move) and the renewal retry (patches Z and AB).

### 4.8 io-pkt (`devnp-volte-natt.c`, `wifi_epdg_vpn_natt_fix()`)

One io-pkt module, `init/devnp-volte-natt3.so`, does three jobs. It is loaded only with Wi-Fi calling on.

**NAT-T** (Network Address Translation Traversal) lets IPsec pass through devices such as home routers that share one public IPv4 address. When IKEv2 detects NAT, ESP is wrapped in UDP, normally on port 4500, so the router can track the flow using UDP ports. BB10 removes the UDP wrapper and the outer ESP layer before processing the inner packet. If the inner packet is SIP's transport-mode ESP, it needs a separate SA lookup. That second lookup is where the stale port tag causes trouble. [RFC 7296, section 2.23](https://www.rfc-editor.org/rfc/rfc7296.html), [RFC 3948, UDP encapsulation of ESP](https://www.rfc-editor.org/rfc/rfc3948.html)

**SIP replies dropped inside a NAT-T tunnel.** Symptom: over the tunnel the `401` came back, but the protected REGISTER was never answered; `netstat -s` counted `esp packets with no SA` rising, and the inbound SIP SA stayed at 0 bytes (Vodafone UA, behind a home router). Cause: `udp_input` tags every ESP-in-UDP packet with its NAT-T ports (mbuf tag 0x19) and nothing removes the tag. After the tunnel is decapsulated, the inner SIP ESP packet still carries 4500/4500, and its SA lookup (`key_allocsa`) compares ports and finds no SA (traced). Fix: an IPv4 and IPv6 input hook (`pfil`) that deletes tag 0x19 (`drop_natt_tag()`). Input hooks run on decapsulated packets too, because io-pkt runs with `pfil_ipsec`, while an outer packet is tagged only later, in `udp_input`. Tested: the first registration over Wi-Fi came with it (Vodafone UA, 2.51-64), with `no SA` flat.

**io-pkt's stack overflowed.** Symptom: once SIP worked inside the tunnel, io-pkt panicked `tcpip: blown stack handling 0x106` (or `0x102`) and took Wi-Fi, USB and mobile data down until a reboot (three cores, Vodafone UA, 2026-12-09). Cause (from the cores and the disassembly): io-pkt runs each request on a 4864-byte stack. A packet for the tunnel passes three `ip6_output` frames (socket, alias interface, IPsec interface) before ESP, and the stock crypto driver (`devnp-sbgse_drv.so`, with `libhuapi` and `libsbgse56`) runs inline and needs 2136 bytes, 2008 of them to draw each CBC IV from a SHA-512 random generator (`hu_RngGetBytes`). A UDP send overran by 64 bytes, an IPv6 address removal by about 480. Raising the stack size in a running io-pkt is not possible, and the phone's hardware crypto engine is not usable from io-pkt.

Two remedies, chosen at mount:

| Mount option | What it does | Driver stack use | Failure mode |
|---|---|---|---|
| `natt-iv` (default: `data/crypto-iv` ships in the package) | Leaves the stock driver in place and points its import slot for `hu_RngGetBytes` at a function filling from io-pkt's `arc4randbytes`, what io-pkt's own software crypto uses. Writes only after checking both IV call sites byte for byte | 668 bytes, measured in a second io-pkt instance on the test Passport | If the driver is not the build it was read from, falls back to `natt` |
| `natt` | `crypto_unregister()` of every algorithm the software provider (`swcr`, enabled by `devnp-volte-swcrypto.so` at every start) has, from every other driver, so new sessions land on `swcr` | 1216 to 1320 bytes (traced) | Nothing undone until reboot; without `swcr`, every new SA is refused with `EINVAL` (`Error pfkey [22]` in `iked`) |

A second, read-only mount (`-o iv-status`) tells which happened: `NATT_FIX: on, stock crypto with own IVs` or `NATT_FIX: on, crypto moved to swcr (driver not recognised)`. With the own IVs, Koodo ran Wi-Fi calls from 2.51-68 on with io-pkt keeping its boot pid (14,000 ESP packets in the first session, tested), and no io-pkt core newer than the install is listed in the 2026-12-12 bundles. Not measured: HMAC-SHA1 and 3DES depth and the real three-level path, although Koodo's SIP SAs use AES-CBC with HMAC-SHA1 and have run that path since 2026-12-10. A first attempt, `crypto_support = -1` (2.51-65), made io-pkt refuse every crypto session and was removed.

**Replies too big for the tunnel (3.0.0-22).** Symptom: with the route of 4.9 in place the INVITE arrives over Wi-Fi and the phone rings, but the network cancels after about 6 s and pages on 2G: the user sees a missed call and a second incoming one (Beeline RU, 3.0.0-21-debug). The phone's 180 never left: `netstat -s` counted six `datagrams that can't be fragmented`, three per call, and the same ESP sequence numbers are missing on `ipsecN`. Cause (disassembly): `syn_cache_get` binds an accepted connection to the interface its packet arrived on, `bcm0` for a tunnel over Wi-Fi, so `tcp_output` sizes segments for an MTU of 1500; the ESP packet is then routed again, into the 1300-byte tunnel, with DF set. A route MTU cannot help, as the lookup only considers `bcm0`'s routes. Fix: the input hook lowers the MSS option of TCP SYNs that came through IPsec over IPv4 to 1200, which `tcp_output` also obeys. Covered by `test_natt_iv` (every MSS value, both option alignments, malformed options). Tested: two incoming calls answered over Wi-Fi on Beeline RU, the 180 leaving in two segments that fit (3.0.0-22-debug).

**Why it ships under a versioned name.** io-pkt keeps a mounted file mapped, and the installer leaves a file in use in place and still reports success (seen with the daemon binary, `volte-internals.md` section 10). An install of 2.51-66 over a loaded 2.51-65 module most likely left the old file, which gave exactly 2.51-65's failure after the reboot (inferred, not confirmed). So a changed module gets a new file name (`devnp-volte-natt2.so` since 2.51-68); the `Makefile` comment lists the three places to bump. It is a file of its own, not an option of `devnp-volte-swcrypto.so`, because io-pkt keeps a loaded module until reboot: a new option in a file it already loaded would not be seen.

**Mount once.** The daemon mounts only when `pidin -p io-pkt-v6-hc mem` shows no `volte-natt` of any revision, and does not mount when that map cannot be read (`NATT_FIX: io-pkt map unreadable, not loaded`). A changed module therefore takes effect only after a reboot. The rule came from a crash a second after a re-mount over a live tunnel (Vodafone UA, 2.51-63); a later reading of the cores found no evidence that the re-mount caused it, and the rule stays.

### 4.9 P-CSCF routes on a handover (`ims_routes`)

The routes are explained in `volte-internals.md` section 6. Symptom over Wi-Fi: outgoing calls worked, but incoming calls never arrived; the P-CSCF's own TCP connections to the phone were reset or went silent (Koodo, 2.51-69). Cause: a host route is bound to the interface that held the gateway address when it was added. The handover keeps the address but moves it from `msm0` to the alias, and `ims_rrm` does not ask for its routes again, so they stayed on `msm0`. That a stale route caused the resets was not proven by a capture: packets on it still entered the tunnel. Fix: `ims_routes_add_missing()` remembers the interface that held the address (`address_owner()`, first match in `getifaddrs` order) and, when it changes, clears and re-adds the routes: `IMS_ROUTE_MOVED: msm0 to alias0`. Tested: the first incoming Wi-Fi call came right after it (seen once, 2.51-71); from 2.51-75 every incoming Wi-Fi call in the bundles arrived at the first try.

**The tunnel's own P-CSCF, IPv4 tunnels (3.0.0-20).** Symptom: registered over Wi-Fi, outgoing calls fine, every incoming call arrives over 2G (Beeline RU). The P-CSCF opens TCP connections to the phone's protected server port; its SYNs arrive on a valid SA and the phone's SYN-ACKs are counted on the outbound SA, but none shows on `ipsecN`, and no such connection is ever established. Cause (confirmed by 3.0.0-21-debug: the same connections are established once the route exists, and the INVITE arrives): `ims_rrm` asks for routes once, for the LTE PDN's P-CSCF; the gateway assigns another one, no request follows, and the SYN-ACKs take the default route, Wi-Fi's. Fix: `peer_route_sync()` reads the remote address of `ims_rrm`'s established SIP connection from the tunnel's address (`netstat -an`) right after each registration and once a minute, and adds a host route to it: `IMS_ROUTE: <P-CSCF> via <tunnel address> (tunnel)`. The route is deleted as soon as IMS is not registered, and its host is kept in `tunnel-route` for the next daemon to clear: the tunnel gets a new address at every login, and a route through the old one breaks the next REGISTER (3.0.0-19 left it behind when the daemon restarted). IPv4 only, as `netstat` cuts IPv6 addresses short.

Every `ims_rrm` start also clears the routes its last run asked for (`IMS_ROUTE_CLEARED`): a route through an old address made the first REGISTER after each reload fail with "Can't assign requested address", which `ims_rrm` never retried (seen on the test Passport, 2.51-47; cleared since 2.51-48).

**SIM swaps (`daemon_ims_unload`, 3.0.0-24).** Symptom: after a SIM swap without a reboot, no IMS and no mobile data until the phone restarts (Passport, 2 of 2). Cause, from the log and the disassembly: without a SIM `cellular-control` unloads every data service, and loads the new SIM's only after the last one is gone. With `ims` connected over the ePDG, its LTE side is already being terminated when the unload arrives; the unload ends in `Unload {ims} failed (19)`, the service stops at UNINITIALIZED, and every later reload is ignored (`all services already being unloaded`). While the SIM is out and Wi-Fi calling is on, the monitor therefore sends the unload of `ims` again, twice: command 0x403 over the devctl of `/dev/radio/cds/cnice/.raw`. It logs `IMS_UNLOAD: sent without a SIM` and the devctl's result. With nothing left to unload, `cellular-control` only logs `Invalid service: {ims}`. Works on a phone (Passport, Beeline to MegaFon, 1 of 1). A swap on a Z30 failed for another, unknown reason: its unload had gone through.

### 4.10 Status parsing (`ims_status`)

`ims_status_parse()` counts IMS as registered with `default_ran` `LTE` or `WIFI` (exact case) and `VoLTE` in `deviceConfig`. Before 2.51-69 only `LTE` counted, so the health check restarted a working Wi-Fi registration 180 s later (tested, Koodo, 2.51-68). Now a Wi-Fi registration lights the indicator, the app shows `ims=connected`, and the forced voice bit (`volte-internals.md` section 6) is set while registered over Wi-Fi with LTE data service.

### 4.11 Health check and restarts with Wi-Fi calling on (`ims_registration`)

| State | What the daemon does | Log |
|---|---|---|
| Registered, LTE or Wi-Fi | As in `volte-internals.md` section 7, plus the SA count every 600 s (4.12) | |
| Unregistered, `ims_rrm` running | No reconnect loop: a restart detaches the rove manager and ends any Wi-Fi attempt. Every 60 s the full alias repair; a repair restarts at once. After 180 s while Wi-Fi (`bcm*`) is the default interface, or 60 s while it is not, and the phone idle: a restart in the startup order. The wait doubles each time, up to 30 min (10 min without Wi-Fi) | `WIFI_CALLING_RESTART: interworking alias repaired`, `WIFI_CALLING_RESTART: IMS not registered` |
| Unregistered with a tunnel up (an `ipsecN` interface with an address) | Raise the alias on every pass for the first 45 s, since `cellular-control` leaves it down each time it binds it. Log the SIP sockets once per tunnel after 45 s. The first restart is eligible after 90 s, while the phone is idle. The wait doubles up to 30 min after successive stalls | `SIP_SOCKET: <netstat line>`, `WIFI_TUNNEL_UNREGISTERED` |
| `ims_rrm` gone (crashed) | Restarted at the next 10 s check, not after the 60 s grace (since 2.51-122) | `RECONNECT_ATTEMPT` |
| `ims_rrm` not running | The normal reconnect, with `ims_registration_configure_epdg()` after each attempt's start | `RECONNECT_ATTEMPT`, then `CARRIER_RELOADED` |
| Access, SIM or data lost | Wi-Fi as the default interface can keep the system ready when LTE drops. If both accesses go away, `ims_rrm` stays running and the health check waits for access, SIM and data readiness | `READY_ON_WIFI`, `DROPPED: LTE_LOST`, or `DROPPED: WIFI_LOST` |

`wifi_calling_restart()` stops and starts IMS, waits 3 s, reloads the carrier profile and raises the aliases. With the radio powered on and LTE absent, the monitor allows one automatic recovery reload until LTE returns. That limit avoids repeatedly interrupting 2G or 3G service. With the radio off, the usual Wi-Fi recovery interval applies.

### 4.12 The 32-SA limit (`ims_ipsec`)

How the cleanup works is in `volte-internals.md` section 6 ("Stale IPsec SAs") and in the Koodo report. What Wi-Fi calling adds:

- Every switch change restarts `vpn_pps`, which forgets the four SAs of the live registration while the kernel keeps them, and re-registrations over Wi-Fi leak some too (`ims_delete_sa ... returned error [2]`). On Koodo, 30 were stale after an evening of switching (one Wi-Fi registration overnight left 14), and SA #3 of the next registration got `Not enough memory`: registered, but incoming calls arrived over 3G (tested, 2.51-76).
- `ims_ipsec_clear()` runs in `ims_service_start()` right after `wifi_epdg_vpn_prepare()`, deleting only transport-mode entries: the tunnel's SAs are tunnel mode and stay, but count towards the 32.
- With Wi-Fi calling on, the watchdog's restart (24 or more SAs while registered and idle) uses `wifi_calling_restart("stale IPsec SAs")`.
- After a reboot and one switch-on, 12 SAs were in the kernel an hour later (seen once, 2.51-76): the leak goes on and is only contained.

### 4.13 Closing the tunnel before `ims_rrm` stops (`ims_tunnel`, since 2.51-110)

**The problem.** `ims_rrm` hosts the rove manager. Killed with the tunnel up, it never sends "Interworking Access Ended", and the modem's handover flag (3.7) then makes every LTE `ims` request a handover the network refuses with ESM #54 until a reboot. An update, Apply, a restart from the app and our own restarts all did that (Koodo 2026-12-13; Spark NZ on 2.51-83 and 2.51-95: 11 h without IMS overnight, 69 restarts that could not help).

**The fix.** Every stop goes through `ims_service_stop()`, which now calls `ims_tunnel_close()` first when an `ipsecN` interface is up:

1. It writes the marker `data/wifi-off`.
2. It turns Wi-Fi off with one write to `/pps/services/wifi/control` (`msg::wifi_power`, `id::volte`, `dat::off`; the same three lines in separate writes are ignored).
3. It waits up to 10 s for the tunnel to go, and 1 s more.
4. It turns Wi-Fi on again as soon as the old `ims_rrm` is gone: nothing asks for a tunnel until the new one runs.

A daemon that is killed in between turns Wi-Fi back on at its next start, from the marker.

**Result.** Tested on the Passport: an update over a live tunnel had Wi-Fi off for 3.5 s, `Interworking Access Ended` came at once, the tunnel was back 33 s later and IMS registered over Wi-Fi 4 s after that, with no 0x60036. So from 2.51-110 on, Wi-Fi no longer has to be turned off by hand before an install (the new version does the closing).

### 4.14 The Wi-Fi calling icon (`daemon_indicator`, since 2.51-117)

The status bar icon is the PPS object `/pps/system/navigator/status/wifi_calling`, `{"wifi_calling":{"state":...}}`: `available` white, `unavailable` grey, `error` red, anything else hidden. The stock `wireless_manager` writes it from the IMS status without looking at Wi-Fi, so it was white on LTE with Wi-Fi off (seen on the Passport). The daemon's indicator thread now sets it: white when registered with `default_ran::WIFI`, grey when Wi-Fi calling is on but IMS is not over Wi-Fi, hidden when Wi-Fi calling is off or the network has no gateway (by design). Tested on the Passport. Until the daemon starts after a reboot, about 4 minutes, the stock software decides.

## 5. Daemon modules for Wi-Fi calling

| Module | What it does for Wi-Fi calling | Host test (in `tests/`) |
|---|---|---|
| `wifi_calling` | `g_wifi_calling`, the decision, the `@epdg` and `@wfc` DCA objects | `test_ims_dca`, `test_daemon_startup` |
| `wifi_epdg_gateway` | The ePDG name, DNS lookup with timeout, the gateway cache and its merge rule | `test_wifi_epdg_gateway` |
| `wifi_epdg_vpn` | `vpn_pps` with the epdg adapter and back, our `iked` copy, the io-pkt module mount | `test_wifi_epdg_vpn` |
| `wifi_patches` | Patch tables and trusted copies of the epdg adapter, `vpn_pps` and `iked`, the adapter link | `test_ims_patch`, `test_patched_binaries` |
| `wifi_alias` | Alias scan, repair, raise, FIB 15 | `test_alias_repair`, `test_ims_health` |
| `devnp-volte-natt.c` | io-pkt module: NAT-T tag hook, own IVs or the move to `swcr` and the MSS limit (a separate `.so`, `devnp-volte-natt3.so`) | `test_natt_iv` |
| `ims_ipsec` | Stale transport-mode SA cleanup, SA count | `test_ims_ipsec`, `test_ims_health` |
| `daemon_ims_unload` | The second unload of `ims` while the SIM is out | `test_ims_unload` |
| `ims_patch` | The `PATCH_WIFI` sites | `test_ims_patch`, `test_patched_binaries` |
| `carrier_profile` | The generic ePDG block, `SupportedService` (`carrier_profile_set_epdg()`) | `test_carrier` |
| `carrier_publish` | Gateways into the profile at every apply, `carrier_publish_reload()` | `test_carrier_reload` |
| `ims_dca` | Networks `WIFI` first, the WFC profile | `test_ims_dca` |
| `ims_service` | Calls the VPN setup and the SA cleanup before each `ims_rrm` start | `test_wifi_epdg_vpn` |
| `ims_registration` | `ims_registration_configure_epdg()`, `wifi_calling_restart()`, the Wi-Fi branches of the health check | `test_ims_health`, `test_radio_reset` |
| `ims_routes` | Route move on a handover | `test_routes` |
| `daemon_handover_flag` | Clears the modem's ims handover flag after a tunnel (3.7) | `test_handover_flag` |
| `ims_tunnel` | Closes the tunnel before `ims_rrm` stops, Wi-Fi back on (4.13) | `test_ims_tunnel` |
| `ims_snapshot` | Log snapshots 20 s after a tunnel comes or goes, 45 s after it when unregistered, before a stop (`volte-internals.md` section 7) | `test_ims_snapshot` |
| `daemon_indicator` | The Wi-Fi calling icon (4.14) | `test_ims_status` |
| `ims_status` | `default_ran` `WIFI` counts | `test_ims_status` |
| `daemon_startup`, `daemon_ready` | The start order, the two decisions | `test_daemon_startup`, `test_system_ready` |
| `daemon_main` | Real group set to the effective one | |
| `switches` | `wifi-calling` (in the app), `crypto-iv` (shipped file only) | `test_switches` |
| `app_requests`, `app_status` | The `wifi-calling` knob, shown only with a known gateway | `test_app_requests` |
| `volte-debug.sh` | Rove manager, `vpn_pps` and `iked` logs, `network.txt`, 20 s header captures, `netstat -s` before and after, the profiles and gateway caches, core list | `test_scrub.sh` (the scrubber only) |
| `volte-cleanup.sh` | Restores `@epdg` and `@wfc`, removes the `RoveMgr` profile, restarts the stock `vpn_pps` | `test_cleanup.sh` |

As in `volte-internals.md`, these tests run the daemon's decisions on a Mac with fakes. They show what the daemon writes and spawns, not how the phone reacts; the patch tests check the tables against real copies of the binaries kept in `re/`.

## 6. What has been proven on real phones

### Koodo (Telus network, 302/220, carrier 679), a tester's Passport

Tested, from bundles:

- Tunnel with the Telus ePDG at 207.219.233.33, IKE_SA_INIT answered in under 0.1 s, EAP-AKA through the SIM, own-IV crypto, io-pkt alive (2.51-68, 2026-12-10). With the generic block and the gateway from DNS too (2.51-75, 2026-12-11).
- Registration over Wi-Fi with the LTE address kept. Once Telus gave a new prefix instead, when LTE IMS had re-registered in the same second (seen once).
- Outgoing calls over Wi-Fi from 2.51-68, RTP both ways.
- Incoming calls over Wi-Fi: none arrived on 2.51-69; the first on 2.51-71 after the route move (seen once); then 8 answered on 2.51-75 (5 of them dropped at answer, the Koodo problem fixed by 0x1afb14, which also hit LTE) and 7 of 7 good on 2.51-76, five of them with the radio off.
- Incoming SMS over Wi-Fi with cellular service switched off (seen once, 2.51-69).
- Calls with no cellular service: 2G-only mode on a network with no 2G, and airplane mode with Wi-Fi on.
- Handover LTE to Wi-Fi in about 1 s and Wi-Fi to LTE in about 4 s (2.51-73), the registration reported to the rove manager (2.51-74).
- The SA leak sending incoming calls over 3G (2.51-76). On 2.51-77, with the cleanup, the tester reported no dropped calls (reported, no bundle read).
- On 2026-12-13 (2.51-77), after a switch-on, the gateway deleted the tunnel, `ims_rrm` crashed, and every LTE `ims` request was refused with ESM #54 until a reboot: the first case of the stuck handover flag (3.7). The stale-SA clear had never run on any build (a `== 0` test on a function that returns -1; fixed on 2026-12-14).
- Every timed renewal of the registration, about every 50 minutes and on LTE as much as over Wi-Fi, is refused: Koodo answers our answer to its challenge with a second 401 that repeats the same nonce. 2.51-121 logs in again at once instead of signing out (seen working: `RETRY_REGISTER_NEW_CALL` 1 s later), but Koodo refused that login the same way. Every refused answer kept the protected server port on the same address; the successes used a new pair. 2.51-122 gives the retry a new pair (`volte-internals.md` section 5); not on that phone yet.
- On 2.51-121, after a 5-minute coverage gap with no Wi-Fi, `ims_rrm`'s routing pass repeated one `route add` every 48 ms for 4 minutes and IMS did not register on LTE or over the tunnel that followed (2026-12-16). It fits the unlocked P-CSCF list walk fixed in 2.51-122 (patch AA), not proven.

Seen once, not explained:

- Wi-Fi went down 9 s after the first tunnel came up, and `ims_rrm` crashed (a null object in `onRegistrationUpdated`; 2.51-68).
- The first Wi-Fi call of a session was ended by the network after 3.8 s of ringing (2.51-75).
- Overnight on Wi-Fi, IMS dropped for 2 min 40 s about every 54 min from 01:20 on, recovering by itself (2.51-75).
- Switching Wi-Fi calling on sent the phone to 3G with no tunnel login (2.51-76, not diagnosed; the SA table was nearly full at the time).
- A gateway change not reaching `iked` (4.1).
- `cellular-control` crashed 10 s after a switch-on, during the reload: `memcmp` on two null pointers in `handleBmBearerUpdateReg`, a stock bug; it restarted and IMS registered 15 s later.
- A freeze of 10 to 15 s, then no Wi-Fi and no mobile data until the tester restarted the phone, right after installing 2.51-75 over 2.51-74 with Wi-Fi calling on (reported, 2026-12-11). No io-pkt core was written, so the io-pkt reading is not supported; cause unknown.

### Vodafone UA (255/01, carrier 339), a tester's Passport

- ePDG 77.52.213.63 and 77.52.213.127 (IPv4). The public scan shows it picking AES-256, SHA2-256 and DH 14, and refusing every group above 2048 bits and every elliptic-curve group.
- VoLTE on LTE works with the switch off and on (tested, 2.51-44 and 2.51-49).
- First tunnel on 2.51-56; consistent addresses on 2.51-59; the `401` came over the tunnel but the protected REGISTER was unanswered until the NAT-T fix (2.51-62); registered over Wi-Fi, `status::connected default_ran::WIFI`, on 2.51-64 (2026-12-09, seen once).
- Then io-pkt panicked "blown stack" (three cores). 2.51-65 broke every IPsec session; on 2.51-66 the tunnel SA write failed with `Error pfkey [22]` after IKE_AUTH, most likely because the 2.51-65 module file was mounted again (inferred). Each failed tunnel started a storm: a new LTE PDN, a REGISTER, a SIM authentication and a new IKE login about every 1.5 s.
- 2.51-79 (2026-12-14): after a reboot the tunnel came up and IMS registered over Wi-Fi 2 s after the LTE PDN, then held for 13.5 h with the first IPsec rekey seen (`Client initiated IPsec rekey successful`), io-pkt alive, no new cores. **First call over Wi-Fi there**: outgoing, early media, AMR-WB both ways, 24 s. Right after the install the new `iked` died within 2 s (hence the second try, 4.6).
- Then two regressions of the P-CSCF request, both in stock `iked` checks (4.6): 2.51-80 dropped the login, 2.51-81 never sent IKE_AUTH. 2.51-82: **the ePDG answered with both P-CSCFs**; the first REGISTER after the move was sent while the alias briefly had no address and was not retried for 60 s. 2.51-85: clean run, one REGISTER, 200 OK 30 s after the daemon start, another outgoing call with audio both ways (235 RTP packets in, 343 out).
- After an install of 2.51-81 the shutdown hung for about 7 minutes (reported; not seen again on 2.51-82).
- Harmless: `ims_rrm` sends its reg-event SUBSCRIBE before the REGISTER's 200 OK and gets `403 "Invalid User"`; the one after succeeds.

### Vodafone IT (222/10, carrier 284), the test Passport

- The whole chain was built here, 2026-12-05 and 06: block accepted (2.51-6), VPN profile, adapter, `iked`, EAP-AKA, first IPsec tunnel (2.51-27), inner IPv6 address (2.51-28), REGISTER through the tunnel (2.51-32).
- Until 2026-12-15 every REGISTER, over LTE and over the tunnel, got `403 Forbidden - 6028 Authorization rejected` before any authentication. Then the refusal went away on Vodafone's side: VoLTE works on LTE, calls in and out, with no patch for it.
- The LTE `ims` PDN is IPv4 and the tunnel's inner address IPv6, so every move changes the address family. That is where patches T and U were found: after LTE to Wi-Fi the sockets stayed on the IPv4 address, and after Wi-Fi to LTE the Contact said `[::]` and the P-CSCF hung up within 150 ms. On 2.51-108 to -110: LTE to Wi-Fi in 1.6 to 5 s, Wi-Fi to LTE in about 1 s (tested).
- Calls over Wi-Fi got `503` in about 45 ms, whatever the INVITE, while the same SIM made Wi-Fi calls in a Pixel. Ruled out one by one: 802.11ac in the access header, the User-Agent, the access header in the first REGISTER. The cause was the missing `Cellular-Network-Info` (patch V, 2.51-106). The next blocker was the 8 s wait for a QCI-1 bearer (patch W). **First call over Wi-Fi on Vodafone IT: 2026-12-16 14:09** (2.51-107, outgoing, AMR-WB, 885 RTP packets out and 613 in, reported working). Not tested yet: an incoming call over Wi-Fi, and any call on 2.51-109 and later, where the header carries the real cell age and needs no test switch.
- Tunnel close before a restart (4.13) tested here on 2.51-110.
- The public scan sees this ePDG answer only from Italy.

### Spark NZ (530/05, carrier 194), a tester's Classic

The first non-Passport tunnel, and the carrier that exposed most of what 2.51-80 to 2.51-123 fixed. One tester in New Zealand, so every round cost a day; the log snapshots (`volte-internals.md` section 7) came out of that.

- ePDG from DNS, `epdg.epc.mnc005.mcc530.pub.3gppnetwork.org`, three IPv4 addresses. EAP-AKA and the tunnel worked from the first try (2.51-78, 2026-12-14), but no registration followed.
- An install that empties `data/` left our link from the system carrier list to `data/carrierIds.xml` pointing at nothing until a reboot: no profile was built, so no ePDG block, and every list download failed. 2.51-81 removes a dead link at start (`CARRIER_DB_DEAD_LINK_REMOVED`, tested there).
- No P-CSCF over the tunnel when Wi-Fi was taken before any LTE registration; the standard attributes (4.6) fixed it (2.51-83).
- The tunnel race of 3.4 on most rove-ins: the first tunnel deleted by the gateway, the second with a new prefix, then dead until a reboot because the LTE address was forced on it and `ims_rrm` kept the old one. Sections K and N fixed it: 3 of 3 tunnels registered on 2.51-95, and on 2.51-90 registrations lasted 24 and 55 minutes.
- Calls over Wi-Fi on 2.51-95: one incoming answered (205 RTP packets in, 292 out), one outgoing answered, one incoming declined; all AMR-WB.
- Hand-back to LTE stalled 2 of 3 on 2.51-95 (patch T, fixed in 2.51-101/103). On 2.51-123 the hand-backs registered on LTE in 2 to 6 s.
- `ims_rrm` crashed once during a move (2026-12-16 18:15). The core file and the log found the cause: netmon's routing pass running unlocked (patch AA, 2.51-122).
- ESM #54 until a reboot, four times: after our restart over a working tunnel (2.51-83), after a hand-back stall and the restart that followed (2.51-95, 11 h overnight), and once with no restart of ours, after phone Wi-Fi went off under a 34-minute tunnel (2.51-117). That last one led to the handover-flag clear (3.7, 2.51-123), which has run there (rc 0) but has not yet met a stuck case.
- 2.51-117 left the radio off across a reboot, 15 minutes without service: a radio ON lost while the radio was changing state (`volte-internals.md` section 7, fixed in 2.51-122).
- Open: once on 2.51-122/123 with Wi-Fi calling off, the LTE `ims` PDN came up but IMS did not register within 60 s, twice; the next day's run registered on LTE in 11 s. One sample, cause not in the logs.

### Other carriers and phones

- On T-Mobile Poland, 3.0.0-35-debug brought up ePDG and registered IMS while the cellular IMS bearer was disconnected. Registration survived the move to GSM. On entering airplane mode, Wi-Fi briefly disconnected. The same daemon and IMS process established a new tunnel and registered about three seconds after Wi-Fi returned. An incoming and an outgoing Wi-Fi call connected with LTE present, with GSM only, and in airplane mode.
- Beeline and MegaFon both carried Wi-Fi calls in field tests. Wi-Fi calling was also reported working on MTS.
- The CoopVoce Classic runs the Wi-Fi code with a dummy gateway (`192.0.2.1` in `epdg-gw-222-053`), so IMS runs over an alias without an ePDG: that is how patches N and P were confirmed on LTE, and where the handover flag was set and cleared by hand (3.7). It cannot show a tunnel or a handover.
- The test Passport with a CoopVoce SIM, forced on with the Vodafone IT block, reached IKE_AUTH and was refused, as expected for a SIM of another network; it served to test the alias fixes (2.51-47).
- The Q10 and the Classic (MSM8960) ran the crypto move and its SA tests without a tunnel; the Classic registered LTE IMS through it (tested, 2026-12-09).

## 7. Known limits and open problems

**Coverage**
- **Cold boot in airplane mode.** A running phone recovered Wi-Fi calling after switching to airplane mode. Booting directly into airplane mode with Wi-Fi enabled still needs a phone test.
- **Wi-Fi to LTE gap.** Registration from scratch takes 1 to 6 s since patches T and U, but 22 s unregistered was seen once before them, with an incoming call over 3G meanwhile. The 60 s restart is the backstop.
- **The first tunnel of a rove-in can be deleted by the gateway** (the race in 3.4, not patched). The second one works since patches K and N; the cost is a few seconds and one refused LTE request.
- **IPv4 inner addresses** work on Beeline and T-Mobile Poland. Twice on Vodafone IT, `ims_rrm` tried the LTE bearer's IPv4 P-CSCFs through an IPv6-only alias and could not connect (2.51-32 and 2.51-40).
- **Emergency calls over Wi-Fi** have not been checked.
- **Outgoing SMS over Wi-Fi** is not in any log; it needs the `sms-over-ims` switch (inferred).

**Gateway and IKE**
- **A gateway change does not reach `iked`** (seen once, 4.1).
- **Placeholder answers were counted as gateways up to 2.51-78.** A name resolving to 127.0.0.1 (CoopVoce's does) offered the switch and put that address in the profile. Skipped since the builds of 2026-12-14 (3.1).
- **`iked` leaks the P-CSCF reply value** (4 to 16 bytes) once per login (4.6).
- **Only 8 of the 12 proposals** appeared in the one `iked` log read (4.1). Whether something caps the list at 8 is not known; if it does, the coverage figure is lower than 94%.
- **A failing tunnel is not rate-limited.** It retries about every 1.5 s, each time with a SIM authentication; and after ten real failures nothing asks for a tunnel again until the next restart.
- **The first login after a `vpn_pps` and `iked` restart** timed out for 60 s in 2 of 8 starts on Vodafone UA; cause open.

**The modem's handover flag**
- **ESM #54 until a reboot** after a Wi-Fi session (3.7). Most causes are gone: the restarts over a live tunnel (2.51-88), stops with the tunnel up (4.13), and the flag itself is cleared 30 s after each tunnel (2.51-123). The clear has run on a tester's phone but has not yet met a stuck case. Why Spark refused a legitimate hand-back after a 34-minute tunnel is not known.
- **Wi-Fi on again does not rescue a stuck LTE**: the rove manager does not ask for a tunnel then (3.7).

**Leaks and crashes**
- **Stale SAs** are cleared at each `ims_rrm` start and watched, not prevented (4.12).
- **Crashes seen with Wi-Fi calling on**, each once, on 2.51-68 to 2.51-75: `cellular-control` (stock, during a reload), `ims_rrm` (stock, at a Wi-Fi loss), the unexplained freeze of 2026-12-11. Earlier ones were fixed: io-pkt panics, `vpn_pps` crashes from the stale adapter and from a bad patch (2.51-55). Later: `ims_rrm` in netmon's routing pass during a move (Spark NZ, 2026-12-16), fixed in 2.51-122 (patch AA), not yet on a phone with a SIM.
- **`iked` is started once** per `ims_rrm` start; if it dies, nothing replaces it until the next start.
- **0x25692a is untested**, so the alias raise workaround and its race stay.

**Settings, installs and the daemon**
- **Each switch change costs something:** a daemon restart, a carrier reload with the radio off for about 10 s, a `vpn_pps` restart (user VPNs drop), and four orphaned SAs.
- **Off is not applied while the daemon waits at `NOT_READY`**, for example with no SIM: our `vpn_pps` and `iked` keep running and the DCA objects stay on (seen 2026-12-06; the off path still runs only after the ready wait). A reboot in that state starts the stock `vpn_pps`, which exits on the saved profile, and nothing starts another until a SIM is back (inferred).
- **The "already connected" start** runs none of the Wi-Fi steps (3.3). It needs incoming to be ready, which phones without an imsconfig file never are, so it is rare.
- **After installing a changed io-pkt module, reboot**: the loaded one stays until then (`NATT_FIX: already loaded`).
- **Installing over a live tunnel** was unsafe up to 2.51-109: killing `vpn_pps` left a stale `ipsecN` in `net_pps` (`multiple NET_CONNECTED message from interface ipsec2`, the next tunnel broken until a reboot, 2.51-29), and killing `ims_rrm` left the handover flag set. From 2.51-110 the new version closes the tunnel first (4.13). Installing 2.51-110 or later over an older build is covered too, since the new `start.sh` does the closing.
- **`vpn_pps.pid` is how the daemon knows the epdg `vpn_pps` is its own.** Deleting `/var/tmp/bb10-volte/vpn_pps.pid` while switching off leaves our `vpn_pps` and `iked` running (tested by mistake, 2026-12-09). Likewise, with a stock `vpn_pps` running that holds the profile, the file is rewritten without stopping it, and its save on exit can put the profile back.
- **`vpn-start.log` is not in the debug bundle**; only its tail reaches the daemon log, after a failed start.
- **The slog buffers wrap within minutes** (`vpn_pps` in about 3, `ims_rrm`'s main buffer keeps about 20 s on a busy phone), so a bundle has to be taken within a minute or two of the event. The snapshots around tunnel changes (`volte-internals.md` section 7) cover the handovers; anything else still needs a quick report.

## 8. Debugging a tester's bundle

Take the bundle within a minute or two of the event. Read in this order; each step assumes the ones before it passed. For a handover, start with the `snap-*` files: `tunnel-up`, `tunnel-down`, `stalled-on-tunnel`, `stalled-after-tunnel`, `before-ims-stop` and `ims-dropped` hold the slog of that moment, which the main `slog2info.txt` has usually lost.

| # | File | Look for | Meaning |
|---|---|---|---|
| 1 | `addon.txt` | Size and date of `init/ims_manager`; `init/devnp-volte-natt3.so` present; `data/wifi-calling`, `data/crypto-iv` | The claimed build is really installed (`volte-internals.md` section 10), the switch is on, the own-IV mode is selected |
| 2 | `installer.log` | `KNOB: wifi-calling on`, `EPDG_GW:`, `WIFI_CALLING: on` | Decided on for this start. `EPDG_GW: ... -> none` with nothing cached means no gateway, no switch |
| 3 | `installer.log` | `NATT_FIX:` | `on, stock crypto with own IVs` expected after a reboot, `already loaded` otherwise. `crypto moved to swcr` = unknown driver; `failed` or `map unreadable` = no hook: expect unanswered protected REGISTERs behind NAT |
| 4 | `installer.log` | `ALIAS_CREATED`, `ALIAS_FIB_ADDED`, `ALIAS_REPAIRED`, `ALIAS_UP` | Alias work done. `ALIAS_REPAIR_FAILED` is a stuck broken alias |
| 5 | `installer.log` | `EPDG_ADAPTER: patched copy linked`, `VPN_PPS: restarted with epdg`, `IKED: started` | The VPN side is up. `EPDG_ADAPTER: unknown build`, `VPN_PPS: epdg failed, stock adapters back` or `IKED: exited at start` (with the output tail) stop everything after this |
| 6 | `installer.log` | `IPSEC_SA:`, `IMS_RRM: patched`, then `CARRIER_RELOADED` after the `ims_rrm` start | Reload after the start, as required. No reload after the start = `No ePDG conn info for [ims]` later |
| 7 | `slog2info.txt`, `cellular_control` | `Access type CELLULAR and ePDG`; `Get interworking IFN(aliasN) index failed`; `failed (File exists)`; `Bound: alias0 <~~~> msm0`; `EA{ims}` states | Block accepted; first-use or broken alias; LTE IMS bearer up; ePDG on hold or connecting. `eaInvalid: ePDG not supported` for `ims` = `SupportedService` not true |
| 8 | `slog2info.txt`, `rovemgr` | `CMD_ROVE_EPDG_CONFIGURE_REQ`, `No ePDG conn info for [ims]`, `Sent vpn_login`, `Session ID [1] has connected`, `Wifi is ready for [ims]` | Configured; not configured (step 6); login sent; tunnel up; IMS told |
| 9 | `slog2info.txt`, `iked` | `ike group/cipher/hash/prf`; notify 14 (`NO_PROPOSAL_CHOSEN`); `authentication IDR and data mismatch`; `Finished IKE_AUTH exchange`; `Error pfkey [22]` | Offer sent; refused; the IDr check, so the 0x8a20 patch is not active (an old adapter still loaded?); success; no crypto provider for the tunnel SA |
| 10 | `slog2info.txt`, `vpn_pps` | `save_net_config: no private ips`; `ims_cmd_setup_sa ... error [12]: Not enough memory`; `vpn_uicc_event` warnings | Inner address lost (adapter patch); SA table full (4.12); SIM answer dropped (most likely the stock `vpn_pps` running instead of our copy) |
| 11 | `slog2info.txt`, `ims_rrm` | `route: ... WLAN`; `createSAs` with an address not on any interface; `REGISTER`, `SIP/2.0 401`, `200`; `Second REGISTER (refresh) received a 4xx`; `Wifi IF has been registered` (rove manager) | Moved to Wi-Fi; alias was down (4.3); registration progress; refresh path (0x1fc032 not applied); registration reported |
| 12 | `pps-ims-status_public.txt` | `WiFiCalling_enabled`, `status`, `default_ran` | `WiFiCalling_enabled` false = DCA objects or WFC profile not loaded. `default_ran::WIFI` with `status::connected` = registered over Wi-Fi |
| 13 | `installer.log`, `network.txt` | `IMS_ROUTE_MOVED`; the P-CSCF host routes in `IPv6 routes` on the alias, not `msm0` | Routes follow the address (4.9) |
| 14 | `network.txt` | `ifconfig` blocks of `aliasN` (`UP`, `input iface`, `output iface`) and `ipsecN`; count of `esp mode=` lines in the SA dump | Alias state; 24 or more SAs means a restart is due, near 30 means calls over 3G |
| 15 | `netstat-before.txt`, `netstat-after.txt`, `tcpdump-ipsec*.txt`, `tcpdump-bcm0.txt` | `esp packets with no SA` rising; `bad authentication`; ESP from the P-CSCF inside `ipsecN`; UDP 500 and 4500 on `bcm0` | NAT-T hook missing; key mismatch; replies arriving; IKE and the tunnel on Wi-Fi |
| 16 | `system.txt`, `slog2info.txt` (`qct_rrm`) | `ls -l /var/log/*.core` dates (`io-pkt-v6-hc`, `ims_rrm`, `cellular-control`, `vpn_pps`); `io-pkt process dies` | A crash, and when. A core file keeps only the last crash of each program |
| 17 | `carrier-*-volte.xml`, `epdg-gw-*` | The `ims` service's `EPDGConfiguration`, its `gwIp` entries, the cache | What `cellular-control` was given |
| 18 | `slog2info.txt`, `iked` and `rovemgr` | `PCSCF 6 address encoding`; `gateway assigned [X]` next to the `Private IPv6 Request`; `Updating WIFI VPN P-CSCF address with [n] values` | The P-CSCF came from the ePDG (4.6); X in another /64 than the request = the gateway gave a new prefix and the override was rightly dropped |
| 19 | `slog2info.txt`, `ims_rrm` | `conn info 0x00002040 ... RAN 0x00200000` / `0x00002080 ... RAN 0x00000002`; `up switch alias0 to alias0`; `unable to listen on [...]`, `Transport is not ready`; `491` | Section P active (anything else: not); patch N active; patch T not active (old address); several REGISTERs per move (patch U not active) |
| 20 | `slog2info.txt`, `qct_rrm` and `cellular_control` | `0x60036` on the `ims` session; `CA{ims} [PENDING CONNECT]`; `setting the request type handover flag`; `Interworking Access Established/Ended` | ESM #54: the stuck handover flag (3.7); one 0x60036 during a rove-in is normal |
| 21 | `installer.log` | `TUNNEL: up`, `TUNNEL: down after <n>s`, `HANDOVER_FLAG:`, `WIFI_TUNNEL:`, `WIFI_TUNNEL_UNREGISTERED`, `SIP_SOCKET:`, `SNAPSHOT:`, `RADIO_ON:` | The clear ran (rc 0, resp 0 = taken by the modem); a tunnel closed for a stop; a stall over a live tunnel, with what held the SIP ports; when the snapshots were taken; the radio came back after the reload |

`volte-debug.sh` collects no Wi-Fi logs and scrubs MAC addresses and `localid`, which holds the IMSI. Bundles from builds up to 2.51-74 can still hold the access point's MAC address; check before sharing.

## 9. History

| Date | Build | Milestone |
|---|---|---|
| 2026-12-05 | 2.51-5 to 2.51-12 | Stock chain reversed. `SupportedService` true (2.51-6), gateway as IPs (2.51-7), no `ims_rrm` restarts with Wi-Fi calling (2.51-8), `vpn_pps` restarted with `epdg` and the NAI fix (2.51-9). `vpn_pps` would not start as another user |
| 2026-12-06 | 2.51-13 to 2.51-28 | `vpn_pps` with the stock groups; restart before the reload; WFC profile; `iked` started by the daemon; the adapter patches; the `vpn_pps` EAP-AKA patch: **first IPsec tunnel** (2.51-27, Vodafone IT); inner address (2.51-28) |
| 2026-12-06 | 2.51-29 to 2.51-40 | `WIFI` listed first; `ipsecN` default route; alias repair: **REGISTER through the tunnel answered** (2.51-32, `403`); retry count, `ifcSwitch`, gateway-name patches; the `wifi-calling` switch and app toggle (2.51-35); boot start fixed (2.51-38) |
| 2026-12-08 | 2.51-41 to 2.51-44 | `vpn_pps.conf` rewritten safely; Vodafone UA and Koodo profiles; `SupportedService` follows the switch (2.51-44) after 2.51-43 broke VoLTE with the switch off |
| 2026-12-09 | 2.51-45 to 2.51-64 | Vodafone UA: alias FIB fix (2.51-47), aliases raised (2.51-48), IDr type (2.51-56: first tunnel there), address override (2.51-58, 2.51-59), NAT-T module (2.51-62), mount once (2.51-64): **first IMS registration over Wi-Fi** (2.51-64) |
| 2026-12-09 | 2.51-65 to 2.51-68 | io-pkt stack overflow found; the move to `swcr` (2.51-66, 2.51-67); own IVs and the module renamed `devnp-volte-natt2.so` (2.51-68) |
| 2026-12-10 | 2.51-68 to 2.51-74 | Koodo: **first Wi-Fi calls** (2.51-68); `WIFI` counts as registered and the reconnect reloads (2.51-69); route move (2.51-70); forced reload (2.51-71): **first incoming Wi-Fi call**; 60 s restart without Wi-Fi (2.51-72); register from scratch (2.51-73); registration reported to the rove manager (2.51-74) |
| 2026-12-11 | 2.51-75 | Generic ePDG block with the gateway from DNS for every carrier; `PATCH_WIFI` sites only with Wi-Fi calling on. Works on Koodo |
| 2026-12-12 | 2.51-76 to 2.51-78 | Early SDP answer for incoming calls (fixes the Koodo drops at answer, always on from 2.51-78); stale SA cleanup and watchdog (2.51-77) |
| 2026-12-14 | 2.51-79 to 2.51-88 | Stale-SA clear really runs; **first call over Wi-Fi on Vodafone UA** (2.51-79); P-CSCF from the ePDG with the standard attributes, after three `iked` checks (2.51-80 to -82); `iked` second try and the dead carrier-list link (2.51-81); Spark NZ: first tunnels, then ESM #54 after our restart over a live tunnel, so no restarts while a tunnel is up (2.51-88) |
| 2026-12-15 | 2.51-89 to 2.51-100 | Spark NZ: **first registration over Spark's tunnel** (2.51-90); override only within the /64 and log snapshots (2.51-91); netmon address reader and P-CSCF filing (2.51-92); retry after a closed connection (2.51-95, CoopVoce); Spark NZ: **calls over Wi-Fi**, 3 of 3 tunnels registered (2.51-95); radio off around the reload (2.51-100, without Wi-Fi calling) |
| 2026-12-16 | 2.51-101 to 2.51-121 | Vodafone IT: sockets follow the address (2.51-101, -103), one REGISTER per move (2.51-104), radio off with Wi-Fi calling too (2.51-105), Cellular-Network-Info: **first call over Wi-Fi on Vodafone IT** (2.51-106, -107, the latter without the QCI-1 wait), P-CSCF swap restart (2.51-108), for every carrier with the real cell age (2.51-109), tunnel closed before every stop (2.51-110); the IMS signalling switch in the app (2.51-112); the Wi-Fi calling icon (2.51-117); weak-LTE fallback (2.51-120); renewal retry and drop snapshot (2.51-121) |
| 2026-12-17 | 2.51-122 to 2.51-126 | Radio ON confirmed, netmon lock, crashed `ims_rrm` restarted at once, new UAS port on the renewal retry (2.51-122); the modem's handover flag cleared after each tunnel (2.51-123, run on Spark NZ); modem recorder fixes (2.51-124, -125); the IMEI-free Contact test for Telekom DE (2.51-126). 2.51-126 is the last test build |
| 2026-12-17 | 3.0.0-1 | Same code as 2.51-126. Public edition of this document: testers not named, private notes left out |
| 2026-12-21 | 3.1.0 | Wi-Fi calling can start before LTE is available. Tested on T-Mobile Poland through LTE loss, forced GSM and a fresh tunnel in airplane mode. See the [changelog](../CHANGELOG.md). |
| 2026-12-22 | 3.1.1 | Vietnamobile: IPv4-only login, **first call over Wi-Fi**. The ePDG is set up once per carrier reload, a gateway that refuses every login is paused, and a held voice bearer notice no longer ends a call (emulated) |
| 2026-12-24 | 3.1.2 | The gateway name comes from the SIM's own network, and IMS signs out when the tunnel is gone and the phone is on 2G (both emulated; the two cases are untested on a phone). Wi-Fi calls reported working with these patches on Telekom Germany and Orange Poland |
