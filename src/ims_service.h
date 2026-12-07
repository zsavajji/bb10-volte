#ifndef IMS_SERVICE_H
#define IMS_SERVICE_H

extern char g_ims_xml_path[256];

void ims_service_enable_crypto_provider(void);
void ims_service_stop(void);
void ims_service_start(void);
void ims_service_allow_provisioning(void);

#endif /* IMS_SERVICE_H */
