#ifndef PROTOCOL_AV_PACKET_H
#define PROTOCOL_AV_PACKET_H

#include <stdint.h>

#define AV_MAX_PAYLOAD         4096
#define VIDEO_MAX_FRAG_PAYLOAD 1200

#define MEDIA_TYPE_AUDIO 1
#define MEDIA_TYPE_VIDEO 2

#define CODEC_TYPE_PCM   1
#define CODEC_TYPE_OPUS  2
#define CODEC_TYPE_H264  3

typedef struct __attribute__((packed)) {
    uint8_t  media_type;
    uint8_t  codec_type;
    uint16_t payload_len;
    uint32_t seq;
    uint32_t timestamp_ms;
} AvPacketHeader;

typedef struct __attribute__((packed)) {
    uint32_t frame_id;
    uint8_t  frag_idx;
    uint8_t  frag_total;
    uint8_t  is_keyframe;
    uint8_t  reserved;
} VideoFragHeader;

#endif
