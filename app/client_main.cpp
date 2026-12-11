#include "buffer/jitter_buffer.hpp"
#include "io/alsa_player.h"
#include "protocol/av_packet.h"
#include "protocol/ctrl_proto.h"
#include "transport/tcp_ctrl.h"
#include "transport/udp_media.h"

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <unistd.h>
#include <unordered_set>
#include <utility>
#include <vector>

class SocketGuard {
public:
    explicit SocketGuard(int fd) : fd_(fd) {}
    ~SocketGuard() {
        if (fd_ >= 0) ::close(fd_);
    }
    SocketGuard(const SocketGuard&) = delete;
    SocketGuard& operator=(const SocketGuard&) = delete;

    int get() const { return fd_; }

private:
    int fd_;
};

static void write_wav_header(FILE* fp, uint32_t sample_rate, uint16_t bits,
                             uint16_t channels, uint32_t data_bytes) {
    uint32_t riff_size   = 36 + data_bytes;
    uint32_t fmt_size    = 16;
    uint16_t audio_fmt   = 1;
    uint16_t block_align = static_cast<uint16_t>(channels * (bits / 8));
    uint32_t byte_rate   = sample_rate * block_align;

    uint8_t hdr[44];
    std::memcpy(hdr + 0,  "RIFF", 4);
    std::memcpy(hdr + 4,  &riff_size, 4);
    std::memcpy(hdr + 8,  "WAVE", 4);
    std::memcpy(hdr + 12, "fmt ", 4);
    std::memcpy(hdr + 16, &fmt_size, 4);
    std::memcpy(hdr + 20, &audio_fmt, 2);
    std::memcpy(hdr + 22, &channels, 2);
    std::memcpy(hdr + 24, &sample_rate, 4);
    std::memcpy(hdr + 28, &byte_rate, 4);
    std::memcpy(hdr + 32, &block_align, 2);
    std::memcpy(hdr + 34, &bits, 2);
    std::memcpy(hdr + 36, "data", 4);
    std::memcpy(hdr + 40, &data_bytes, 4);

    std::fseek(fp, 0, SEEK_SET);
    std::fwrite(hdr, 1, sizeof(hdr), fp);
}

int main(int argc, char* argv[]) {
    std::signal(SIGPIPE, SIG_IGN);

    const char* server_ip = "127.0.0.1";
    int delay_ms = 100;
    const char* out_path = nullptr;
    bool use_alsa = true;
    bool enable_nack = true;

    for (int i = 1; i < argc; i++) {
        if (std::strcmp(argv[i], "--delay") == 0 && i + 1 < argc) {
            delay_ms = std::atoi(argv[++i]);
        } else if (std::strcmp(argv[i], "--out") == 0 && i + 1 < argc) {
            out_path = argv[++i];
        } else if (std::strcmp(argv[i], "--no-audio") == 0) {
            use_alsa = false;
        } else if (std::strcmp(argv[i], "--no-nack") == 0) {
            enable_nack = false;
        } else if (std::strcmp(argv[i], "--nack") == 0) {
            enable_nack = true;
        } else {
            server_ip = argv[i];
        }
    }

    uint32_t delay_frames = (delay_ms >= 20) ? static_cast<uint32_t>(delay_ms / 20) : 1;

    SocketGuard udp_sock(udp_create_socket(DEFAULT_UDP_PORT, 1000));
    if (udp_sock.get() < 0) return 1;

    SocketGuard tcp_fd(tcp_connect_server(server_ip, CTRL_PORT));
    if (tcp_fd.get() < 0) return 1;

    char cmd[CTRL_MAX_MSG];
    std::snprintf(cmd, sizeof(cmd), "START %d", DEFAULT_UDP_PORT);
    if (tcp_send_msg(tcp_fd.get(), cmd) != 0) return 1;

    char reply[CTRL_MAX_MSG];
    if (tcp_recv_msg(tcp_fd.get(), reply, sizeof(reply)) <= 0) {
        std::fprintf(stderr, "[Client] failed to receive handshake\n");
        return 1;
    }

    uint32_t rate = 0, bits = 0, ch = 0, total_frames = 0;
    if (std::sscanf(reply, "OK %u %u %u %u", &rate, &bits, &ch, &total_frames) != 4) {
        std::fprintf(stderr, "[Client] bad reply: %s\n", reply);
        return 1;
    }

    uint16_t frame_bytes   = static_cast<uint16_t>((rate / 50) * ch * (bits / 8));
    uint32_t frame_samples = rate / 50;

    std::printf("[Client v2.0-C++14] TCP OK: %u Hz, %u-bit, %u ch, %u frames | JB=%dms | NACK=%s | ALSA=%s\n",
                rate, bits, ch, total_frames, delay_ms,
                enable_nack ? "ON" : "OFF", use_alsa ? "ON" : "OFF");

    AlsaPlayer player;
    std::memset(&player, 0, sizeof(player));
    if (use_alsa) {
        if (alsa_player_open(&player, rate, static_cast<uint16_t>(ch), 60000) != 0) {
            std::fprintf(stderr, "[Client] ALSA open failed, falling back to --no-audio\n");
            use_alsa = false;
        }
    }

    FILE* out_fp = nullptr;
    if (out_path) {
        out_fp = std::fopen(out_path, "wb");
        if (out_fp) {
            uint8_t zero_hdr[44] = {0};
            std::fwrite(zero_hdr, 1, sizeof(zero_hdr), out_fp);
        }
    }

    JitterBuffer jb(delay_frames);
    uint32_t recv_cnt = 0;
    uint32_t nack_sent = 0;

    std::thread recv_thread([&]() {
        AvPacketHeader hdr;
        std::vector<uint8_t> payload(AV_MAX_PAYLOAD);
        uint32_t max_seen_seq = 0;
        std::unordered_set<uint32_t> nack_sent_set;

        while (true) {
            int r = udp_recv_av_packet(udp_sock.get(), &hdr, payload.data(), payload.size());
            if (r == 0) break;
            if (r < 0) continue;

            recv_cnt++;

            if (enable_nack && hdr.seq > max_seen_seq + 1) {
                for (uint32_t m = max_seen_seq + 1; m < hdr.seq; m++) {
                    if (nack_sent_set.insert(m).second) {
                        char nack_msg[CTRL_MAX_MSG];
                        std::snprintf(nack_msg, sizeof(nack_msg), "NACK %u", m);
                        if (tcp_send_msg(tcp_fd.get(), nack_msg) == 0) {
                            nack_sent++;
                        }
                    }
                }
            }
            max_seen_seq = std::max(max_seen_seq, hdr.seq);

            std::vector<uint8_t> frame(payload.begin(), payload.begin() + hdr.payload_len);
            jb.push(hdr.seq, std::move(frame));
        }
        jb.close();
    });

    std::vector<uint8_t> pcm_frame;
    uint32_t data_bytes = 0;
    uint32_t play_seq = 1;
    bool is_silence = false;

    using clock = std::chrono::steady_clock;
    auto next_tick = clock::now();

    while (play_seq <= total_frames && jb.pop(pcm_frame, frame_bytes, is_silence)) {
        if (play_seq == 1) {
            next_tick = clock::now();
        }
        if (use_alsa) {
            alsa_player_write(&player, pcm_frame.data(), frame_samples);
        }
        if (out_fp) {
            std::fwrite(pcm_frame.data(), 1, frame_bytes, out_fp);
            data_bytes += frame_bytes;
        }
        next_tick += std::chrono::milliseconds(20);
        std::this_thread::sleep_until(next_tick);
        play_seq++;
    }

    recv_thread.join();

    if (use_alsa) {
        alsa_player_close(&player);
    }
    if (out_fp) {
        write_wav_header(out_fp, rate, static_cast<uint16_t>(bits),
                         static_cast<uint16_t>(ch), data_bytes);
        std::fclose(out_fp);
    }

    JbStats st = jb.stats();
    std::printf("[Summary] delay=%dms | nack=%s(%u sent) | expected=%u | udp_recv=%u | played_ok=%u | plc_silence=%u | late_dropped=%u | dup_dropped=%u | alsa_underruns=%u\n",
                delay_ms, enable_nack ? "ON" : "OFF", nack_sent, total_frames,
                recv_cnt, st.played_ok, st.plc_silence, st.late_dropped,
                st.dup_dropped, player.underrun_cnt);

    tcp_send_msg(tcp_fd.get(), "STOP");
    return 0;
}
