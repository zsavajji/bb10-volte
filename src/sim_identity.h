#ifndef SIM_IDENTITY_H
#define SIM_IDENTITY_H

#include <stddef.h>

#define PPS_UICC_PATH "/pps/services/cellular/uicc/card0/status_private"

typedef struct
{
    char mcc[4];
    char mnc[4];
    char gid1[41];
    unsigned long id; /* hash of the ICCID, 0 unknown */
} sim_identity_t;

extern sim_identity_t g_sim;

int parse_sim_carrier(const char *buf, char *mcc, size_t mcc_len, char *mnc, size_t mnc_len, char *gid1, size_t gid1_len);
unsigned long sim_id_from(const char *buf);
int detect_sim_carrier(void);
int sim_carrier_changed(void);

#endif /* SIM_IDENTITY_H */
