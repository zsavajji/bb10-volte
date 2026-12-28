#ifndef RADIO_GPS_H
#define RADIO_GPS_H

/* Monitor thread, every pass: after a modem reset, ends the GPS session that qct_rrm starts again by itself.
   Off unless <data>/gps-release exists. Blocks for 5 s when it acts. */
void radio_gps_check(void);

#endif /* RADIO_GPS_H */
