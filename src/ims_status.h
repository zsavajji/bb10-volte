#ifndef IMS_STATUS_H
#define IMS_STATUS_H

#define PPS_IMS "/pps/services/ims/status_public"

int parse_ims_pps_buffer(char *buf);
int ims_connected_pps(void);
int incoming_ready_pps(void);

#endif /* IMS_STATUS_H */
