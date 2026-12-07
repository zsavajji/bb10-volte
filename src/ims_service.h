#ifndef IMS_SERVICE_H
#define IMS_SERVICE_H

extern char g_ims_xml_path[256];

void provider_enable(void);
void stop_ims(void);
void start_ims(void);
void apply_volte_provisioning(void);

#endif /* IMS_SERVICE_H */
