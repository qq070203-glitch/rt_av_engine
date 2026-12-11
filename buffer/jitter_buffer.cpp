#include "buffer/jitter_buffer.hpp"

#include <algorithm>
#include <utility>

JitterBuffer::JitterBuffer(uint32_t target_delay_frames)
    : target_delay_frames_(target_delay_frames > 0 ? target_delay_frames : 1) {
    if (target_delay_frames_ >= kCapacity) {
        target_delay_frames_ = kCapacity / 2;
    }
}

void JitterBuffer::push(uint32_t seq, std::vector<uint8_t> data) {
    std::lock_guard<std::mutex> guard(mutex_);

    if (closed_) return;

    if (seq < next_play_seq_ || seq >= next_play_seq_ + kCapacity) {
        stats_.late_dropped++;
        return;
    }

    Slot& slot = slots_[seq % kCapacity];
    if (slot.valid) {
        if (slot.seq == seq) {
            stats_.dup_dropped++;
        } else {
            stats_.late_dropped++;
        }
        return;
    }

    slot.valid = true;
    slot.seq   = seq;
    slot.data  = std::move(data);
    buffered_count_++;

    cv_.notify_one();
}

bool JitterBuffer::pop(std::vector<uint8_t>& out_buf, uint16_t frame_bytes, bool& is_silence) {
    std::unique_lock<std::mutex> lock(mutex_);

    cv_.wait(lock, [this]() {
        return started_ || buffered_count_ >= target_delay_frames_ || closed_;
    });
    started_ = true;

    out_buf.assign(frame_bytes, 0);

    Slot& slot = slots_[next_play_seq_ % kCapacity];
    if (slot.valid && slot.seq == next_play_seq_) {
        size_t copy_len = std::min<size_t>(slot.data.size(), frame_bytes);
        std::copy_n(slot.data.begin(), copy_len, out_buf.begin());
        slot.valid = false;
        slot.data.clear();
        buffered_count_--;
        next_play_seq_++;
        stats_.played_ok++;
        is_silence = false;
        return true;
    }

    if (closed_ && buffered_count_ == 0) {
        return false;
    }

    next_play_seq_++;
    stats_.plc_silence++;
    is_silence = true;
    return true;
}

void JitterBuffer::close() {
    std::lock_guard<std::mutex> guard(mutex_);
    closed_ = true;
    cv_.notify_all();
}

JbStats JitterBuffer::stats() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return stats_;
}
