#include "transport/tcp_ctrl.h"

#include <arpa/inet.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

int tcp_create_listen_socket(uint16_t port, int backlog) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        perror("tcp socket");
        return -1;
    }

    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(port);

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("tcp bind");
        close(fd);
        return -1;
    }

    if (listen(fd, backlog) < 0) {
        perror("tcp listen");
        close(fd);
        return -1;
    }
    return fd;
}

int tcp_connect_server(const char *ip, uint16_t port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        perror("tcp socket");
        return -1;
    }

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (inet_pton(AF_INET, ip, &addr.sin_addr) != 1) {
        perror("inet_pton");
        close(fd);
        return -1;
    }

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("tcp connect");
        close(fd);
        return -1;
    }
    return fd;
}

ssize_t tcp_readn(int fd, void *buf, size_t n) {
    size_t left = n;
    uint8_t *p = (uint8_t *)buf;

    while (left > 0) {
        ssize_t r = read(fd, p, left);
        if (r < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (r == 0) {
            return (ssize_t)(n - left);
        }
        left -= (size_t)r;
        p += r;
    }
    return (ssize_t)n;
}

ssize_t tcp_writen(int fd, const void *buf, size_t n) {
    size_t left = n;
    const uint8_t *p = (const uint8_t *)buf;

    while (left > 0) {
        ssize_t w = write(fd, p, left);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        left -= (size_t)w;
        p += w;
    }
    return (ssize_t)n;
}

int tcp_send_msg(int fd, const char *msg) {
    uint32_t len = (uint32_t)strlen(msg);
    uint32_t net_len = htonl(len);
    if (tcp_writen(fd, &net_len, sizeof(net_len)) != sizeof(net_len)) {
        return -1;
    }
    if (len > 0 && tcp_writen(fd, msg, len) != (ssize_t)len) {
        return -1;
    }
    return 0;
}

int tcp_recv_msg(int fd, char *buf, size_t buf_size) {
    uint32_t net_len = 0;
    ssize_t r = tcp_readn(fd, &net_len, sizeof(net_len));
    if (r == 0) return 0; /* EOF */
    if (r != sizeof(net_len)) return -1;

    uint32_t len = ntohl(net_len);
    if (len >= buf_size) {
        fprintf(stderr, "[TCP] message too large: %u >= %zu\n", len, buf_size);
        return -1;
    }
    if (len > 0) {
        ssize_t body = tcp_readn(fd, buf, len);
        if (body != (ssize_t)len) return -1;
    }
    buf[len] = '\0';
    return (int)len;
}
