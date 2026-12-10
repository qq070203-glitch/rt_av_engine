#ifndef IO_WAV_READER_H
#define IO_WAV_READER_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

typedef struct {
    uint32_t sample_rate;
    uint16_t bits_per_sample;
    uint16_t channels;
    uint32_t data_bytes;
    uint32_t frame_bytes_20ms;
    uint32_t total_frames_20ms;
} WavInfo;

typedef struct {
    FILE   *fp;
    WavInfo info;
    uint32_t bytes_read;
} WavReader;

int wav_generate_test_file(const char *path);
int wav_reader_open(WavReader *reader, const char *path);
int wav_reader_read_frame(WavReader *reader, uint8_t *out_buf, size_t buf_size);
void wav_reader_close(WavReader *reader);

#endif
