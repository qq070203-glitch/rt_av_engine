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
#include <unistd.h>

#define MAX_EVENTS   16
#define DELAY_SLOTS  8
#define HIST_SLOTS   64
#define WAV_PATH     "test_audio.wav"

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

static void stream_wav_over_udp(int tcp_fd, const char *client_ip, uint16_t udp_port,
                                const WavInfo *info, int chaos) {
    WavReader reader;
    if (wav_reader_open(&reader, WAV_PATH) != 0) return;

    int udp_sock = udp_create_socket(0, 0);
    if (udp_sock < 0) {
        wav_reader_close(&reader);
        return;
    }

    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons(udp_port);
    inet_pton(AF_INET, client_ip, &dst.sin_addr);

    printf("[Server] streaming %u frames (20ms each, %u B/frame) to %s:%u %s\n",
           info->total_frames_20ms, info->frame_bytes_20ms,
           client_ip, udp_port, chaos ? "[CHAOS MODE]" : "[NORMAL]");
    fflush(stdout);

    DelayedPkt dqueue[DELAY_SLOTS];
    memset(dqueue, 0, sizeof(dqueue));

    HistorySlot history[HIST_SLOTS];
    memset(history, 0, sizeof(history));

    uint8_t frame_buf[AV_MAX_PAYLOAD];
    uint32_t seq = 1;
    uint32_t step = 1;
    uint32_t sent_cnt = 0;
    uint32_t nack_resent = 0;
    int flen = 0;

    while ((flen = wav_reader_read_frame(&reader, frame_buf, sizeof(frame_buf))) > 0) {
        AvPacketHeader hdr;
        hdr.media_type   = MEDIA_TYPE_AUDIO;
        hdr.codec_type   = CODEC_TYPE_PCM;
        hdr.payload_len  = (uint16_t)flen;
        hdr.seq          = seq;
        hdr.timestamp_ms = seq * 20;

        /* Always cache original frame in 64-slot ring history before network loss */
        HistorySlot *hslot = &history[seq % HIST_SLOTS];
        hslot->valid = 1;
        hslot->seq   = seq;
        hslot->hdr   = hdr;
        memcpy(hslot->data, frame_buf, (size_t)flen);

        handle_pending_nacks(tcp_fd, udp_sock, &dst, history, &nack_resent);

        for (int i = 0; i < DELAY_SLOTS; i++) {
            if (dqueue[i].active && step >= dqueue[i].release_step) {
                if (udp_send_av_packet(udp_sock, &dst, &dqueue[i].hdr, dqueue[i].data) == 0) {
                    sent_cnt++;
                }
                dqueue[i].active = 0;
            }
        }

        if (chaos && (seq % 20 == 0)) {
            seq++;
            step++;
            usleep(20000);
            continue;
        }

        uint32_t hold_frames = 0;
        if (chaos && (seq % 15 == 5)) {
            hold_frames = 3; /* 60ms jitter */
        } else if (chaos && (seq % 30 == 12)) {
            hold_frames = 5; /* 100ms jitter */
        }

        if (hold_frames > 0) {
            int queued = 0;
            for (int i = 0; i < DELAY_SLOTS; i++) {
                if (!dqueue[i].active) {
                    dqueue[i].active = 1;
                    dqueue[i].release_step = step + hold_frames;
                    dqueue[i].hdr = hdr;
                    memcpy(dqueue[i].data, frame_buf, (size_t)flen);
                    queued = 1;
                    break;
                }
            }
            if (!queued && udp_send_av_packet(udp_sock, &dst, &hdr, frame_buf) == 0) {
                sent_cnt++;
            }
        } else {
            if (udp_send_av_packet(udp_sock, &dst, &hdr, frame_buf) == 0) {
                sent_cnt++;
            }
        }

        seq++;
        step++;
        usleep(20000);
    }

    /* Post-stream flush window for delayed packets and late NACK requests */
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

    printf("[Server] stream finished (sent=%u, nack_resent=%u).\n", sent_cnt, nack_resent);
    fflush(stdout);
    close(udp_sock);
    wav_reader_close(&reader);
}

int main(int argc, char *argv[]) {
    signal(SIGPIPE, SIG_IGN);
    int chaos = (argc > 1 && strcmp(argv[1], "--chaos") == 0);

    if (access(WAV_PATH, F_OK) != 0) {
        printf("[Server] generating %s (2s, 48kHz, 16-bit, mono)...\n", WAV_PATH);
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
        perror("epoll_create1");
        close(listen_fd);
        return 1;
    }

    struct epoll_event ev, events[MAX_EVENTS];
    ev.events = EPOLLIN;
    ev.data.fd = listen_fd;
    epoll_ctl(epfd, EPOLL_CTL_ADD, listen_fd, &ev);

    printf("[Server] epoll control listening on TCP :%d (%s)\n",
           CTRL_PORT, chaos ? "CHAOS 5% loss + 60/100ms jitter" : "NORMAL");
    fflush(stdout);

    while (1) {
        int nfds = epoll_wait(epfd, events, MAX_EVENTS, -1);
        if (nfds < 0) {
            if (errno == EINTR) continue;
            perror("epoll_wait");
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
                    printf("[Server] TCP client connected (%s)\n",
                           inet_ntoa(cli_addr.sin_addr));
                    fflush(stdout);
                }
            } else {
                char msg[CTRL_MAX_MSG];
                int len = tcp_recv_msg(fd, msg, sizeof(msg));
                if (len <= 0) {
                    printf("[Server] TCP client disconnected (fd=%d)\n", fd);
                    epoll_ctl(epfd, EPOLL_CTL_DEL, fd, NULL);
                    close(fd);
                    continue;
                }

                uint16_t udp_port = DEFAULT_UDP_PORT;
                if (sscanf(msg, "START %hu", &udp_port) == 1) {
                    struct sockaddr_in peer;
                    socklen_t plen = sizeof(peer);
                    getpeername(fd, (struct sockaddr *)&peer, &plen);
                    char ip[INET_ADDRSTRLEN];
                    inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof(ip));

                    char reply[CTRL_MAX_MSG];
                    snprintf(reply, sizeof(reply), "OK %u %u %u %u",
                             info.sample_rate, info.bits_per_sample,
                             info.channels, info.total_frames_20ms);
                    tcp_send_msg(fd, reply);

                    stream_wav_over_udp(fd, ip, udp_port, &info, chaos);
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
