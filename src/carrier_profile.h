#ifndef CARRIER_PROFILE_H
#define CARRIER_PROFILE_H

#define CARRIER_CONFIG_DIR "/base/etc/carrier/config"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Builds a VoLTE profile for a carrier: its stock config, or the stock default config, with the
 * Android APNs from apns_path replacing what it has. With no Android APN a stock config keeps its
 * own, and the stock default stays empty for the user to fill in: the internet service is always
 * left editable. The IMS service is added unless the config already has
 * a real one. An unchanged file is not rewritten, because its timestamp is part of what the data
 * service compares.
 *
 * @param mcc, mnc, gid1 The SIM, which picks a stock carrier's APNs by its own network row. NULL or
 *                   empty mcc/mnc only finds a carrier's plain id line; gid1 may be NULL
 * @param config_dir Directory holding the stock <id>.xml files, which may be links to profiles
 * @param apns_path  APN table written by carrier_list_generate()
 * @param ims_ip_type IP type to request on the ims service, or NULL to leave it as built
 * @param ims_signalling non-zero also requests the IMS signalling bearer on LTE
 * @param without_data non-zero lets the ims service connect with mobile data off (carrier_profile_set_data_gate)
 * @return 0 on success, -1 on error
 */
int carrier_profile_build(int carrier_id, const char *mcc, const char *mnc, const char *gid1, const char *config_dir,
                          const char *apns_path, const char *out_path, const char *ims_ip_type, int ims_signalling,
                          int without_data);

/**
 * Sets the ims service's NotRoaming connectivity in a profile: Allow when IMS runs without mobile
 * data, or the stock AllowIfDataServicesEnabledOrVoLTECallActive. Roaming stays as it is.
 *
 * @return 1 when the file changed, 0 when it already matched or has no such setting, -1 on error
 */
int carrier_profile_set_data_gate(const char *path, int without_data);

#ifdef __cplusplus
}
#endif

#endif /* CARRIER_PROFILE_H */
