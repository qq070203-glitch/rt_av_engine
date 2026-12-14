#ifndef IO_OPUS_CODEC_H
#define IO_OPUS_CODEC_H

#include <opus/opus.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    OpusEncoder *enc;
    uint32_t     sample_rate;
    uint16_t     channels;
} OpusEncWrapper;

typedef struct {
    OpusDecoder *dec;
    uint32_t     sample_rate;
    uint16_t     channels;
} OpusDecWrapper;

int  opus_enc_init(OpusEncWrapper *w, uint32_t sample_rate, uint16_t channels, int bitrate_bps);
int  opus_enc_encode(OpusEncWrapper *w, const int16_t *pcm, int frame_samples,
                     uint8_t *out_buf, int max_out_bytes);
void opus_enc_destroy(OpusEncWrapper *w);

int  opus_dec_init(OpusDecWrapper *w, uint32_t sample_rate, uint16_t channels);
int  opus_dec_decode(OpusDecWrapper *w, const uint8_t *opus_data, int in_bytes,
                     int16_t *pcm_out, int frame_samples);
void opus_dec_destroy(OpusDecWrapper *w);

#ifdef __cplusplus
}
#endif

#endif
