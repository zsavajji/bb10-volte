#ifndef IMS_STATUS_H
#define IMS_STATUS_H

#define PPS_IMS "/pps/services/ims/status_public"

int ims_status_parse(char *buf);
int ims_status_registered(void);
int ims_status_incoming_ready(void);

#endif /* IMS_STATUS_H */
