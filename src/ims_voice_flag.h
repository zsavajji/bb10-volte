#ifndef IMS_VOICE_FLAG_H
#define IMS_VOICE_FLAG_H

extern int g_force_ims_voice;

unsigned long ims_voice_flag_next(unsigned long service, int ims_up);
void ims_voice_flag_sync(int allowed);

#endif /* IMS_VOICE_FLAG_H */
