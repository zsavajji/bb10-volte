#ifndef DAEMON_IDLE_H
#define DAEMON_IDLE_H

#include <poll.h>

#define DAEMON_IDLE_FDS 3
#define DAEMON_IDLE_MS 30000

/* With the screen off, opens what must end a long wait (screen on, an IMS status change, a stop) into fds and returns
   DAEMON_IDLE_FDS. Returns 0, with nothing open, when the screen is on or one of them cannot be watched: the caller
   then keeps its short timeout. Opened just before each long poll(), so a change in between is not missed. */
int daemon_idle_open(struct pollfd *fds);
void daemon_idle_close(struct pollfd *fds, int count);

#endif /* DAEMON_IDLE_H */
