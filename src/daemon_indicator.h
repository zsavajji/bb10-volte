#ifndef DAEMON_INDICATOR_H
#define DAEMON_INDICATOR_H

#include <signal.h>

#define PPS_ICON "/pps/system/navigator/status/bb_service"
#define PPS_BBIO "/pps/services/bbio/status"

extern volatile sig_atomic_t g_daemon_indicator_running;

int daemon_indicator_icon_state(char *buf);
int daemon_indicator_pid(void);
int daemon_indicator_check(void);

void daemon_indicator_start(void);
void daemon_indicator_stop(void);

#endif