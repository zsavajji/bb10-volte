#ifndef IMS_SNAPSHOT_H
#define IMS_SNAPSHOT_H

/* Log snapshots around ePDG tunnel changes and failed calls (data/volte-debug.sh, snap mode), kept over a reboot and added to the
   next debug bundle: slog2 holds one to a few minutes, and a stopped ims_rrm takes its logs with it. */

/* Every monitor or wait pass: logs the tunnel coming and going, and takes the snapshots that are due. */
void ims_snapshot_poll(void);

/* What the phone status object reported, read with ?delta so that no state is skipped: a call that ends right after it
   starts gets a snapshot. */
void ims_snapshot_phone(const char *delta);

/* Right before ims_rrm is stopped: takes a snapshot when its logs tell about a tunnel or a failed registration. */
void ims_snapshot_before_stop(void);

/* IMS came up or went down, at the moment it did (indicator thread): takes a snapshot when a registration that had
   lasted 10 minutes ends while the phone is on LTE. */
void ims_snapshot_registered(int registered);

#endif /* IMS_SNAPSHOT_H */
