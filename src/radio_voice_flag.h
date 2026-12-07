#ifndef RADIO_VOICE_FLAG_H
#define RADIO_VOICE_FLAG_H

extern int g_force_ims_voice;

unsigned long radio_voice_flag_next(unsigned long service, int ims_up);
void radio_voice_flag_sync(int allowed);

#endif /* RADIO_VOICE_FLAG_H */
