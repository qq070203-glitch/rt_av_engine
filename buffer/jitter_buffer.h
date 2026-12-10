#ifndef BUFFER_JITTER_BUFFER_H
#define BUFFER_JITTER_BUFFER_H

#include "protocol/av_packet.h"
#include <pthread.h>
#include <stdint.h>

#define JB_CAPACITY 64

typedef struct {
    int      valid;
    uint32_t seq;
    uint16_t len;
    uint8_t  data[AV_MAX_PAYLOAD];
} JbSlot;

typedef struct {
    pthread_mutex_t lock;
    pthread_cond_t  cond;
    JbSlot          slots[JB_CAPACITY];
    uint32_t        next_play_seq;
    uint32_t        target_delay_frames;
    uint32_t        buffered_count;
    int             started;
    int             closed;

    uint32_t        played_ok;
    uint32_t        plc_silence;
    uint32_t        late_dropped;
    uint32_t        dup_dropped;
} JitterBuffer;

void jb_init(JitterBuffer *jb, uint32_t target_delay_frames);
void jb_destroy(JitterBuffer *jb);
void jb_push(JitterBuffer *jb, uint32_t seq, const uint8_t *data, uint16_t len);
int  jb_pop(JitterBuffer *jb, uint8_t *out_buf, uint16_t frame_bytes, int *is_silence);
void jb_close(JitterBuffer *jb);

#endif
