#ifndef SIM_IDENTITY_H
#define SIM_IDENTITY_H

#include <stddef.h>

#define PPS_UICC_PATH "/pps/services/cellular/uicc/card0/status_private"
/* uicc_state is JSON, and a bare "READY" also matches NOT_READY. */
#define UICC_READY "\"state\":\"READY\""

typedef struct
{
    char mcc[4];
    char mnc[4];
    char gid1[41];
    unsigned long id; /* hash of the ICCID, 0 unknown */
} sim_identity_t;

extern sim_identity_t g_sim;

int sim_identity_parse(const char *buf, char *mcc, size_t mcc_len, char *mnc, size_t mnc_len, char *gid1, size_t gid1_len);
unsigned long sim_identity_hash(const char *buf);
int sim_identity_detect(void);
int sim_identity_changed(void);

#endif /* SIM_IDENTITY_H */
