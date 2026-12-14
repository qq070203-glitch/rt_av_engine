#include "buffer/video_assembler.hpp"

#include <utility>

void VideoAssembler::push_fragment(uint32_t frame_id, uint32_t pts_ms,
                                   uint8_t frag_idx, uint8_t frag_total,
                                   bool is_keyframe, std::vector<uint8_t> frag_data) {
    if (frag_total == 0 || frag_idx >= frag_total) return;

    std::lock_guard<std::mutex> guard(mutex_);
    if (closed_) return;

    stats_.frags_received++;
    if (frame_id > newest_frame_id_) {
        newest_frame_id_ = frame_id;
        for (auto it = pending_.begin(); it != pending_.end(); ) {
            if (it->first + 4 < newest_frame_id_) {
                stats_.incomplete_dropped++;
                it = pending_.erase(it);
            } else {
                ++it;
            }
        }
    }

    PendingFrame& pf = pending_[frame_id];
    if (pf.frag_total == 0) {
        pf.pts_ms      = pts_ms;
        pf.is_keyframe = is_keyframe;
        pf.frag_total  = frag_total;
        pf.frags.resize(frag_total);
        pf.has_frag.assign(frag_total, false);
    }

    if (!pf.has_frag[frag_idx]) {
        pf.has_frag[frag_idx] = true;
        pf.frags[frag_idx]    = std::move(frag_data);
        pf.received_count++;
    }

    if (pf.received_count == pf.frag_total) {
        VideoFrame complete;
        complete.frame_id    = frame_id;
        complete.pts_ms      = pf.pts_ms;
        complete.is_keyframe = pf.is_keyframe;

        size_t total_bytes = 0;
        for (const auto& f : pf.frags) total_bytes += f.size();
        complete.data.reserve(total_bytes);
        for (const auto& f : pf.frags) {
            complete.data.insert(complete.data.end(), f.begin(), f.end());
        }

        pending_.erase(frame_id);
        ready_q_.push_back(std::move(complete));
        stats_.frames_assembled++;
        cv_.notify_one();
    }
}

bool VideoAssembler::pop_frame(VideoFrame& out) {
    std::unique_lock<std::mutex> lock(mutex_);
    cv_.wait(lock, [this]() { return !ready_q_.empty() || closed_; });

    if (ready_q_.empty()) return false;

    out = std::move(ready_q_.front());
    ready_q_.pop_front();
    return true;
}

void VideoAssembler::close() {
    std::lock_guard<std::mutex> guard(mutex_);
    closed_ = true;
    cv_.notify_all();
}

VideoStats VideoAssembler::stats() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return stats_;
}
