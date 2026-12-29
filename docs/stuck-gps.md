# GPS left on after a modem reset

On BB10, GPS can turn itself on after a modem reset and stay on until the next reboot, with no app using it. Device Monitor then blames "Location Services" for the battery drain. From 3.1.4 the addon can end that GPS session (`src/radio_gps.c`, switch `gps-release`).

Found and fixed in December 2026 on a Classic (SQC100-1, OS 10.3.3.3216). No other model has been tested.

## Symptoms

- "Location Services" is at the top of Device Monitor's battery list, but no app is asking for a position. The GPS icon is normally off.
- `slog2info` repeats this line every few seconds, and this is the reliable sign:

      location_manager  provider_fd_cb: received position when provider was in IDLE state -- rejecting!

- `/pps/services/geolocation/provider_stats` is **not** reliable. With GPS stuck, `qct_gps` said `tracking` the first time and `idle` in both reproductions.
- `/pps/services/geolocation/clients` keeps listing apps that have ended, so it doesn't show who uses GPS.

## Cost

Measured from Device Monitor's own samples, screen off and on battery:

| | Samples | Drain |
|---|---|---|
| GPS off | 14 h | 2.5 % per hour |
| GPS stuck on | 12.3 h | 4.2 % per hour |

GPS stayed on for 26 hours. Device Monitor gave Location Services 68 % of the last day's use. The measured difference is smaller, about 1.7 points an hour.

## Cause

Two processes share the work. `location_manager` takes requests from apps. `qct_rrm`, the radio daemon, runs GPS in the modem.

1. The modem resets, after a fault or on request.
2. `qct_rrm` sends its last GPS request again. Its binary has the message `GPS modem reset recovery: replaying last gps request due to modem restart`. This also happens for a request that was already cancelled.
3. `location_manager` has no request open, so it rejects every position.
4. Only `location_manager` sends the stop, and it thinks GPS is off already. GPS keeps running.

The replay message itself was not seen in a log. The reproductions show the behaviour: GPS comes back with the modem although its request was cancelled.

The first time, the modem had hung after a long stretch of weak signal, airplane mode was turned on and off, and the modem reset itself (`modem assert SMSM_RESET`).

## Fixing it by hand

Open an app that uses GPS, wait until it searches or shows a position, and close it. `qct_rrm` takes the running session over for the new request (`Update the TBF from 5 to 1 in the modem`), and closing the app sends the stop. GPS goes off 60 seconds later: `qct_rrm` always lets it run on that long. No reboot is needed.

## What the addon does

`radio_gps_check()` runs in the monitor loop:

1. It watches `/pps/services/radioctrl/modem0/ssr/ssr_status?delta`, which is published at every modem reset.
2. 60 seconds after the last change, and outside a call, it writes a GNSS request to `/pps/services/geolocation/control`:

       msg::location
       id::bbe_gps_release
       dat:json:{"period":1,"accuracy":0,"response_time":0,"provider":"gnss","fix_type":"gps_autonomous","background":true,"show_icon":false}

3. After 5 seconds it cancels the request (`msg::cancel` with the same `id`) and logs `GPS_RELEASE`. The GPS icon shows for a few seconds, even with `show_icon` false.
4. The modem stops GPS 60 seconds later.

It acts after every reset instead of looking for a stuck session, because no status object shows one reliably. If an app is using GPS at that moment, its own request should stay open, since `location_manager` combines requests. That case has not been tested.

If the daemon ends during those 5 seconds, its connection closes, and `location_manager` treats that as a cancel.

**Switch.** `data/gps-release`, off by default. VoLTE Manager 0.1.0.47 and newer has a toggle for it on the Advanced page, "Stop GPS left on by mistake". It takes effect at once and doesn't restart IMS.

## Test result

Classic, test build 3.1.3-15 (same code as 3.1.4), 2026-12-28:

| Time | Event |
|---|---|
| 21:45:24 | Test request for GPS cancelled |
| 21:45:33 | Modem reset; GPS comes back and positions are rejected |
| 21:46:42 | The addon sends its request |
| 21:46:47 | It cancels it, `GPS_RELEASE` logged |
| 21:47:47 | `LocP stop success`, `Engine is OFF` |

This is one run, with a reset made on purpose. A modem fault in daily use has not been tested yet.

## Reproducing it

This cuts the mobile network for about 20 seconds. Run it as root, not during a call. It changes no modem settings: `qct_rrm` uses the same command for its own resets. It got GPS stuck in 2 of 2 tries, with the reset about 8 seconds after the cancel.

1. Write the request above to `/pps/services/geolocation/control`, keep the file open for 6 seconds, then cancel and close it.
2. Turn the radio off, by writing this to `/pps/services/cellular/radioctrl/control`:

       msg::power
       id::1
       dat:json:{"state":"OFF"}

3. Wait for `power_status::OFF` in `status_public` next to it, then 3 more seconds.
4. Reset the modem:

       echo 'dlexec "" "SystemCommand" "restartreq=modem" 1' > /dev/mis

5. After about 12 seconds, turn the radio on the same way with `"state":"ON"`. Send it again every 3 seconds until `power_status` says `ON`; a command sent too early is lost.
6. Look for the `IDLE state -- rejecting` lines in `slog2info`.

## Checking a phone

- Did the addon act: `grep GPS_RELEASE /var/log/installer.log`. No line means no modem reset since the switch was turned on.
- Is GPS stuck now: `slog2info | grep "IDLE state"`. Compare the last line's time with the clock. After a stop, lines go on for up to 60 seconds.
- When GPS ran: Device Monitor's database, `sysmon2.db` in the `data` folder of `/accounts/1000/_startup_data/appdata/sys.sysmon.*`. Copy it together with its `-wal` file and open the copy. Times are UTC. `messages` has `gpsTrackingTime` and `gpsSearchingTime` in milliseconds per sample, and `entries` has the battery use per app.

`location_manager`'s log only reaches back about 14 minutes with GPS stuck, so save `slog2info` soon after a reset.
