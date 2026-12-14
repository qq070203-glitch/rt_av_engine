#include "io/opus_codec.h"
#include "io/wav_reader.h"
#include "protocol/av_packet.h"
#include "protocol/ctrl_proto.h"
#include "transport/tcp_ctrl.h"
#include "transport/udp_media.h"

#include <arpa/inet.h>
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define MAX_EVENTS   16
#define DELAY_SLOTS  8
#define HIST_SLOTS   64
#define WAV_PATH     "test_audio.wav"
#define OPUS_BITRATE 32000

typedef struct {
    int            active;
    uint32_t       release_step;
    AvPacketHeader hdr;
    uint8_t        data[AV_MAX_PAYLOAD];
} DelayedPkt;

typedef struct {
    int            valid;
    uint32_t       seq;
    AvPacketHeader hdr;
    uint8_t        data[AV_MAX_PAYLOAD];
} HistorySlot;

static uint64_t now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)(ts.tv_nsec / 1000ULL);
}

static void handle_pending_nacks(int tcp_fd, int udp_sock,
                                 const struct sockaddr_in *dst,
                                 const HistorySlot *history,
                                 uint32_t *nack_resent) {
    struct pollfd pfd;
    pfd.fd = tcp_fd;
    pfd.events = POLLIN;
    pfd.revents = 0;

    while (poll(&pfd, 1, 0) > 0 && (pfd.revents & POLLIN)) {
        char msg[CTRL_MAX_MSG];
        int len = tcp_recv_msg(tcp_fd, msg, sizeof(msg));
        if (len <= 0) break;

        uint32_t nseq = 0;
        if (sscanf(msg, "NACK %u", &nseq) == 1 && nseq > 0) {
            const HistorySlot *slot = &history[nseq % HIST_SLOTS];
            if (slot->valid && slot->seq == nseq) {
                if (udp_send_av_packet(udp_sock, dst, &slot->hdr, slot->data) == 0) {
                    (*nack_resent)++;
                }
            }
        }
        pfd.revents = 0;
    }
}

static void send_video_frame_fua(int udp_sock, const struct sockaddr_in *dst,
                                 uint32_t frame_id, uint32_t pts_ms,
                                 uint32_t *vseq_counter, uint32_t *frags_sent) {
    int is_key = (frame_id % 10 == 1) ? 1 : 0;
    size_t nalu_size = is_key ? 4096 : 1200;

    uint8_t nalu[4096];
    nalu[0] = 0x00; nalu[1] = 0x00; nalu[2] = 0x00; nalu[3] = 0x01;
    nalu[4] = is_key ? 0x65 : 0x41;
    memset(nalu + 5, is_key ? 0xAA : 0x55, nalu_size - 5);

    size_t max_chunk = VIDEO_MAX_FRAG_PAYLOAD - sizeof(VideoFragHeader);
    uint8_t frag_total = (uint8_t)((nalu_size + max_chunk - 1) / max_chunk);

    size_t offset = 0;
    for (uint8_t idx = 0; idx < frag_total; idx++) {
        size_t chunk = nalu_size - offset;
        if (chunk > max_chunk) chunk = max_chunk;

        VideoFragHeader vhdr;
        vhdr.frame_id    = htonl(frame_id);
        vhdr.frag_idx    = idx;
        vhdr.frag_total  = frag_total;
        vhdr.is_keyframe = (uint8_t)is_key;
        vhdr.reserved    = 0;

        uint8_t pkt_payload[VIDEO_MAX_FRAG_PAYLOAD];
        memcpy(pkt_payload, &vhdr, sizeof(vhdr));
        memcpy(pkt_payload + sizeof(vhdr), nalu + offset, chunk);

        AvPacketHeader ahdr;
        ahdr.media_type   = MEDIA_TYPE_VIDEO;
        ahdr.codec_type   = CODEC_TYPE_H264;
        ahdr.payload_len  = (uint16_t)(sizeof(vhdr) + chunk);
        ahdr.seq          = (*vseq_counter)++;
        ahdr.timestamp_ms = pts_ms;

        if (udp_send_av_packet(udp_sock, dst, &ahdr, pkt_payload) == 0) {
            (*frags_sent)++;
        }
        offset += chunk;
    }
}

static void stream_av_over_udp(int tcp_fd, const char *client_ip, uint16_t udp_port,
                               const WavInfo *info, int use_opus, int chaos) {
    WavReader reader;
    if (wav_reader_open(&reader, WAV_PATH) != 0) return;

    int udp_sock = udp_create_socket(0, 0);
    if (udp_sock < 0) {
        wav_reader_close(&reader);
        return;
    }

    OpusEncWrapper opus_enc;
    memset(&opus_enc, 0, sizeof(opus_enc));
    if (use_opus) {
        if (opus_enc_init(&opus_enc, info->sample_rate, info->channels, OPUS_BITRATE) != 0) {
            close(udp_sock);
            wav_reader_close(&reader);
            return;
        }
    }

    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons(udp_port);
    inet_pton(AF_INET, client_ip, &dst.sin_addr);

    printf("[Server v3.0] streaming %u audio + %u video frames to %s:%u | codec=%s | %s\n",
           info->total_frames_20ms, info->total_frames_20ms / 2,
           client_ip, udp_port, use_opus ? "OPUS(32kbps)" : "PCM(768kbps)",
           chaos ? "CHAOS" : "NORMAL");
    fflush(stdout);

    DelayedPkt dqueue[DELAY_SLOTS];
    memset(dqueue, 0, sizeof(dqueue));
    HistorySlot history[HIST_SLOTS];
    memset(history, 0, sizeof(history));

    uint8_t raw_pcm[AV_MAX_PAYLOAD];
    uint8_t wire_buf[AV_MAX_PAYLOAD];
    uint32_t seq = 1, step = 1, sent_cnt = 0, nack_resent = 0;
    uint32_t vframe_id = 1, vseq = 1, vfrags_sent = 0;
    uint64_t raw_bytes_total = 0, wire_bytes_total = 0, enc_us_total = 0;
    int flen = 0;
    int frame_samples = (int)(info->sample_rate / 50);

    while ((flen = wav_reader_read_frame(&reader, raw_pcm, sizeof(raw_pcm))) > 0) {
        raw_bytes_total += (uint64_t)flen;

        uint16_t send_len = (uint16_t)flen;
        if (use_opus) {
            uint64_t t0 = now_us();
            int enc_bytes = opus_enc_encode(&opus_enc, (const int16_t *)raw_pcm,
                                            frame_samples, wire_buf, sizeof(wire_buf));
            enc_us_total += (now_us() - t0);
            if (enc_bytes <= 0) break;
            send_len = (uint16_t)enc_bytes;
        } else {
            memcpy(wire_buf, raw_pcm, (size_t)flen);
        }
        wire_bytes_total += send_len;

        AvPacketHeader hdr;
        hdr.media_type   = MEDIA_TYPE_AUDIO;
        hdr.codec_type   = use_opus ? CODEC_TYPE_OPUS : CODEC_TYPE_PCM;
        hdr.payload_len  = send_len;
        hdr.seq          = seq;
        hdr.timestamp_ms = seq * 20;

        HistorySlot *hslot = &history[seq % HIST_SLOTS];
        hslot->valid = 1;
        hslot->seq   = seq;
        hslot->hdr   = hdr;
        memcpy(hslot->data, wire_buf, send_len);

        handle_pending_nacks(tcp_fd, udp_sock, &dst, history, &nack_resent);

        for (int i = 0; i < DELAY_SLOTS; i++) {
            if (dqueue[i].active && step >= dqueue[i].release_step) {
                if (udp_send_av_packet(udp_sock, &dst, &dqueue[i].hdr, dqueue[i].data) == 0) {
                    sent_cnt++;
                }
                dqueue[i].active = 0;
            }
        }

        if (!(chaos && (seq % 20 == 0))) {
            uint32_t hold_frames = 0;
            if (chaos && (seq % 15 == 5))       hold_frames = 3;
            else if (chaos && (seq % 30 == 12)) hold_frames = 5;

            if (hold_frames > 0) {
                int queued = 0;
                for (int i = 0; i < DELAY_SLOTS; i++) {
                    if (!dqueue[i].active) {
                        dqueue[i].active = 1;
                        dqueue[i].release_step = step + hold_frames;
                        dqueue[i].hdr = hdr;
                        memcpy(dqueue[i].data, wire_buf, send_len);
                        queued = 1;
                        break;
                    }
                }
                if (!queued && udp_send_av_packet(udp_sock, &dst, &hdr, wire_buf) == 0) {
                    sent_cnt++;
                }
            } else {
                if (udp_send_av_packet(udp_sock, &dst, &hdr, wire_buf) == 0) {
                    sent_cnt++;
                }
            }
        }

        if (seq % 2 == 1) {
            send_video_frame_fua(udp_sock, &dst, vframe_id, vframe_id * 40,
                                 &vseq, &vfrags_sent);
            vframe_id++;
        }

        seq++;
        step++;
        usleep(20000);
    }

    for (int extra = 0; extra < 10; extra++) {
        handle_pending_nacks(tcp_fd, udp_sock, &dst, history, &nack_resent);
        for (int i = 0; i < DELAY_SLOTS; i++) {
            if (dqueue[i].active && step >= dqueue[i].release_step) {
                if (udp_send_av_packet(udp_sock, &dst, &dqueue[i].hdr, dqueue[i].data) == 0) {
                    sent_cnt++;
                }
                dqueue[i].active = 0;
            }
        }
        step++;
        usleep(20000);
    }

    double saving = (raw_bytes_total > 0)
        ? 100.0 * (1.0 - (double)wire_bytes_total / (double)raw_bytes_total)
        : 0.0;
    double avg_enc = (info->total_frames_20ms > 0)
        ? (double)enc_us_total / (double)info->total_frames_20ms
        : 0.0;

    printf("[Server Summary] codec=%s | raw=%lluB | wire=%lluB (saved %.1f%%) | avg_enc=%.1fus | audio_sent=%u | nack_resent=%u | video_frames=%u (%u frags)\n",
           use_opus ? "OPUS" : "PCM",
           (unsigned long long)raw_bytes_total,
           (unsigned long long)wire_bytes_total,
           saving, avg_enc, sent_cnt, nack_resent, vframe_id - 1, vfrags_sent);
    fflush(stdout);

    if (use_opus) opus_enc_destroy(&opus_enc);
    close(udp_sock);
    wav_reader_close(&reader);
}

int main(int argc, char *argv[]) {
    signal(SIGPIPE, SIG_IGN);
    int chaos = (argc > 1 && strcmp(argv[1], "--chaos") == 0);

    if (access(WAV_PATH, F_OK) != 0) {
        if (wav_generate_test_file(WAV_PATH) != 0) return 1;
    }

    WavReader probe;
    if (wav_reader_open(&probe, WAV_PATH) != 0) return 1;
    WavInfo info = probe.info;
    wav_reader_close(&probe);

    int listen_fd = tcp_create_listen_socket(CTRL_PORT, 16);
    if (listen_fd < 0) return 1;

    int epfd = epoll_create1(0);
    if (epfd < 0) {
        close(listen_fd);
        return 1;
    }

    struct epoll_event ev, events[MAX_EVENTS];
    ev.events = EPOLLIN;
    ev.data.fd = listen_fd;
    epoll_ctl(epfd, EPOLL_CTL_ADD, listen_fd, &ev);

    printf("[Server v3.0] epoll control listening on TCP :%d (%s)\n",
           CTRL_PORT, chaos ? "CHAOS" : "NORMAL");
    fflush(stdout);

    while (1) {
        int nfds = epoll_wait(epfd, events, MAX_EVENTS, -1);
        if (nfds < 0) {
            if (errno == EINTR) continue;
            break;
        }

        for (int i = 0; i < nfds; i++) {
            int fd = events[i].data.fd;
            if (fd == listen_fd) {
                struct sockaddr_in cli_addr;
                socklen_t cli_len = sizeof(cli_addr);
                int cfd = accept(listen_fd, (struct sockaddr *)&cli_addr, &cli_len);
                if (cfd >= 0) {
                    ev.events = EPOLLIN;
                    ev.data.fd = cfd;
                    epoll_ctl(epfd, EPOLL_CTL_ADD, cfd, &ev);
                }
            } else {
                char msg[CTRL_MAX_MSG];
                int len = tcp_recv_msg(fd, msg, sizeof(msg));
                if (len <= 0) {
                    epoll_ctl(epfd, EPOLL_CTL_DEL, fd, NULL);
                    close(fd);
                    continue;
                }

                uint16_t udp_port = DEFAULT_UDP_PORT;
                char codec_str[16] = "opus";
                int parsed = sscanf(msg, "START %hu %15s", &udp_port, codec_str);
                if (parsed >= 1) {
                    int use_opus = (strcmp(codec_str, "pcm") != 0);
                    struct sockaddr_in peer;
                    socklen_t plen = sizeof(peer);
                    getpeername(fd, (struct sockaddr *)&peer, &plen);
                    char ip[INET_ADDRSTRLEN];
                    inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof(ip));

                    char reply[CTRL_MAX_MSG];
                    snprintf(reply, sizeof(reply), "OK %u %u %u %u %s %u",
                             info.sample_rate, info.bits_per_sample,
                             info.channels, info.total_frames_20ms,
                             use_opus ? "opus" : "pcm",
                             info.total_frames_20ms / 2);
                    tcp_send_msg(fd, reply);

                    stream_av_over_udp(fd, ip, udp_port, &info, use_opus, chaos);
                } else if (strcmp(msg, "STOP") == 0) {
                    tcp_send_msg(fd, "BYE");
                }
            }
        }
    }

    close(epfd);
    close(listen_fd);
    return 0;
}
