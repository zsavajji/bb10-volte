#ifndef CARRIER_PROFILE_H
#define CARRIER_PROFILE_H

#define CARRIER_CONFIG_DIR "/base/etc/carrier/config"

#ifdef __cplusplus
extern "C" {
#endif

/* Builds the VoLTE profile for a carrier into out_path, from its stock config or the stock default,
   with the Android APNs from apns_path. The SIM's mcc, mnc and gid1 pick the stock carrier's APN row.
   An unchanged file is not rewritten, since the data service compares its timestamp. Returns 0 on
   success, -1 on error. */
int carrier_profile_build(int carrier_id, const char *mcc, const char *mnc, const char *gid1, const char *config_dir,
                          const char *apns_path, const char *out_path, const char *ims_ip_type, int ims_signalling,
                          int without_data);

/* Sets the ims NotRoaming connectivity: Allow when IMS runs without mobile data, else the stock
   AllowIfDataServicesEnabledOrVoLTECallActive. Roaming is unchanged. Returns 1 when the file changed,
   0 when it already matched or has no such setting, -1 on error. */
int carrier_profile_set_data_gate(const char *path, int without_data);

/* Sets the ims ePDG block's SupportedService: true only while Wi-Fi calling is on. A profile with an ePDG
   block but the switch off would otherwise route LTE IMS through an interworking alias that nothing
   repairs, and IMS never registers. Same return values as carrier_profile_set_data_gate. */
int carrier_profile_set_epdg(const char *path, int on);

#ifdef __cplusplus
}
#endif

#endif /* CARRIER_PROFILE_H */
