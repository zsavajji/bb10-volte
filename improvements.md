# Project improvements

Review of `feat/wifi-calling` on 2026-12-16, in priority order.

## 1. Reset the route-log offset when IMS restarts

[IMS startup](src/ims_service.c) truncates `ims-start.log`. The [route reader](src/ims_routes.c) retains its previous byte offset and detects truncation only when the new log is shorter than that offset. A fresh route request can therefore be skipped if the log grows back to its previous size before the next read.

A host test replaced the log with a different route request of exactly the same length. The first request triggered two route commands. The second triggered zero. Reset the reader offset when startup truncates the log and add the same-length case to [the route tests](tests/test_routes.c).

## 2. Check the installer exit status before reporting success

[The updater](volte-update.sh) checks whether the installed daemon binary is newer than its timestamp marker. A fake installer that touched the binary and then exited with status `7` made the updater print `SUCCESS` and exit with status `0`.

Require both a successful installer exit and a newer binary. Add the partial-install case to [the updater tests](tests/test_update.sh) alongside the existing case where the installer reports success but leaves the old binary in place.

## 3. Record IMS registration changes before updating the status icon

In [the indicator monitor](src/daemon_indicator.c), a failed Navigator icon write makes the loop sleep and retry before it calls `ims_snapshot_registered()`. If IMS recovers during the retry, the monitor can miss a registration drop it already observed and lose the chance to capture the SIP log.

Handle the registration transition immediately after reading IMS status, independently of the icon retry. This finding comes from code inspection. A regression test should simulate a failed icon write during a brief registration drop and verify that the snapshot handler still receives the transition.

## Verification

`make test` passed on macOS. The scrub test skipped because GNU sed was unavailable. The route and updater reproductions used synthetic host fixtures. Phone behavior remains unverified.
