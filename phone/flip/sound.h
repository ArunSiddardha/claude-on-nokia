#ifndef SOUND_H
#define SOUND_H
/* Loudspeaker playback, mono S16. buf must be 32-byte aligned, bytes a multiple of 320. */
int sound_start(const void *buf, unsigned bytes, unsigned rate, unsigned gain);
int sound_poll(void);	/* 1 = playing, 0 = idle; switches off at the end */
void sound_stop(void);
void mic_start(void *left, void *right, unsigned bytes, unsigned gain);
unsigned mic_stop(void);
#endif
