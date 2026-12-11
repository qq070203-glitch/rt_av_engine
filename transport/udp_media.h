#ifndef TRANSPORT_UDP_MEDIA_H
#define TRANSPORT_UDP_MEDIA_H

#include "protocol/av_packet.h"
#include <netinet/in.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

int udp_create_socket(uint16_t bind_port, int recv_timeout_ms);

int udp_send_av_packet(int sock, const struct sockaddr_in *dst,
                       const AvPacketHeader *hdr, const uint8_t *payload);

int udp_recv_av_packet(int sock, AvPacketHeader *hdr,
                       uint8_t *payload, size_t max_payload);

#ifdef __cplusplus
}
#endif

#endif
