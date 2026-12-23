/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include "sock.h"

int sock_open(void) {
    struct sockaddr_in a;
    int one = 1, fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return -1;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(68);
    if (setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one)) == 0 && bind(fd, (struct sockaddr*)&a, sizeof(a)) == 0) return fd;
    close(fd);
    return -1;
}

int sock_send(int fd, uint32_t to, uint16_t port, const void* p, uint32_t len) {
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(to);
    return sendto(fd, p, len, 0, (struct sockaddr*)&a, sizeof(a)) == (ssize_t)len ? 0 : -1;
}

int sock_recv(int fd, uint32_t* from, uint16_t* port, void* p, uint32_t cap) {
    struct sockaddr_in a;
    socklen_t al = sizeof(a);
    memset(&a, 0, sizeof(a));
    ssize_t n = recvfrom(fd, p, cap, MSG_DONTWAIT, (struct sockaddr*)&a, &al);
    *from = ntohl(a.sin_addr.s_addr);
    *port = ntohs(a.sin_port);
    return (int)n;
}
