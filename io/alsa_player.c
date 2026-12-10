#include "io/alsa_player.h"

#include <stdio.h>
#include <string.h>

int alsa_player_open(AlsaPlayer *p, uint32_t sample_rate, uint16_t channels, uint32_t latency_us) {
    memset(p, 0, sizeof(*p));
    p->sample_rate = sample_rate;
    p->channels    = channels;

    int err = snd_pcm_open(&p->pcm, "default", SND_PCM_STREAM_PLAYBACK, 0);
    if (err < 0) {
        fprintf(stderr, "[ALSA] snd_pcm_open failed: %s\n", snd_strerror(err));
        return -1;
    }

    err = snd_pcm_set_params(p->pcm,
                             SND_PCM_FORMAT_S16_LE,
                             SND_PCM_ACCESS_RW_INTERLEAVED,
                             channels,
                             sample_rate,
                             1,
                             latency_us);
    if (err < 0) {
        fprintf(stderr, "[ALSA] snd_pcm_set_params failed: %s\n", snd_strerror(err));
        snd_pcm_close(p->pcm);
        p->pcm = NULL;
        return -1;
    }
    return 0;
}

int alsa_player_write(AlsaPlayer *p, const uint8_t *pcm_data, uint32_t frames) {
    if (!p->pcm) return -1;

    uint32_t offset = 0;
    uint32_t frame_bytes = p->channels * 2; /* 16-bit */

    while (offset < frames) {
        snd_pcm_sframes_t written = snd_pcm_writei(
            p->pcm, pcm_data + offset * frame_bytes, frames - offset);
        if (written == -EPIPE) {
            p->underrun_cnt++;
            snd_pcm_prepare(p->pcm);
            continue;
        } else if (written < 0) {
            fprintf(stderr, "[ALSA] write error: %s\n", snd_strerror((int)written));
            return -1;
        }
        offset += (uint32_t)written;
    }
    return 0;
}

void alsa_player_close(AlsaPlayer *p) {
    if (p->pcm) {
        snd_pcm_drain(p->pcm);
        snd_pcm_close(p->pcm);
        p->pcm = NULL;
    }
}
