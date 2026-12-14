#include "io/opus_codec.h"

#include <stdio.h>
#include <string.h>

int opus_enc_init(OpusEncWrapper *w, uint32_t sample_rate, uint16_t channels, int bitrate_bps) {
    memset(w, 0, sizeof(*w));
    w->sample_rate = sample_rate;
    w->channels    = channels;

    int err = 0;
    w->enc = opus_encoder_create((opus_int32)sample_rate, (int)channels,
                                 OPUS_APPLICATION_VOIP, &err);
    if (err != OPUS_OK || !w->enc) {
        fprintf(stderr, "[OpusEnc] create failed: %s\n", opus_strerror(err));
        return -1;
    }

    opus_encoder_ctl(w->enc, OPUS_SET_BITRATE(bitrate_bps));
    opus_encoder_ctl(w->enc, OPUS_SET_INBAND_FEC(1));
    opus_encoder_ctl(w->enc, OPUS_SET_PACKET_LOSS_PERC(5));
    return 0;
}

int opus_enc_encode(OpusEncWrapper *w, const int16_t *pcm, int frame_samples,
                    uint8_t *out_buf, int max_out_bytes) {
    if (!w->enc) return -1;
    int n = opus_encode(w->enc, pcm, frame_samples, out_buf, max_out_bytes);
    if (n < 0) {
        fprintf(stderr, "[OpusEnc] encode error: %s\n", opus_strerror(n));
        return -1;
    }
    return n;
}

void opus_enc_destroy(OpusEncWrapper *w) {
    if (w->enc) {
        opus_encoder_destroy(w->enc);
        w->enc = NULL;
    }
}

int opus_dec_init(OpusDecWrapper *w, uint32_t sample_rate, uint16_t channels) {
    memset(w, 0, sizeof(*w));
    w->sample_rate = sample_rate;
    w->channels    = channels;

    int err = 0;
    w->dec = opus_decoder_create((opus_int32)sample_rate, (int)channels, &err);
    if (err != OPUS_OK || !w->dec) {
        fprintf(stderr, "[OpusDec] create failed: %s\n", opus_strerror(err));
        return -1;
    }
    return 0;
}

int opus_dec_decode(OpusDecWrapper *w, const uint8_t *opus_data, int in_bytes,
                    int16_t *pcm_out, int frame_samples) {
    if (!w->dec) return -1;
    int decoded = opus_decode(w->dec, opus_data, in_bytes, pcm_out, frame_samples, 0);
    if (decoded < 0) {
        fprintf(stderr, "[OpusDec] decode error: %s\n", opus_strerror(decoded));
        return -1;
    }
    return decoded;
}

void opus_dec_destroy(OpusDecWrapper *w) {
    if (w->dec) {
        opus_decoder_destroy(w->dec);
        w->dec = NULL;
    }
}
