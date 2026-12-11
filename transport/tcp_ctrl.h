#ifndef TRANSPORT_TCP_CTRL_H
#define TRANSPORT_TCP_CTRL_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

int tcp_create_listen_socket(uint16_t port, int backlog);
int tcp_connect_server(const char *ip, uint16_t port);

ssize_t tcp_readn(int fd, void *buf, size_t n);
ssize_t tcp_writen(int fd, const void *buf, size_t n);

int tcp_send_msg(int fd, const char *msg);
int tcp_recv_msg(int fd, char *buf, size_t buf_size);

#ifdef __cplusplus
}
#endif

#endif
