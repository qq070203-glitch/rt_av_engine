#include "buffer/jitter_buffer.hpp"
#include "buffer/video_assembler.hpp"
#include "io/alsa_player.h"
#include "io/opus_codec.h"
#include "protocol/av_packet.h"
#include "protocol/ctrl_proto.h"
#include "transport/tcp_ctrl.h"
#include "transport/udp_media.h"

#include <algorithm>
#include <arpa/inet.h>
#include <atomic>
#include <chrono>
#include <cmath>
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
    const char* codec_arg = "opus";

    for (int i = 1; i < argc; i++) {
        if (std::strcmp(argv[i], "--delay") == 0 && i + 1 < argc) {
            delay_ms = std::atoi(argv[++i]);
        } else if (std::strcmp(argv[i], "--out") == 0 && i + 1 < argc) {
            out_path = argv[++i];
        } else if (std::strcmp(argv[i], "--codec") == 0 && i + 1 < argc) {
            codec_arg = argv[++i];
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
    std::snprintf(cmd, sizeof(cmd), "START %d %s", DEFAULT_UDP_PORT, codec_arg);
    if (tcp_send_msg(tcp_fd.get(), cmd) != 0) return 1;

    char reply[CTRL_MAX_MSG];
    if (tcp_recv_msg(tcp_fd.get(), reply, sizeof(reply)) <= 0) {
        std::fprintf(stderr, "[Client] failed to receive handshake\n");
        return 1;
    }

    uint32_t rate = 0, bits = 0, ch = 0, total_audio = 0, total_video = 0;
    char srv_codec[16] = {0};
    if (std::sscanf(reply, "OK %u %u %u %u %15s %u",
                    &rate, &bits, &ch, &total_audio, srv_codec, &total_video) != 6) {
        std::fprintf(stderr, "[Client] bad reply: %s\n", reply);
        return 1;
    }

    bool use_opus = (std::strcmp(srv_codec, "opus") == 0);
    uint16_t frame_bytes   = static_cast<uint16_t>((rate / 50) * ch * (bits / 8));
    uint32_t frame_samples = rate / 50;

    std::printf("[Client v3.0] TCP OK: %u Hz, %u-bit, %u ch | Audio=%u (%s) | Video=%u (H264 FU-A) | JB=%dms | NACK=%s | ALSA=%s\n",
                rate, bits, ch, total_audio, use_opus ? "OPUS" : "PCM",
                total_video, delay_ms, enable_nack ? "ON" : "OFF", use_alsa ? "ON" : "OFF");

    OpusDecWrapper opus_dec;
    std::memset(&opus_dec, 0, sizeof(opus_dec));
    if (use_opus) {
        if (opus_dec_init(&opus_dec, rate, static_cast<uint16_t>(ch)) != 0) return 1;
    }

    AlsaPlayer player;
    std::memset(&player, 0, sizeof(player));
    if (use_alsa) {
        if (alsa_player_open(&player, rate, static_cast<uint16_t>(ch), 60000) != 0) {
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
    VideoAssembler va;

    std::atomic<uint32_t> audio_clock_ms(0);
    std::atomic<bool> audio_started(false);
    uint32_t audio_recv_cnt = 0, audio_wire_bytes = 0, nack_sent = 0;

    std::thread recv_thread([&]() {
        AvPacketHeader hdr;
        std::vector<uint8_t> payload(AV_MAX_PAYLOAD);
        uint32_t max_seen_seq = 0;
        std::unordered_set<uint32_t> nack_sent_set;

        while (true) {
            int r = udp_recv_av_packet(udp_sock.get(), &hdr, payload.data(), payload.size());
            if (r == 0) break;
            if (r < 0) continue;

            if (hdr.media_type == MEDIA_TYPE_AUDIO) {
                audio_recv_cnt++;
                audio_wire_bytes += hdr.payload_len;

                if (enable_nack && hdr.seq > max_seen_seq + 1) {
                    for (uint32_t m = max_seen_seq + 1; m < hdr.seq; m++) {
                        if (nack_sent_set.insert(m).second) {
                            char nack_msg[CTRL_MAX_MSG];
                            std::snprintf(nack_msg, sizeof(nack_msg), "NACK %u", m);
                            if (tcp_send_msg(tcp_fd.get(), nack_msg) == 0) nack_sent++;
                        }
                    }
                }
                max_seen_seq = std::max(max_seen_seq, hdr.seq);

                std::vector<uint8_t> frame(payload.begin(), payload.begin() + hdr.payload_len);
                jb.push(hdr.seq, std::move(frame));
            } else if (hdr.media_type == MEDIA_TYPE_VIDEO) {
                if (hdr.payload_len < sizeof(VideoFragHeader)) continue;
                VideoFragHeader vhdr;
                std::memcpy(&vhdr, payload.data(), sizeof(vhdr));
                uint32_t fid = ntohl(vhdr.frame_id);

                std::vector<uint8_t> fdata(payload.begin() + sizeof(vhdr),
                                           payload.begin() + hdr.payload_len);
                va.push_fragment(fid, hdr.timestamp_ms,
                                 vhdr.frag_idx, vhdr.frag_total,
                                 vhdr.is_keyframe != 0, std::move(fdata));
            }
        }
        jb.close();
        va.close();
    });

    uint32_t v_rendered = 0, v_waited = 0, v_dropped = 0;
    uint64_t av_diff_abs_sum = 0;

    std::thread video_sync_thread([&]() {
        VideoFrame vf;
        while (va.pop_frame(vf)) {
            while (!audio_started.load()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            int32_t diff = static_cast<int32_t>(vf.pts_ms) -
                           static_cast<int32_t>(audio_clock_ms.load());
            if (diff > 20) {
                v_waited++;
                std::this_thread::sleep_for(std::chrono::milliseconds(diff));
                diff = static_cast<int32_t>(vf.pts_ms) -
                       static_cast<int32_t>(audio_clock_ms.load());
            } else if (diff < -40) {
                v_dropped++;
                continue;
            }
            v_rendered++;
            av_diff_abs_sum += static_cast<uint64_t>(std::abs(diff));
        }
    });

    std::vector<uint8_t> encoded_or_pcm;
    std::vector<int16_t> decoded_pcm(frame_samples * ch, 0);
    uint32_t data_bytes = 0, play_seq = 1;
    uint64_t dec_us_total = 0;
    bool is_silence = false;

    using clock = std::chrono::steady_clock;
    auto next_tick = clock::now();

    while (play_seq <= total_audio &&
           jb.pop(encoded_or_pcm, frame_bytes, is_silence)) {
        if (play_seq == 1) {
            next_tick = clock::now();
            audio_started.store(true);
        }

        const uint8_t* pcm_ptr = nullptr;
        if (use_opus) {
            auto t0 = clock::now();
            if (is_silence) {
                opus_dec_decode(&opus_dec, nullptr, 0, decoded_pcm.data(),
                                static_cast<int>(frame_samples));
            } else {
                opus_dec_decode(&opus_dec, encoded_or_pcm.data(),
                                static_cast<int>(encoded_or_pcm.size()),
                                decoded_pcm.data(), static_cast<int>(frame_samples));
            }
            dec_us_total += static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(clock::now() - t0).count());
            pcm_ptr = reinterpret_cast<const uint8_t*>(decoded_pcm.data());
        } else {
            pcm_ptr = encoded_or_pcm.data();
        }

        if (use_alsa) {
            alsa_player_write(&player, pcm_ptr, frame_samples);
        }
        if (out_fp) {
            std::fwrite(pcm_ptr, 1, frame_bytes, out_fp);
            data_bytes += frame_bytes;
        }

        audio_clock_ms.store(play_seq * 20);
        next_tick += std::chrono::milliseconds(20);
        std::this_thread::sleep_until(next_tick);
        play_seq++;
    }

    recv_thread.join();
    video_sync_thread.join();

    if (use_alsa) alsa_player_close(&player);
    if (use_opus) opus_dec_destroy(&opus_dec);
    if (out_fp) {
        write_wav_header(out_fp, rate, static_cast<uint16_t>(bits),
                         static_cast<uint16_t>(ch), data_bytes);
        std::fclose(out_fp);
    }

    JbStats jb_st = jb.stats();
    VideoStats v_st = va.stats();
    double avg_dec = (play_seq > 1) ? static_cast<double>(dec_us_total) / (play_seq - 1) : 0.0;
    double avg_av_diff = (v_rendered > 0) ? static_cast<double>(av_diff_abs_sum) / v_rendered : 0.0;

    std::printf("[Audio Summary] codec=%s | wire_bytes=%u | avg_dec=%.1fus | nack_sent=%u | played_ok=%u | plc=%u | late=%u | underruns=%u\n",
                use_opus ? "OPUS" : "PCM", audio_wire_bytes, avg_dec, nack_sent,
                jb_st.played_ok, jb_st.plc_silence, jb_st.late_dropped, player.underrun_cnt);
    std::printf("[Video/Sync Summary] frags=%u | assembled=%u | incomplete=%u | rendered=%u | waited=%u | dropped=%u | avg_av_diff=%.1fms\n",
                v_st.frags_received, v_st.frames_assembled, v_st.incomplete_dropped,
                v_rendered, v_waited, v_dropped, avg_av_diff);

    tcp_send_msg(tcp_fd.get(), "STOP");
    return 0;
}
