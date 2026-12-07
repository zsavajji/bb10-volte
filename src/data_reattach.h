#ifndef DATA_REATTACH_H
#define DATA_REATTACH_H

#include <time.h>

/* What data_reattach_check() reads. With msm0 up, only knob and inet_up are read. */
typedef struct
{
    int knob;              /* <data>/data-reattach exists */
    int inet_up;           /* the internet APN's msmN (data_inet_iface) has ip_ok yes */
    int radio_on;          /* power_status ON: not airplane mode or radio off */
    int lte;               /* network_technology contains lte */
    unsigned long service; /* network_service, 0 when absent */
    int data_on;           /* the mobile data switch is ON */
    int phone_idle;        /* phone_state idle and phone_active false: no call, not ringing */
    int wifi_default;      /* Wi-Fi is the default interface: only logged */
    int stopping;          /* a stop or restart is pending: never start a cycle */
} reattach_in_t;

typedef struct
{
    time_t start;      /* first check, for the boot grace */
    int armed;         /* msm0 has been up since start */
    time_t up_since;   /* msm0 up since, 0 while down */
    time_t hold_since; /* every condition has held since, 0 when not */
    time_t cycle_end;  /* end of the last radio cycle */
    int verifying;     /* waiting for msm0 after that cycle */
    int attempts;      /* cycles since msm0 was last up for a minute */
    const char *said;  /* last decision logged, so each is logged once */
} reattach_state_t;

typedef enum
{
    REATTACH_NONE,
    REATTACH_CYCLE_RADIO
} reattach_action_t;

/* No I/O apart from logging: decides from in, at the monotonic time given. A zeroed state starts it. */
reattach_action_t data_reattach_decide(const reattach_in_t *in, reattach_state_t *st, time_t now);

/* Monitor thread, every pass: power-cycles the radio when the network has detached mobile data
   and the phone does not attach again. May block for up to 30 s while the radio shuts down. */
void data_reattach_check(void);

#endif /* DATA_REATTACH_H */
