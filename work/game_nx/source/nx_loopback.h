#ifndef VK_NX_LOOPBACK_H
#define VK_NX_LOOPBACK_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VK_VSOCK_FD_BASE 900
#define VK_VSOCK_MAX     64

void vk_loopback_init(void);
void vk_loopback_wake_all(void);
int  vk_loopback_is_fd(int fd);

int  vk_net_socket(int domain, int type, int protocol);
int  vk_net_socketpair(int domain, int type, int protocol, int sv[2]);
int  vk_net_bind(int fd, const void *addr, uint32_t addrlen);
int  vk_net_listen(int fd, int backlog);
int  vk_net_accept(int fd, void *addr, uint32_t *addrlen);
int  vk_net_connect(int fd, const void *addr, uint32_t addrlen);
long vk_net_send(int fd, const void *buf, size_t len, int flags);
long vk_net_recv(int fd, void *buf, size_t len, int flags);
long vk_net_sendto(int fd, const void *buf, size_t len, int flags, const void *dest_addr, uint32_t addrlen);
long vk_net_recvfrom(int fd, void *buf, size_t len, int flags, void *src_addr, uint32_t *addrlen);
int  vk_net_shutdown(int fd, int how);
int  vk_net_close(int fd);
int  vk_net_setsockopt(int fd, int level, int optname, const void *optval, uint32_t optlen);
int  vk_net_getsockopt(int fd, int level, int optname, void *optval, uint32_t *optlen);
int  vk_net_getsockname(int fd, void *addr, uint32_t *addrlen);
int  vk_net_getpeername(int fd, void *addr, uint32_t *addrlen);
int  vk_net_fcntl(int fd, int cmd, long arg);
int  vk_net_ioctl(int fd, unsigned long req, void *arg);
int  vk_net_poll(void *fds, unsigned long nfds, int timeout_ms);
int  vk_net_select(int nfds, void *readfds, void *writefds, void *exceptfds, void *timeout);

int  vk_net_getaddrinfo(const char *node, const char *service, const void *hints, void **res);
void vk_net_freeaddrinfo(void *res);
int  vk_net_getnameinfo(const void *addr, uint32_t addrlen, char *host, uint32_t hostlen, char *serv, uint32_t servlen, int flags);
void *vk_net_gethostbyname(const char *name);
int  vk_net_gethostname(char *name, size_t len);
uint32_t vk_net_inet_addr(const char *cp);
char *vk_net_inet_ntoa(uint32_t in);
int  vk_net_inet_pton(int af, const char *src, void *dst);
const char *vk_net_inet_ntop(int af, const void *src, char *dst, uint32_t size);
unsigned vk_net_if_nametoindex(const char *ifname);

/* Built-in Milestone 1 echo test over 127.0.0.1 between two pthreads */
int  vk_loopback_selftest(void);

#ifdef __cplusplus
}
#endif

#endif /* VK_NX_LOOPBACK_H */
