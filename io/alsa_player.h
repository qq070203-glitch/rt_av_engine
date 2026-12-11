#ifndef IO_ALSA_PLAYER_H
#define IO_ALSA_PLAYER_H

#include <alsa/asoundlib.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    snd_pcm_t *pcm;
    uint32_t   sample_rate;
    uint16_t   channels;
    uint32_t   underrun_cnt;
} AlsaPlayer;

int  alsa_player_open(AlsaPlayer *p, uint32_t sample_rate, uint16_t channels, uint32_t latency_us);
int  alsa_player_write(AlsaPlayer *p, const uint8_t *pcm_data, uint32_t frames);
void alsa_player_close(AlsaPlayer *p);

#ifdef __cplusplus
}
#endif

#endif
