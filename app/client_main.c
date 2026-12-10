#include "buffer/jitter_buffer.h"
#include "io/alsa_player.h"
#include "protocol/av_packet.h"
#include "protocol/ctrl_proto.h"
#include "transport/tcp_ctrl.h"
#include "transport/udp_media.h"

#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    int           udp_sock;
    JitterBuffer *jb;
    uint32_t      recv_cnt;
} RecvArgs;

static void *recv_thread_fn(void *arg) {
    RecvArgs *args = (RecvArgs *)arg;
    AvPacketHeader hdr;
    uint8_t payload[AV_MAX_PAYLOAD];

    while (1) {
        int r = udp_recv_av_packet(args->udp_sock, &hdr, payload, sizeof(payload));
        if (r == 0) {
            break; /* timeout: stream ended */
        }
        if (r < 0) continue;

        args->recv_cnt++;
        jb_push(args->jb, hdr.seq, payload, hdr.payload_len);
    }

    jb_close(args->jb);
    return NULL;
}

static void write_wav_header(FILE *fp, uint32_t sample_rate, uint16_t bits,
                             uint16_t channels, uint32_t data_bytes) {
    uint32_t riff_size   = 36 + data_bytes;
    uint32_t fmt_size    = 16;
    uint16_t audio_fmt   = 1;
    uint16_t block_align = channels * (bits / 8);
    uint32_t byte_rate   = sample_rate * block_align;

    uint8_t hdr[44];
    memcpy(hdr + 0,  "RIFF", 4);
    memcpy(hdr + 4,  &riff_size, 4);
    memcpy(hdr + 8,  "WAVE", 4);
    memcpy(hdr + 12, "fmt ", 4);
    memcpy(hdr + 16, &fmt_size, 4);
    memcpy(hdr + 20, &audio_fmt, 2);
    memcpy(hdr + 22, &channels, 2);
    memcpy(hdr + 24, &sample_rate, 4);
    memcpy(hdr + 28, &byte_rate, 4);
    memcpy(hdr + 32, &block_align, 2);
    memcpy(hdr + 34, &bits, 2);
    memcpy(hdr + 36, "data", 4);
    memcpy(hdr + 40, &data_bytes, 4);

    fseek(fp, 0, SEEK_SET);
    fwrite(hdr, 1, sizeof(hdr), fp);
}

int main(int argc, char *argv[]) {
    signal(SIGPIPE, SIG_IGN);

    const char *server_ip = "127.0.0.1";
    int delay_ms = 100;
    const char *out_path = NULL;
    int use_alsa = 1;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--delay") == 0 && i + 1 < argc) {
            delay_ms = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) {
            out_path = argv[++i];
        } else if (strcmp(argv[i], "--no-audio") == 0) {
            use_alsa = 0;
        } else {
            server_ip = argv[i];
        }
    }

    uint32_t delay_frames = (delay_ms >= 20) ? (uint32_t)(delay_ms / 20) : 1;

    int udp_sock = udp_create_socket(DEFAULT_UDP_PORT, 1000);
    if (udp_sock < 0) return 1;

    int tcp_fd = tcp_connect_server(server_ip, CTRL_PORT);
    if (tcp_fd < 0) {
        close(udp_sock);
        return 1;
    }

    char cmd[CTRL_MAX_MSG];
    snprintf(cmd, sizeof(cmd), "START %d", DEFAULT_UDP_PORT);
    if (tcp_send_msg(tcp_fd, cmd) != 0) {
        close(tcp_fd);
        close(udp_sock);
        return 1;
    }

    char reply[CTRL_MAX_MSG];
    if (tcp_recv_msg(tcp_fd, reply, sizeof(reply)) <= 0) {
        fprintf(stderr, "[Client] failed to receive handshake\n");
        close(tcp_fd);
        close(udp_sock);
        return 1;
    }

    uint32_t rate = 0, bits = 0, ch = 0, total_frames = 0;
    if (sscanf(reply, "OK %u %u %u %u", &rate, &bits, &ch, &total_frames) != 4) {
        fprintf(stderr, "[Client] bad reply: %s\n", reply);
        close(tcp_fd);
        close(udp_sock);
        return 1;
    }

    uint16_t frame_bytes = (uint16_t)((rate / 50) * ch * (bits / 8));
    uint32_t frame_samples = rate / 50;

    printf("[Client] TCP OK: %u Hz, %u-bit, %u ch, %u frames | JB delay=%dms (%u frames) | ALSA=%s\n",
           rate, bits, ch, total_frames, delay_ms, delay_frames, use_alsa ? "ON" : "OFF");

    AlsaPlayer player;
    memset(&player, 0, sizeof(player));
    if (use_alsa) {
        if (alsa_player_open(&player, rate, (uint16_t)ch, 60000) != 0) {
            fprintf(stderr, "[Client] ALSA open failed, falling back to --no-audio\n");
            use_alsa = 0;
        }
    }

    FILE *out_fp = NULL;
    if (out_path) {
        out_fp = fopen(out_path, "wb");
        if (out_fp) {
            uint8_t zero_hdr[44] = {0};
            fwrite(zero_hdr, 1, sizeof(zero_hdr), out_fp);
        }
    }

    JitterBuffer jb;
    jb_init(&jb, delay_frames);

    RecvArgs rargs = { .udp_sock = udp_sock, .jb = &jb, .recv_cnt = 0 };
    pthread_t tid;
    pthread_create(&tid, NULL, recv_thread_fn, &rargs);

    uint8_t pcm_frame[AV_MAX_PAYLOAD];
    uint32_t data_bytes = 0;
    uint32_t play_seq = 1;
    int is_silence = 0;

    while (play_seq <= total_frames &&
           jb_pop(&jb, pcm_frame, frame_bytes, &is_silence)) {
        if (use_alsa) {
            alsa_player_write(&player, pcm_frame, frame_samples);
        } else {
            usleep(20000);
        }

        if (out_fp) {
            fwrite(pcm_frame, 1, frame_bytes, out_fp);
            data_bytes += frame_bytes;
        }
        play_seq++;
    }

    pthread_join(tid, NULL);

    if (use_alsa) {
        alsa_player_close(&player);
    }
    if (out_fp) {
        write_wav_header(out_fp, rate, (uint16_t)bits, (uint16_t)ch, data_bytes);
        fclose(out_fp);
    }

    printf("[Summary] delay=%dms | expected=%u | udp_recv=%u | played_ok=%u | plc_silence=%u | late_dropped=%u | dup_dropped=%u | alsa_underruns=%u\n",
           delay_ms, total_frames, rargs.recv_cnt, jb.played_ok,
           jb.plc_silence, jb.late_dropped, jb.dup_dropped, player.underrun_cnt);

    jb_destroy(&jb);
    tcp_send_msg(tcp_fd, "STOP");
    close(tcp_fd);
    close(udp_sock);
    return 0;
}
