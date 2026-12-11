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

The fourth descriptor is `/pps/services/phone/public/status`. It doesn't change the system state: a call ending makes the daemon check how the call's dial format fared. An object that isn't there yet, or hangs up, is left out of `poll()` and opened again on each pass; a failing `poll()` is logged and retried after 1 s.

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

### Source Layout

Each file name starts with its area. An area includes only the areas listed before it, and
`make test` fails if two files, or two areas, include each other in a circle.

| Area | Files | What it holds |
| :--- | :--- | :--- |
| `platform_` | `log`, `file`, `proc`, `paths`, `pps`, `pps_decoder`, `clock`, `lifecycle`, `patch`, `zip` | Logging, file and process helpers, the addon paths, PPS reading, the stop and restart flags, the byte-patch engine, the zip writer. |
| `sim_` | `identity` | The SIM's MCC, MNC, GID1 and ICCID hash (`g_sim`), and the SIM change check. |
| `switches` | `switches` | Every on/off switch: its name, whether it is per carrier, and its flag file. |
| `radio_` | `state`, `power` | Whether LTE, the SIM and data are up; the radio power command. |
| `wifi_` | `calling`, `epdg_gateway`, `alias`, `patches`, `epdg_vpn` | Wi-Fi calling: whether it is offered and on, the ePDG gateways from DNS, its DCA objects, the alias interfaces, the patched epdg adapter and `vpn_pps`, and the VPN processes. |
| `carrier_` | `lookup`, `ims_config`, `list`, `list_rows`, `list_apns`, `list_fetch`, `profile`, `publish` | The carrier ID of a SIM, the carrier's IMS files, the downloaded carrier and APN lists, the VoLTE profile and its publishing to the data service. |
| `dial_` | `format`, `sip_log`, `state` | The dial formats and the automatic order, the SIP log parsers, and the stored state (`g_dial`). |
| `data_` | `dns`, `reattach` | The mobile DNS override and the radio cycle after a data detach. |
| `ims_` | `status`, `stats`, `voice_flag`, `patch`, `dca`, `service`, `routes`, `registration`, `watchdog` | IMS: registration status and statistics, the forced voice bit, the `ims_rrm` patches, the DCA objects, starting and stopping `ims_rrm`, the P-CSCF routes, reconnects and the health check, the hung-teardown watchdog. |
| `app_` | `parse`, `status`, `dial`, `debug_report`, `requests` | The settings app's side: its request file, the status file, dial format requests and the check after a call, the debug report, and the request dispatch. |
| `daemon_` | `indicator`, `self_test`, `monitor`, `ready`, `startup`, `main` | The process: the status-bar indicator, `--self-test`, the monitor loop, the readiness waits, the `enable` sequence and the command line. |

`dial_format`, `dial_sip_log`, `app_parse` and the carrier files other than `carrier_publish` have no
QNX dependencies, so the host tests link them directly.

Where a new feature goes:

* A switch: one line in `switches.h` and `switches.c`. Listing it before `SWITCH_APP_COUNT` offers it to the settings app, and `apply_knob()` in `app_requests.c` decides what flipping it restarts.
* A DCA key: `ims_dca.c`, or the feature's own `*_write_dca()` called from it, as `wifi_calling.c` does.
* An `ims_rrm` byte patch: one entry in `ims_patch.c`. Patches of another binary go next to their feature, on `platform_patch`.
* A periodic check: a `*_check()` in the feature's file, called from the loop in `daemon_monitor.c`.
* A startup step: `daemon_startup.c`.

### Monitored PPS Paths

| Attribute Identifier | Monitored PPS Object Path | Valid Condition |
| :--- | :--- | :--- |
| **Radio Technology** | `/pps/services/cellular/radioctrl/status_public` | `network_technology` contains `"lte"` |
| **SIM Card Status** | `/pps/services/cellular/uicc/card0/status_private` | `uicc_state` contains `"state":"READY"` |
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
