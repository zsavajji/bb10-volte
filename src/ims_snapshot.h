#ifndef IMS_SNAPSHOT_H
#define IMS_SNAPSHOT_H

/* Log snapshots around ePDG tunnel changes (data/volte-debug.sh, snap mode), kept over a reboot and added to the
   next debug bundle: slog2 holds one to a few minutes, and a stopped ims_rrm takes its logs with it. */

/* Every monitor or wait pass: logs the tunnel coming and going, and takes the snapshots that are due. */
void ims_snapshot_poll(void);

/* Right before ims_rrm is stopped: takes a snapshot when its logs tell about a tunnel or a failed registration. */
void ims_snapshot_before_stop(void);

#endif /* IMS_SNAPSHOT_H */
