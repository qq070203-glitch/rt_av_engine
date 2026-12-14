#ifndef BUFFER_VIDEO_ASSEMBLER_HPP
#define BUFFER_VIDEO_ASSEMBLER_HPP

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <unordered_map>
#include <vector>

struct VideoFrame {
    uint32_t             frame_id    = 0;
    uint32_t             pts_ms      = 0;
    bool                 is_keyframe = false;
    std::vector<uint8_t> data;
};

struct VideoStats {
    uint32_t frags_received     = 0;
    uint32_t frames_assembled   = 0;
    uint32_t incomplete_dropped = 0;
};

class VideoAssembler {
public:
    VideoAssembler() = default;
    VideoAssembler(const VideoAssembler&) = delete;
    VideoAssembler& operator=(const VideoAssembler&) = delete;

    void push_fragment(uint32_t frame_id, uint32_t pts_ms,
                       uint8_t frag_idx, uint8_t frag_total,
                       bool is_keyframe, std::vector<uint8_t> frag_data);
    bool pop_frame(VideoFrame& out);
    void close();
    VideoStats stats() const;

private:
    struct PendingFrame {
        uint32_t                          pts_ms         = 0;
        bool                              is_keyframe    = false;
        uint8_t                           frag_total     = 0;
        uint8_t                           received_count = 0;
        std::vector<std::vector<uint8_t>> frags;
        std::vector<bool>                 has_frag;
    };

    mutable std::mutex                      mutex_;
    std::condition_variable                 cv_;
    std::unordered_map<uint32_t, PendingFrame> pending_;
    std::deque<VideoFrame>                  ready_q_;
    uint32_t                                newest_frame_id_ = 0;
    bool                                    closed_          = false;
    VideoStats                              stats_;
};

#endif
