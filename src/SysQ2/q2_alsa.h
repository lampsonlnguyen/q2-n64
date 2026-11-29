/* SPDX-License-Identifier: GPL-2.0-or-later
 * The handful of alsa-lib calls the player makes, declared against the Q2's own
 * libasound.so.2 (alsa-lib 1.x ABI), so the build needs no ALSA headers. */
#ifndef Q2_ALSA_H
#define Q2_ALSA_H
#ifdef __cplusplus
extern "C" {
#endif
typedef struct _snd_pcm snd_pcm_t;
typedef long snd_pcm_sframes_t;
typedef unsigned long snd_pcm_uframes_t;
enum { SND_PCM_STREAM_PLAYBACK = 0 };
enum { SND_PCM_NONBLOCK = 0x1 };
enum { SND_PCM_FORMAT_S16_LE = 2 };
enum { SND_PCM_ACCESS_RW_INTERLEAVED = 3 };
int snd_pcm_open(snd_pcm_t **pcm, const char *name, int stream, int mode);
int snd_pcm_set_params(snd_pcm_t *pcm, int format, int access, unsigned int channels,
                       unsigned int rate, int soft_resample, unsigned int latency);
snd_pcm_sframes_t snd_pcm_writei(snd_pcm_t *pcm, const void *buffer, snd_pcm_uframes_t size);
int snd_pcm_recover(snd_pcm_t *pcm, int err, int silent);
int snd_pcm_drop(snd_pcm_t *pcm);
int snd_pcm_prepare(snd_pcm_t *pcm);
int snd_pcm_close(snd_pcm_t *pcm);
#ifdef __cplusplus
}
#endif
#endif
