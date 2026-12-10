#include "transport/udp_media.h"

#include <arpa/inet.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

int udp_create_socket(uint16_t bind_port, int recv_timeout_ms) {
    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) {
        perror("udp socket");
        return -1;
    }

    if (recv_timeout_ms > 0) {
        struct timeval tv;
        tv.tv_sec = recv_timeout_ms / 1000;
        tv.tv_usec = (recv_timeout_ms % 1000) * 1000;
        setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    }

    if (bind_port > 0) {
        int opt = 1;
        setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

        struct sockaddr_in addr;
        memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        addr.sin_port = htons(bind_port);

        if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
            perror("udp bind");
            close(sock);
            return -1;
        }
    }
    return sock;
}

int udp_send_av_packet(int sock, const struct sockaddr_in *dst,
                       const AvPacketHeader *hdr, const uint8_t *payload) {
    if (hdr->payload_len > AV_MAX_PAYLOAD) {
        return -1;
    }

    AvPacketHeader net_hdr;
    net_hdr.media_type   = hdr->media_type;
    net_hdr.codec_type   = hdr->codec_type;
    net_hdr.payload_len  = htons(hdr->payload_len);
    net_hdr.seq          = htonl(hdr->seq);
    net_hdr.timestamp_ms = htonl(hdr->timestamp_ms);

    uint8_t pkt[sizeof(AvPacketHeader) + AV_MAX_PAYLOAD];
    memcpy(pkt, &net_hdr, sizeof(AvPacketHeader));
    if (hdr->payload_len > 0) {
        memcpy(pkt + sizeof(AvPacketHeader), payload, hdr->payload_len);
    }

    size_t total = sizeof(AvPacketHeader) + hdr->payload_len;
    ssize_t sent = sendto(sock, pkt, total, 0,
                          (const struct sockaddr *)dst, sizeof(*dst));
    return (sent == (ssize_t)total) ? 0 : -1;
}

int udp_recv_av_packet(int sock, AvPacketHeader *hdr,
                       uint8_t *payload, size_t max_payload) {
    uint8_t buf[sizeof(AvPacketHeader) + AV_MAX_PAYLOAD];
    ssize_t n = recvfrom(sock, buf, sizeof(buf), 0, NULL, NULL);
    if (n < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) return 0; /* timeout */
        return -1;
    }
    if (n < (ssize_t)sizeof(AvPacketHeader)) {
        return -1;
    }

    AvPacketHeader net_hdr;
    memcpy(&net_hdr, buf, sizeof(AvPacketHeader));

    hdr->media_type   = net_hdr.media_type;
    hdr->codec_type   = net_hdr.codec_type;
    hdr->payload_len  = ntohs(net_hdr.payload_len);
    hdr->seq          = ntohl(net_hdr.seq);
    hdr->timestamp_ms = ntohl(net_hdr.timestamp_ms);

    if (hdr->payload_len > max_payload ||
        sizeof(AvPacketHeader) + hdr->payload_len > (size_t)n) {
        return -1;
    }
    if (hdr->payload_len > 0) {
        memcpy(payload, buf + sizeof(AvPacketHeader), hdr->payload_len);
    }
    return 1;
}
