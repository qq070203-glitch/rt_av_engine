#ifndef BUFFER_JITTER_BUFFER_HPP
#define BUFFER_JITTER_BUFFER_HPP

#include <array>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <vector>

struct JbStats {
    uint32_t played_ok    = 0;
    uint32_t plc_silence  = 0;
    uint32_t late_dropped = 0;
    uint32_t dup_dropped  = 0;
};

class JitterBuffer {
public:
    static constexpr size_t kCapacity = 64;

    explicit JitterBuffer(uint32_t target_delay_frames);

    JitterBuffer(const JitterBuffer&) = delete;
    JitterBuffer& operator=(const JitterBuffer&) = delete;

    void push(uint32_t seq, std::vector<uint8_t> data);
    bool pop(std::vector<uint8_t>& out_buf, uint16_t frame_bytes, bool& is_silence);
    void close();
    JbStats stats() const;

private:
    struct Slot {
        bool                 valid = false;
        uint32_t             seq   = 0;
        std::vector<uint8_t> data;
    };

    mutable std::mutex          mutex_;
    std::condition_variable     cv_;
    std::array<Slot, kCapacity> slots_;
    uint32_t                    next_play_seq_       = 1;
    uint32_t                    target_delay_frames_ = 1;
    uint32_t                    buffered_count_      = 0;
    bool                        started_             = false;
    bool                        closed_              = false;
    JbStats                     stats_;
};

#endif
