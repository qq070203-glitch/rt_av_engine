#include "buffer/jitter_buffer.h"

#include <string.h>

void jb_init(JitterBuffer *jb, uint32_t target_delay_frames) {
    memset(jb, 0, sizeof(*jb));
    pthread_mutex_init(&jb->lock, NULL);
    pthread_cond_init(&jb->cond, NULL);
    jb->next_play_seq = 1;
    jb->target_delay_frames = (target_delay_frames > 0) ? target_delay_frames : 1;
    if (jb->target_delay_frames >= JB_CAPACITY) {
        jb->target_delay_frames = JB_CAPACITY / 2;
    }
}

void jb_destroy(JitterBuffer *jb) {
    pthread_mutex_destroy(&jb->lock);
    pthread_cond_destroy(&jb->cond);
}

void jb_push(JitterBuffer *jb, uint32_t seq, const uint8_t *data, uint16_t len) {
    if (!data || len > AV_MAX_PAYLOAD) return;

    pthread_mutex_lock(&jb->lock);

    if (jb->closed) {
        pthread_mutex_unlock(&jb->lock);
        return;
    }

    if (seq < jb->next_play_seq) {
        jb->late_dropped++;
        pthread_mutex_unlock(&jb->lock);
        return;
    }

    if (seq >= jb->next_play_seq + JB_CAPACITY) {
        jb->late_dropped++;
        pthread_mutex_unlock(&jb->lock);
        return;
    }

    JbSlot *slot = &jb->slots[seq % JB_CAPACITY];
    if (slot->valid) {
        if (slot->seq == seq) {
            jb->dup_dropped++;
        } else {
            jb->late_dropped++;
        }
        pthread_mutex_unlock(&jb->lock);
        return;
    }

    slot->valid = 1;
    slot->seq   = seq;
    slot->len   = len;
    if (len > 0) {
        memcpy(slot->data, data, len);
    }
    jb->buffered_count++;

    pthread_cond_signal(&jb->cond);
    pthread_mutex_unlock(&jb->lock);
}

int jb_pop(JitterBuffer *jb, uint8_t *out_buf, uint16_t frame_bytes, int *is_silence) {
    pthread_mutex_lock(&jb->lock);

    while (!jb->started && jb->buffered_count < jb->target_delay_frames && !jb->closed) {
        pthread_cond_wait(&jb->cond, &jb->lock);
    }
    jb->started = 1;

    JbSlot *slot = &jb->slots[jb->next_play_seq % JB_CAPACITY];
    if (slot->valid && slot->seq == jb->next_play_seq) {
        uint16_t copy_len = (slot->len <= frame_bytes) ? slot->len : frame_bytes;
        memcpy(out_buf, slot->data, copy_len);
        if (copy_len < frame_bytes) {
            memset(out_buf + copy_len, 0, frame_bytes - copy_len);
        }
        slot->valid = 0;
        jb->buffered_count--;
        jb->next_play_seq++;
        jb->played_ok++;
        if (is_silence) *is_silence = 0;
        pthread_mutex_unlock(&jb->lock);
        return 1;
    }

    if (jb->closed && jb->buffered_count == 0) {
        pthread_mutex_unlock(&jb->lock);
        return 0;
    }

    memset(out_buf, 0, frame_bytes);
    jb->next_play_seq++;
    jb->plc_silence++;
    if (is_silence) *is_silence = 1;
    pthread_mutex_unlock(&jb->lock);
    return 1;
}

void jb_close(JitterBuffer *jb) {
    pthread_mutex_lock(&jb->lock);
    jb->closed = 1;
    pthread_cond_broadcast(&jb->cond);
    pthread_mutex_unlock(&jb->lock);
}
