#ifndef CARRIER_IMS_CONFIG_H
#define CARRIER_IMS_CONFIG_H

#include <stddef.h>

#define IMS_CONFIG_DIR   "/var/ims/carrier"

#ifdef __cplusplus
extern "C" {
#endif

/* Reads the "<carrier_id> <domain>" line for carrier_id from data_dir/home-domains. Returns 0 and
   the NUL-terminated domain in out, or -1 when there is no entry. The domain becomes
   Home_network_domain_name in the ims DCA config, so dialled numbers use sip:<number>@<domain>;user=phone. */
int carrier_home_domain(const char *data_dir, int carrier_id, char *out, size_t max_len);

/* Fills out with data_dir/ir92-<carrier_id> when it exists and starts with "@ir92", else default_cfg.
   Returns 0, or -1 if the chosen config does not fit in max_len. */
int carrier_load_ir92(const char *data_dir, int carrier_id, const char *default_cfg,
                         char *out, size_t max_len);

/* Checks that every attribute line of expected (after its "@ir92" header) appears as a whole line
   in actual, in any order. Returns 1 if applied, 0 otherwise. */
int carrier_ir92_applied(const char *actual, const char *expected);

/* Writes the path of imsconfig_<carrier_id>.xml (trying zero-padded 3-digit ID first) for mcc/mnc
   into out_path, falling back to imsconfig_0<mnc>.xml. Returns 0 if the file exists, -1 on error
   or if it does not. */
int carrier_ims_config_path(const char *mcc, const char *mnc, const char *gid1, char *out_path, size_t max_len);

/* Sets <AllowVoLteProvisioning> to "enabled" in the XML file at xml_path. Returns 0 on success,
   -1 on error or if the node is not found. */
int carrier_ims_config_allow_provisioning(const char *xml_path);

#ifdef __cplusplus
}
#endif

#endif /* CARRIER_IMS_CONFIG_H */
