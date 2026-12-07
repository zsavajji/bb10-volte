# BB10 VoLTE Control & Monitoring Daemon

## Overview
`ims_manager` is a low-level background service and utility daemon developed for **BlackBerry 10 OS**. It manages, provisions, and maintains VoLTE (Voice over LTE) connectivity by interacting directly with the QNX Persistent Publish/Subscribe (PPS) service, carrier XML profiles, DCA (Data Carrier Architecture), and the system `ims_rrm` binary.

### Key Operational Features
* **Event-Driven PPS Monitoring:** Real-time multi-descriptor polling (`poll()`) tracking cellular radio technology, SIM readiness, data connection status, and the call state.
* **Automatic Reconnection:** Self-healing mechanism with exponential backoff strategy when network conditions fluctuate, or when `ims_rrm` dies or loses registration while they stay up.
* **`ims_rrm` Patching & Watchdog:** Applies the byte patches in `ims_patch.c` to a copy of `ims_rrm` before each start, and kills an `ims_rrm` whose main thread is stuck in a call teardown.
* **Settings App Requests:** Serves the VoLTE Manager app through a request file and a status file: dial format, VoLTE off, switches, mobile DNS, carrier list download, debug report.
* **Slog2 & File Logging:** Structured logging via QNX `slog2` subsystem and real-time state exports.
* **POSIX Signal Handling:** Graceful termination on `SIGTERM`/`SIGINT`, restart in place on `SIGHUP`, and runtime statistics reset via `SIGUSR1`.
* **CLI Diagnostics:** Native execution flags for status probing, self-tests, and statistic exports.

---

## Architecture & System Flow

```text
                        +-----------------------------------+
                        |         QNX PPS Services          |
                        +-----------------------------------+
                          /               |               \
   /pps/services/cellular/          /pps/.../card0/      /pps/.../cds/cnice/
   radioctrl/status_public          status_private       status_persistent
          (LTE State)                (SIM Status)          (Data Mode)
               \                          |                      /
                \                         |                     /
                 +------------------------+--------------------+
                                          |
                                    poll() [FD_COUNT=4]
                                          v
                        +-----------------------------------+
                        |   detailed_pps_monitor_thread()   |
                        +-----------------------------------+
                                          |
                      System State Change (Ready <-> Not Ready)
                                          |
                     +--------------------+--------------------+
                     |                                         |
             [State: Lost]                             [State: Restored]
                     |                                         |
                     v                                         v
              ims_stats_on_drop()                    ims_rrm still running?
                     |                                         |
          ims_service_stop() only if SIM or            +---------------+---------------+
             data was lost                     | yes                           | no
                                               v                               v
                                      ims_registration_check_health()         ims_registration_reconnect()
                                   (restarts ims_rrm if it                     |
                                     isn't back within 60 s)       ims_service_allow_provisioning()
                                               |                               |
                                               |                           ims_service_start()
                                               |                               |
                                               |                      ims_status_registered()
                                               |                               |
                                               |                    +----------+----------+
                                               |                    |                     |
                                               |                [Success]              [Failed]
                                               |                    |                     |
                                               v                    v                     v
                                       ims_stats_on_success()  ims_stats_on_success()    ims_stats_on_failure()
```

The fourth descriptor is `/pps/services/phone/public/status`. It doesn't change the system state: a call ending makes the daemon check how the call's dial format fared. The thread runs without it if the object isn't there yet, and keeps trying to open it.

Each pass of the loop also adds missing P-CSCF routes, answers the settings app, retries a missing carrier list every 5 minutes, syncs the forced voice bit, and runs the `ims_rrm` watchdog, the mobile DNS check and the data re-attach check. `poll()` times out after 1 s while IMS is being waited for, and after 5 s otherwise.

A SIM from another carrier, or another SIM of the same carrier, restarts the whole startup path in the same process.

A network drop leaves `ims_rrm` running, because it registers again by itself when LTE returns. Stopping it would make that slower: it drops its IPsec keys first, and its old socket then holds the local port, so the next `REGISTER` from the same address fails with `Address already in use` for up to about 2 minutes. `ims_rrm` doesn't retry that send.

---

## Prerequisites & Dependencies

### Headers & Libraries
* **QNX Neutrino C Library:** Standard POSIX routines (`pthread`, `poll`, `spawn`).
* **PPS Library:** `<sys/pps.h>` (`libpps.so`)
* **Slog2 Subsystem:** `<sys/slog2.h>` (`libslog2.so`)
* **Socket Library:** `<sys/socket.h>` (`libsocket.so`)
* **libxml2:** Carrier list, carrier profile, and imsconfig parsing (`libxml2.so`)
* **libcurl:** HTTPS download of the Android carrier and APN lists (`libcurl.so`)

### Module Internal Headers
* `platform_paths.h`: Addon install paths and the run directory; includes `platform_log.h`, `platform_file.h`, and `platform_proc.h`.
* `platform_log.h`: Logging to slog2, stdout, and the installer log, and the verbose-output macro.
* `platform_file.h`: File read, write, and append helpers and recursive directory creation.
* `platform_proc.h`: POSIX spawn execution, process lookup by name, and graceful process termination.
* `daemon_indicator.h`: Visual indicator and UI status bar integration utilities.
* `carrier_ims_config.h`: Resolves a SIM's `imsconfig` file and turns on its VoLTE provisioning flag.
* `carrier_lookup.h`: Finds a SIM's carrier ID in `carrierIds.xml`.
* `carrier_profile.h`: Builds a carrier's VoLTE profile XML from its stock config and Android APNs.
* `carrier_list.h`: Downloads Android's carrier and APN lists and generates the addon's carrier list.
* `carrier_list_fetch.h`: Downloads the Android carrier and APN lists over verified HTTPS.
* `carrier_list_rows.h`: Carrier list rows, read from the stock list and appended from the Android list.
* `carrier_list_apns.h`: Picks each carrier's Android APNs and writes the APN table.
* `ims_stats.h`: Connection statistics counters and the statistics file.
* `radio_state.h`: PPS paths, LTE/SIM/data readiness checks, and SIM carrier detection.
* `carrier_publish.h`: Publishes the carrier profile to the data service and links the carrier list.
* `ims_service.h`: Mounts the crypto provider, starts and stops `ims_rrm`, and writes its provisioning.
* `ims_patch.h`: The `ims_rrm` byte patches; checks, rebuilds, trusts and links the patched copy before each start.
* `ims_routes.h`: Adds and clears the P-CSCF routes that `ims_rrm` cannot add itself.
* `wifi_alias.h`: Creates the Wi-Fi calling alias interfaces and clears an alias left with an input and no output.
* `ims_registration.h`: Waits for IMS registration, reconnects with backoff, resets a stalled radio, checks IMS health, and kills an `ims_rrm` stuck in a call teardown.
* `ims_voice_flag.h`: Optional forced IMS voice bit in the radio's `network_service`.
* `daemon_monitor.h`: Background PPS monitor thread and the stop flags set by the signal handlers.
* `data_dns.h`: Mobile DNS override (carrier, Google, Cloudflare, manual) sent to net_pps as `net_dyn` for `msm0`; the app sets it with `knob=dns:<value>`.
* `data_reattach.h`: Power-cycles the radio when the network detached mobile data (msm0 has no IP while the modem still reports LTE data service), with back-off; the `data-reattach` knob turns it off.
* `app_requests.h`: Root side of the settings app: dial format (automatic or manual), VoLTE off, switches, carrier list download, IMS restart, debug report.
* `dial_state.h`: The dial format, learned domain, automatic selection and last call, with their files; the getters `dial_state_format()`, `dial_state_home_domain()`, `dial_state_voice_off()` and `dial_state_selection()`.
* `app_status.h`: The status file the settings app reads.
* `app_dial.h`: What happens to the dial format on a request from the app, after a call, and when VoLTE is turned off.
* `app_debug_report.h`: Runs the debug script and zips its output.
* `app_parse.h`: Parsers for the app's request file and a profile's APNs. No QNX dependencies.
* `dial_sip_log.h`: Parsers for `ims_rrm`'s SIP log (learned domain, last call) and what the last call says about its dial mode. No QNX dependencies.
* `dial_format.h`: The dial-format letters and the automatic order of modes to try. No QNX dependencies.
* `platform_zip.h`: Store-only zip writer for the debug report.
* `daemon_self_test.h`: Built-in tests behind `--self-test`.

### Monitored PPS Paths

| Attribute Identifier | Monitored PPS Object Path | Valid Condition |
| :--- | :--- | :--- |
| **Radio Technology** | `/pps/services/cellular/radioctrl/status_public` | `network_technology` contains `"lte"` |
| **SIM Card Status** | `/pps/services/cellular/uicc/card0/status_private` | `uicc_state` contains `"READY"` |
| **Data Service Mode** | `/pps/services/cds/cnice/status_persistent` | `data_service_mode` contains `"ON"`, unless the `ims-without-data` knob is on (default) |
| **Voice Call State** | `/pps/services/phone/public/status` | `phone_state` contains `"idle"` |

---

## CLI Options & Execution Syntax

```bash
ims_manager [options]
ims_manager [action] [refresh]
```

### Options Overview

| Parameter | Argument | Description |
| :--- | :--- | :--- |
| `-a, --action` | `<check\|probe\|enable\|provision>` | Selects operational mode (default: `check`). |
| `-r, --refresh` | *None* | Forces DCA and IMS config re-provisioning during enable. |
| `-v, --verbose` | *None* | Enables verbose output to `stdout`. |
| `--self-test` | *None* | Runs the built-in tests: IMS status decoder, voice flag, route parser. |
| `--berry-check` | *None* | Inspects current IMS registration vs Berry indicator UI state. |
| `--stats` | *None* | Outputs the formatted statistics file content from `/var/run/bb10_volte_stats.txt`. |
| `--reset-stats` | *None* | Clears the counters and regenerates the stats file. If the daemon is running, sends it `SIGUSR1` so it does the reset itself. |
| `-h, --help` | *None* | Displays execution options and usage text. |

### Actions

| Action | What it does |
| :--- | :--- |
| `check` | Reports compatibility, SIM and LTE readiness, IMS registration, the indicator, and incoming readiness. Fails if a call is active, the SIM isn't ready or its carrier can't be read, or data is off while the `ims-without-data` knob is off. Then waits for LTE. |
| `probe` | Same report without the readiness checks. |
| `enable` | The daemon: provisions, starts `ims_rrm`, and stays resident. |
| `provision` | Downloads the Android carrier and APN lists now and rebuilds the addon's carrier list. |

All of them write their `[BBE]` lines to `/var/log/installer.log`.

---

## POSIX Signal Interface

* **`SIGTERM` / `SIGINT`:** Intercepts termination requests, logs the sender (`[BBE] STOP_SIGNAL: sig=… from pid=… exe=…`), stops background threads safely (`stop_lte_monitor()`, `daemon_indicator_stop()`), closes file descriptors, and terminates cleanly. `ims_rrm` is left running.
* **`SIGHUP`:** Runs the startup path again in the same process (`execv` of itself with `-a enable -r`). The daemon sends it to itself for a new SIM, a newly downloaded carrier list, or a settings-app request that needs a clean start.
* **`SIGUSR1`:** Triggers a non-destructive runtime reset of connection statistics counters without restarting the process.

Worker threads block `SIGTERM`, `SIGINT` and `SIGHUP`, so these always reach the main thread.

**Example signaling via shell:**
```bash
# Reset runtime connection statistics
kill -SIGUSR1 $(pidof ims_manager)
```

---

## Exported Files & Output Artifacts

* `/var/run/bb10_volte_stats.txt`: Contains current session statistics including total drops, successful/failed reconnection attempts, and average recovery duration.
* `/var/tmp/bb10-volte/provider.log`: Execution logs for `devnp-volte-swcrypto.so` network driver stack mounting.
* `/var/tmp/bb10-volte/ims-start.log`: Output and error logs generated by `/radio/bin/ims_rrm`.
* `/var/tmp/bb10-volte/dca-enable.log`: Execution trace from the `dca` service provisioning command.
* `/var/tmp/bb10-volte/route.log`: Output of the last `route` command for a P-CSCF route.
* `/var/log/installer.log`: Every `[BBE]` status line, shared with the addon installer.
* `/accounts/1000/shared/documents/volte-domain.status`: State for the settings app, rewritten on each of its requests and after each call.
* `/accounts/1000/shared/documents/volte-debug-<date>.zip`: Scrubbed debug report, built on request from the app.

---
