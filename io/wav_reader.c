#include "io/wav_reader.h"

#include <math.h>
#include <string.h>

int wav_generate_test_file(const char *path) {
    const uint32_t sample_rate = 48000;
    const uint16_t channels    = 1;
    const uint16_t bits        = 16;
    const uint32_t duration_s  = 2;
    const uint32_t total_samples = sample_rate * duration_s;

    FILE *fp = fopen(path, "wb");
    if (!fp) {
        perror("fopen wav_generate");
        return -1;
    }

    uint32_t data_size   = total_samples * channels * (bits / 8);
    uint32_t riff_size   = 36 + data_size;
    uint16_t audio_fmt   = 1;
    uint32_t fmt_size    = 16;
    uint16_t block_align = channels * (bits / 8);
    uint32_t byte_rate   = sample_rate * block_align;

    uint8_t hdr[44];
    memcpy(hdr + 0,  "RIFF", 4);
    memcpy(hdr + 4,  &riff_size, 4);
    memcpy(hdr + 8,  "WAVE", 4);
    memcpy(hdr + 12, "fmt ", 4);
    memcpy(hdr + 16, &fmt_size, 4);
    memcpy(hdr + 20, &audio_fmt, 2);
    memcpy(hdr + 22, &channels, 2);
    memcpy(hdr + 24, &sample_rate, 4);
    memcpy(hdr + 28, &byte_rate, 4);
    memcpy(hdr + 32, &block_align, 2);
    memcpy(hdr + 34, &bits, 2);
    memcpy(hdr + 36, "data", 4);
    memcpy(hdr + 40, &data_size, 4);

    fwrite(hdr, 1, sizeof(hdr), fp);

    const double two_pi = 6.28318530717958647692;
    for (uint32_t i = 0; i < total_samples; i++) {
        double freq = (i < sample_rate) ? 440.0 : 587.33; /* A4 then D5 */
        int16_t s = (int16_t)(sin(two_pi * freq * i / sample_rate) * 12000.0);
        fwrite(&s, sizeof(s), 1, fp);
    }
    fclose(fp);
    return 0;
}

int wav_reader_open(WavReader *reader, const char *path) {
    memset(reader, 0, sizeof(*reader));
    reader->fp = fopen(path, "rb");
    if (!reader->fp) {
        perror("fopen wav");
        return -1;
    }

    uint8_t hdr[44];
    if (fread(hdr, 1, sizeof(hdr), reader->fp) != sizeof(hdr)) {
        fclose(reader->fp);
        return -1;
    }
    if (memcmp(hdr, "RIFF", 4) != 0 || memcmp(hdr + 8, "WAVE", 4) != 0) {
        fprintf(stderr, "[WAV] invalid WAV header\n");
        fclose(reader->fp);
        return -1;
    }

    memcpy(&reader->info.channels,        hdr + 22, 2);
    memcpy(&reader->info.sample_rate,     hdr + 24, 4);
    memcpy(&reader->info.bits_per_sample, hdr + 34, 2);
    memcpy(&reader->info.data_bytes,      hdr + 40, 4);

    reader->info.frame_bytes_20ms =
        (reader->info.sample_rate / 50) *
        reader->info.channels *
        (reader->info.bits_per_sample / 8);

    reader->info.total_frames_20ms =
        (reader->info.data_bytes + reader->info.frame_bytes_20ms - 1) /
        reader->info.frame_bytes_20ms;

    return 0;
}

int wav_reader_read_frame(WavReader *reader, uint8_t *out_buf, size_t buf_size) {
    uint32_t fbytes = reader->info.frame_bytes_20ms;
    if (fbytes > buf_size || reader->bytes_read >= reader->info.data_bytes) {
        return 0;
    }

    uint32_t remaining = reader->info.data_bytes - reader->bytes_read;
    uint32_t to_read = (remaining < fbytes) ? remaining : fbytes;

    size_t n = fread(out_buf, 1, to_read, reader->fp);
    if (n == 0) return 0;

    if (n < fbytes) {
        memset(out_buf + n, 0, fbytes - n);
    }
    reader->bytes_read += (uint32_t)n;
    return (int)fbytes;
}

void wav_reader_close(WavReader *reader) {
    if (reader->fp) {
        fclose(reader->fp);
        reader->fp = NULL;
    }
}
