/* nx_loopback.c -- In-process virtual TCP/UDP loopback (127.0.0.1) + socketpair.
 * Works 100% offline in Airplane Mode with zero Horizon bsd/nifm dependency.
 */
#include "nx_loopback.h"
#include "config.h"
#include "debug_log.h"
#include "imports.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <switch.h>

#define BIONIC_AF_UNIX     1
#define BIONIC_AF_INET     2
#define BIONIC_AF_INET6    10
#define NEWLIB_AF_INET6    28

#define BIONIC_SOCK_STREAM 1
#define BIONIC_SOCK_DGRAM  2
#define BIONIC_SOCK_NONBLOCK 04000

#define BIONIC_SOL_SOCKET  1
#define BIONIC_SO_ERROR    4
#define BIONIC_SO_RCVTIMEO 20
#define BIONIC_SO_SNDTIMEO 21

#define BIONIC_F_GETFL     3
#define BIONIC_F_SETFL     4
#define BIONIC_O_NONBLOCK  04000

#define BIONIC_FIONREAD    0x541BUL
#define BIONIC_FIONBIO     0x5421UL

#define BIONIC_MSG_PEEK    0x02

#define BIONIC_POLLIN      0x0001
#define BIONIC_POLLOUT     0x0004
#define BIONIC_POLLERR     0x0008
#define BIONIC_POLLHUP     0x0010
#define BIONIC_POLLRDNORM  0x0040
#define BIONIC_POLLWRNORM  0x0100

struct bionic_sockaddr_in {
  uint16_t sin_family;
  uint16_t sin_port;
  uint32_t sin_addr;
  uint8_t  sin_zero[8];
};

struct bionic_addrinfo {
  int32_t  ai_flags;
  int32_t  ai_family;
  int32_t  ai_socktype;
  int32_t  ai_protocol;
  uint32_t ai_addrlen;
  uint32_t _pad;
  char    *ai_canonname; /* +24 on ARM64 Bionic */
  void    *ai_addr;      /* +32 on ARM64 Bionic */
  void    *ai_next;      /* +40 on ARM64 Bionic */
};

struct bionic_pollfd {
  int32_t fd;
  int16_t events;
  int16_t revents;
};

struct bionic_timeval {
  int64_t tv_sec;
  int64_t tv_usec;
};

#define ACCEPT_Q_CAP 16
#define DGRAM_Q_CAP  64

typedef struct {
  uint32_t src_addr_be;
  uint16_t src_port_be;
  size_t   len;
  uint8_t *data;
} DgramPacket;

typedef struct {
  int      in_use;
  int      domain;
  int      type;        /* SOCK_STREAM or SOCK_DGRAM */
  int      nonblock;
  int      bound;
  int      listening;
  int      connected;
  int      peer_closed;
  int      peer_idx;    /* -1 if none */
  uint32_t local_addr_be;
  uint16_t local_port_be;
  uint32_t remote_addr_be;
  uint16_t remote_port_be;
  uint64_t rcv_timeout_ms;
  uint32_t tx_pkts;

  /* Stream RX buffer */
  uint8_t *rx_buf;
  size_t   rx_len;
  size_t   rx_cap;

  /* Listener accept queue (indices into g_socks) */
  int      accept_q[ACCEPT_Q_CAP];
  int      accept_head;
  int      accept_tail;

  /* Datagram RX queue */
  DgramPacket dgrams[DGRAM_Q_CAP];
  int      dg_head;
  int      dg_tail;

  CondVar  cv;
} VkVSock;

static VkVSock  g_socks[VK_VSOCK_MAX];
static Mutex    g_net_mtx;
static CondVar  g_poll_cv;
static int      g_net_init = 0;
static uint16_t g_ephemeral_port = 49152;

static inline uint16_t vk_htons(uint16_t v) {
  return (uint16_t)((v << 8) | (v >> 8));
}
static inline uint32_t vk_htonl(uint32_t v) {
  return ((v & 0xffu) << 24) | ((v & 0xff00u) << 8) |
         ((v & 0xff0000u) >> 8) | ((v & 0xff000000u) >> 24);
}
#define LOOPBACK_BE 0x0100007Fu /* 127.0.0.1 in network byte order (LE host) */

void vk_loopback_init(void) {
  if (g_net_init) return;
  mutexInit(&g_net_mtx);
  condvarInit(&g_poll_cv);
  memset(g_socks, 0, sizeof(g_socks));
  for (int i = 0; i < VK_VSOCK_MAX; i++) {
    g_socks[i].peer_idx = -1;
    condvarInit(&g_socks[i].cv);
  }
  g_net_init = 1;
}

int vk_loopback_is_fd(int fd) {
  return fd >= VK_VSOCK_FD_BASE && fd < VK_VSOCK_FD_BASE + VK_VSOCK_MAX;
}

static int idx_of(int fd) {
  if (!vk_loopback_is_fd(fd)) return -1;
  int idx = fd - VK_VSOCK_FD_BASE;
  return g_socks[idx].in_use ? idx : -1;
}

static int alloc_sock_locked(int domain, int type, int nonblock) {
  for (int i = 0; i < VK_VSOCK_MAX; i++) {
    if (!g_socks[i].in_use) {
      memset(&g_socks[i], 0, sizeof(g_socks[i]));
      condvarInit(&g_socks[i].cv);
      g_socks[i].in_use = 1;
      g_socks[i].domain = domain;
      g_socks[i].type = type;
      g_socks[i].nonblock = nonblock;
      g_socks[i].peer_idx = -1;
      return i;
    }
  }
  return -1;
}

static uint16_t next_ephemeral_port_be(void) {
  uint16_t p = g_ephemeral_port++;
  if (g_ephemeral_port >= 60000) g_ephemeral_port = 49152;
  return vk_htons(p);
}

static int is_loopback_addr_be(uint32_t addr_be) {
  /* 127.0.0.1 or 0.0.0.0 */
  return addr_be == LOOPBACK_BE || addr_be == 0;
}

int vk_net_socket(int domain, int type, int protocol) {
  (void)protocol;
  vk_loopback_init();
  if (domain != BIONIC_AF_INET && domain != BIONIC_AF_INET6 && domain != BIONIC_AF_UNIX && domain != NEWLIB_AF_INET6) {
    errno = EAFNOSUPPORT;
    return -1;
  }
  int nonblock = (type & BIONIC_SOCK_NONBLOCK) ? 1 : 0;
  int stype = type & 0xF;
  if (stype != BIONIC_SOCK_STREAM && stype != BIONIC_SOCK_DGRAM) {
    stype = BIONIC_SOCK_STREAM;
  }
  mutexLock(&g_net_mtx);
  int idx = alloc_sock_locked(domain, stype, nonblock);
  mutexUnlock(&g_net_mtx);
  if (idx < 0) {
    errno = EMFILE;
    return -1;
  }
  if (g_vk_cfg.trace_net) LOGI("net", "socket(dom=%d, type=%d) -> fd=%d", domain, stype, VK_VSOCK_FD_BASE + idx);
  return VK_VSOCK_FD_BASE + idx;
}

int vk_net_socketpair(int domain, int type, int protocol, int sv[2]) {
  (void)protocol;
  vk_loopback_init();
  if (!sv) { errno = EINVAL; return -1; }
  int nonblock = (type & BIONIC_SOCK_NONBLOCK) ? 1 : 0;
  int stype = type & 0xF;
  if (stype != BIONIC_SOCK_STREAM && stype != BIONIC_SOCK_DGRAM) stype = BIONIC_SOCK_STREAM;

  mutexLock(&g_net_mtx);
  int a = alloc_sock_locked(domain, stype, nonblock);
  int b = (a >= 0) ? alloc_sock_locked(domain, stype, nonblock) : -1;
  if (a < 0 || b < 0) {
    if (a >= 0) g_socks[a].in_use = 0;
    mutexUnlock(&g_net_mtx);
    errno = EMFILE;
    return -1;
  }
  g_socks[a].connected = 1;
  g_socks[a].peer_idx = b;
  g_socks[a].local_addr_be = LOOPBACK_BE;
  g_socks[a].local_port_be = next_ephemeral_port_be();
  g_socks[a].remote_addr_be = LOOPBACK_BE;

  g_socks[b].connected = 1;
  g_socks[b].peer_idx = a;
  g_socks[b].local_addr_be = LOOPBACK_BE;
  g_socks[b].local_port_be = next_ephemeral_port_be();
  g_socks[b].remote_addr_be = LOOPBACK_BE;

  g_socks[a].remote_port_be = g_socks[b].local_port_be;
  g_socks[b].remote_port_be = g_socks[a].local_port_be;
  mutexUnlock(&g_net_mtx);

  sv[0] = VK_VSOCK_FD_BASE + a;
  sv[1] = VK_VSOCK_FD_BASE + b;
  return 0;
}

int vk_net_bind(int fd, const void *addr, uint32_t addrlen) {
  vk_loopback_init();
  mutexLock(&g_net_mtx);
  int idx = idx_of(fd);
  if (idx < 0) { mutexUnlock(&g_net_mtx); errno = EBADF; return -1; }

  uint32_t ip_be = LOOPBACK_BE;
  uint16_t port_be = 0;
  if (addr && addrlen >= sizeof(struct bionic_sockaddr_in)) {
    const struct bionic_sockaddr_in *sin = (const struct bionic_sockaddr_in *)addr;
    if (sin->sin_family == BIONIC_AF_INET) {
      if (!is_loopback_addr_be(sin->sin_addr)) {
        mutexUnlock(&g_net_mtx);
        errno = EADDRNOTAVAIL;
        return -1;
      }
      ip_be = sin->sin_addr ? sin->sin_addr : LOOPBACK_BE;
      port_be = sin->sin_port;
    }
  }
  if (port_be == 0) port_be = next_ephemeral_port_be();

  g_socks[idx].bound = 1;
  g_socks[idx].local_addr_be = ip_be;
  g_socks[idx].local_port_be = port_be;
  mutexUnlock(&g_net_mtx);

  if (g_vk_cfg.trace_net) LOGI("net", "bind(fd=%d, port=%u)", fd, (unsigned)vk_htons(port_be));
  return 0;
}

int vk_net_listen(int fd, int backlog) {
  (void)backlog;
  vk_loopback_init();
  mutexLock(&g_net_mtx);
  int idx = idx_of(fd);
  if (idx < 0) { mutexUnlock(&g_net_mtx); errno = EBADF; return -1; }
  g_socks[idx].listening = 1;
  mutexUnlock(&g_net_mtx);
  if (g_vk_cfg.trace_net) LOGI("net", "listen(fd=%d, port=%u)", fd, (unsigned)vk_htons(g_socks[idx].local_port_be));
  return 0;
}

int vk_net_accept(int fd, void *addr, uint32_t *addrlen) {
  vk_loopback_init();
  mutexLock(&g_net_mtx);
  for (;;) {
    int idx = idx_of(fd);
    if (idx < 0 || !g_socks[idx].listening) {
      mutexUnlock(&g_net_mtx);
      errno = EBADF;
      return -1;
    }
    VkVSock *lst = &g_socks[idx];
    if (lst->accept_head != lst->accept_tail) {
      int child = lst->accept_q[lst->accept_head];
      lst->accept_head = (lst->accept_head + 1) % ACCEPT_Q_CAP;
      if (addr && addrlen && *addrlen >= sizeof(struct bionic_sockaddr_in)) {
        struct bionic_sockaddr_in *sin = (struct bionic_sockaddr_in *)addr;
        memset(sin, 0, sizeof(*sin));
        sin->sin_family = BIONIC_AF_INET;
        sin->sin_addr = g_socks[child].remote_addr_be;
        sin->sin_port = g_socks[child].remote_port_be;
        *addrlen = sizeof(*sin);
      }
      mutexUnlock(&g_net_mtx);
      if (g_vk_cfg.trace_net) LOGI("net", "accept(fd=%d) -> child_fd=%d", fd, VK_VSOCK_FD_BASE + child);
      return VK_VSOCK_FD_BASE + child;
    }
    if (lst->nonblock) {
      mutexUnlock(&g_net_mtx);
      errno = EAGAIN;
      return -1;
    }
    condvarWaitTimeout(&lst->cv, &g_net_mtx, 50000000ULL);
  }
}

int vk_net_connect(int fd, const void *addr, uint32_t addrlen) {
  vk_loopback_init();
  if (!addr || addrlen < sizeof(struct bionic_sockaddr_in)) {
    errno = EINVAL;
    return -1;
  }
  const struct bionic_sockaddr_in *sin = (const struct bionic_sockaddr_in *)addr;
  if (sin->sin_family != BIONIC_AF_INET || !is_loopback_addr_be(sin->sin_addr)) {
    if (g_vk_cfg.trace_net) LOGI("net", "connect(fd=%d) non-loopback refused (offline)", fd);
    errno = ECONNREFUSED;
    return -1;
  }

  uint16_t dst_port = sin->sin_port;
  mutexLock(&g_net_mtx);
  int cidx = idx_of(fd);
  if (cidx < 0) { mutexUnlock(&g_net_mtx); errno = EBADF; return -1; }

  if (g_socks[cidx].type == BIONIC_SOCK_DGRAM) {
    if (!g_socks[cidx].bound) {
      g_socks[cidx].bound = 1;
      g_socks[cidx].local_addr_be = LOOPBACK_BE;
      g_socks[cidx].local_port_be = next_ephemeral_port_be();
    }
    g_socks[cidx].connected = 1;
    g_socks[cidx].remote_addr_be = LOOPBACK_BE;
    g_socks[cidx].remote_port_be = dst_port;
    mutexUnlock(&g_net_mtx);
    return 0;
  }

  int lidx = -1;
  for (int i = 0; i < VK_VSOCK_MAX; i++) {
    if (g_socks[i].in_use && g_socks[i].listening && g_socks[i].local_port_be == dst_port) {
      lidx = i;
      break;
    }
  }
  if (lidx < 0) {
    mutexUnlock(&g_net_mtx);
    if (g_vk_cfg.trace_net) LOGI("net", "connect(fd=%d, 127.0.0.1:%u) -> ECONNREFUSED", fd, (unsigned)vk_htons(dst_port));
    errno = ECONNREFUSED;
    return -1;
  }

  int next_tail = (g_socks[lidx].accept_tail + 1) % ACCEPT_Q_CAP;
  if (next_tail == g_socks[lidx].accept_head) {
    mutexUnlock(&g_net_mtx);
    errno = ECONNREFUSED;
    return -1;
  }

  int sidx = alloc_sock_locked(BIONIC_AF_INET, BIONIC_SOCK_STREAM, 0);
  if (sidx < 0) {
    mutexUnlock(&g_net_mtx);
    errno = EMFILE;
    return -1;
  }

  if (!g_socks[cidx].bound) {
    g_socks[cidx].bound = 1;
    g_socks[cidx].local_addr_be = LOOPBACK_BE;
    g_socks[cidx].local_port_be = next_ephemeral_port_be();
  }
  g_socks[cidx].connected = 1;
  g_socks[cidx].peer_closed = 0;
  g_socks[cidx].peer_idx = sidx;
  g_socks[cidx].remote_addr_be = LOOPBACK_BE;
  g_socks[cidx].remote_port_be = dst_port;

  g_socks[sidx].bound = 1;
  g_socks[sidx].connected = 1;
  g_socks[sidx].peer_closed = 0;
  g_socks[sidx].peer_idx = cidx;
  g_socks[sidx].local_addr_be = LOOPBACK_BE;
  g_socks[sidx].local_port_be = dst_port;
  g_socks[sidx].remote_addr_be = LOOPBACK_BE;
  g_socks[sidx].remote_port_be = g_socks[cidx].local_port_be;

  g_socks[lidx].accept_q[g_socks[lidx].accept_tail] = sidx;
  g_socks[lidx].accept_tail = next_tail;

  condvarWakeAll(&g_socks[lidx].cv);
  condvarWakeAll(&g_poll_cv);
  mutexUnlock(&g_net_mtx);

  if (g_vk_cfg.trace_net) LOGI("net", "connect(fd=%d, 127.0.0.1:%u) -> OK (srv_fd=%d)",
                               fd, (unsigned)vk_htons(dst_port), VK_VSOCK_FD_BASE + sidx);
  return 0;
}

long vk_net_send(int fd, const void *buf, size_t len, int flags) {
  (void)flags;
  if (!buf && len > 0) { errno = EFAULT; return -1; }
  mutexLock(&g_net_mtx);
  int idx = idx_of(fd);
  if (idx < 0) { mutexUnlock(&g_net_mtx); errno = EBADF; return -1; }
  VkVSock *s = &g_socks[idx];
  if (s->type == BIONIC_SOCK_DGRAM && s->connected) {
    struct bionic_sockaddr_in dst = { BIONIC_AF_INET, s->remote_port_be, s->remote_addr_be, {0} };
    mutexUnlock(&g_net_mtx);
    return vk_net_sendto(fd, buf, len, flags, &dst, sizeof(dst));
  }
  if (!s->connected || s->peer_idx < 0 || !g_socks[s->peer_idx].in_use) {
    mutexUnlock(&g_net_mtx);
    errno = EPIPE;
    return -1;
  }
  if (len == 0) { mutexUnlock(&g_net_mtx); return 0; }
  VkVSock *peer = &g_socks[s->peer_idx];
  size_t need = peer->rx_len + len;
  if (need > peer->rx_cap) {
    size_t ncap = peer->rx_cap ? peer->rx_cap * 2 : 4096;
    while (ncap < need) ncap *= 2;
    uint8_t *nb = realloc(peer->rx_buf, ncap);
    if (!nb) { mutexUnlock(&g_net_mtx); errno = ENOMEM; return -1; }
    peer->rx_buf = nb;
    peer->rx_cap = ncap;
  }
  memcpy(peer->rx_buf + peer->rx_len, buf, len);
  peer->rx_len += len;
  s->tx_pkts++;
  int log_defer = 0;
  size_t peer_rx = peer->rx_len;
  if (!g_vk_core_ready && !peer->listening && peer->type == BIONIC_SOCK_STREAM &&
      peer->local_port_be == vk_htons(56722) && peer->tx_pkts >= 3) {
    static volatile int defer_logged = 0;
    if (!__atomic_exchange_n(&defer_logged, 1, __ATOMIC_RELAXED)) log_defer = 1;
  }
  condvarWakeAll(&peer->cv);
  condvarWakeAll(&g_poll_cv);
  mutexUnlock(&g_net_mtx);
  if (log_defer) {
    LOGI("net", "Deferring post-login packet on :56722 (%zu B) until g_InitCore completes", peer_rx);
  }
  return (long)len;
}

static int sock_defer_preinit_locked(const VkVSock *s) {
  return (!g_vk_core_ready && !s->listening && s->type == BIONIC_SOCK_STREAM &&
          s->local_port_be == vk_htons(56722) && s->tx_pkts >= 3 && !s->peer_closed);
}

long vk_net_recv(int fd, void *buf, size_t len, int flags) {
  if (!buf && len > 0) { errno = EFAULT; return -1; }
  mutexLock(&g_net_mtx);
  uint64_t waited_ms = 0;
  for (;;) {
    int idx = idx_of(fd);
    if (idx < 0) { mutexUnlock(&g_net_mtx); errno = EBADF; return -1; }
    VkVSock *s = &g_socks[idx];
    if (s->type == BIONIC_SOCK_DGRAM) {
      mutexUnlock(&g_net_mtx);
      return vk_net_recvfrom(fd, buf, len, flags, NULL, NULL);
    }
    if (s->rx_len > 0 && !sock_defer_preinit_locked(s)) {
      size_t take = (len < s->rx_len) ? len : s->rx_len;
      memcpy(buf, s->rx_buf, take);
      if (!(flags & BIONIC_MSG_PEEK)) {
        size_t rem = s->rx_len - take;
        if (rem > 0) memmove(s->rx_buf, s->rx_buf + take, rem);
        s->rx_len = rem;
      }
      mutexUnlock(&g_net_mtx);
      return (long)take;
    }
    if (s->peer_closed || s->peer_idx < 0 || !g_socks[s->peer_idx].in_use) {
      mutexUnlock(&g_net_mtx);
      return 0; /* EOF */
    }
    if (s->nonblock) {
      mutexUnlock(&g_net_mtx);
      errno = EAGAIN;
      return -1;
    }
    if (s->rcv_timeout_ms > 0 && waited_ms >= s->rcv_timeout_ms) {
      mutexUnlock(&g_net_mtx);
      errno = EAGAIN;
      return -1;
    }
    condvarWaitTimeout(&s->cv, &g_net_mtx, 20000000ULL);
    waited_ms += 20;
  }
}

long vk_net_sendto(int fd, const void *buf, size_t len, int flags, const void *dest_addr, uint32_t addrlen) {
  (void)flags;
  if (!dest_addr || addrlen < sizeof(struct bionic_sockaddr_in)) {
    return vk_net_send(fd, buf, len, flags);
  }
  const struct bionic_sockaddr_in *sin = (const struct bionic_sockaddr_in *)dest_addr;
  if (sin->sin_family != BIONIC_AF_INET || !is_loopback_addr_be(sin->sin_addr)) {
    errno = ENETUNREACH;
    return -1;
  }

  mutexLock(&g_net_mtx);
  int idx = idx_of(fd);
  if (idx < 0) { mutexUnlock(&g_net_mtx); errno = EBADF; return -1; }
  if (!g_socks[idx].bound) {
    g_socks[idx].bound = 1;
    g_socks[idx].local_addr_be = LOOPBACK_BE;
    g_socks[idx].local_port_be = next_ephemeral_port_be();
  }
  int dst = -1;
  for (int i = 0; i < VK_VSOCK_MAX; i++) {
    if (g_socks[i].in_use && g_socks[i].type == BIONIC_SOCK_DGRAM &&
        g_socks[i].bound && g_socks[i].local_port_be == sin->sin_port) {
      dst = i;
      break;
    }
  }
  if (dst < 0) {
    mutexUnlock(&g_net_mtx);
    return (long)len; /* UDP drops silently if no listener */
  }
  VkVSock *d = &g_socks[dst];
  int next_tail = (d->dg_tail + 1) % DGRAM_Q_CAP;
  if (next_tail != d->dg_head) {
    DgramPacket *pkt = &d->dgrams[d->dg_tail];
    pkt->src_addr_be = LOOPBACK_BE;
    pkt->src_port_be = g_socks[idx].local_port_be;
    pkt->len = len;
    pkt->data = len ? malloc(len) : NULL;
    if (!len || pkt->data) {
      if (len) memcpy(pkt->data, buf, len);
      d->dg_tail = next_tail;
      condvarWakeAll(&d->cv);
      condvarWakeAll(&g_poll_cv);
    }
  }
  mutexUnlock(&g_net_mtx);
  return (long)len;
}

long vk_net_recvfrom(int fd, void *buf, size_t len, int flags, void *src_addr, uint32_t *addrlen) {
  (void)flags;
  mutexLock(&g_net_mtx);
  uint64_t waited_ms = 0;
  for (;;) {
    int idx = idx_of(fd);
    if (idx < 0) { mutexUnlock(&g_net_mtx); errno = EBADF; return -1; }
    VkVSock *s = &g_socks[idx];
    if (s->type != BIONIC_SOCK_DGRAM) {
      if (src_addr && addrlen && *addrlen >= sizeof(struct bionic_sockaddr_in)) {
        struct bionic_sockaddr_in *sin = (struct bionic_sockaddr_in *)src_addr;
        memset(sin, 0, sizeof(*sin));
        sin->sin_family = BIONIC_AF_INET;
        sin->sin_addr = s->remote_addr_be;
        sin->sin_port = s->remote_port_be;
        *addrlen = sizeof(*sin);
      }
      mutexUnlock(&g_net_mtx);
      return vk_net_recv(fd, buf, len, flags);
    }
    if (s->dg_head != s->dg_tail) {
      DgramPacket pkt = s->dgrams[s->dg_head];
      s->dg_head = (s->dg_head + 1) % DGRAM_Q_CAP;
      size_t take = (len < pkt.len) ? len : pkt.len;
      if (take > 0 && buf && pkt.data) memcpy(buf, pkt.data, take);
      if (src_addr && addrlen && *addrlen >= sizeof(struct bionic_sockaddr_in)) {
        struct bionic_sockaddr_in *sin = (struct bionic_sockaddr_in *)src_addr;
        memset(sin, 0, sizeof(*sin));
        sin->sin_family = BIONIC_AF_INET;
        sin->sin_addr = pkt.src_addr_be;
        sin->sin_port = pkt.src_port_be;
        *addrlen = sizeof(*sin);
      }
      free(pkt.data);
      mutexUnlock(&g_net_mtx);
      return (long)take;
    }
    if (s->nonblock) {
      mutexUnlock(&g_net_mtx);
      errno = EAGAIN;
      return -1;
    }
    if (s->rcv_timeout_ms > 0 && waited_ms >= s->rcv_timeout_ms) {
      mutexUnlock(&g_net_mtx);
      errno = EAGAIN;
      return -1;
    }
    condvarWaitTimeout(&s->cv, &g_net_mtx, 20000000ULL);
    waited_ms += 20;
  }
}

int vk_net_shutdown(int fd, int how) {
  (void)how;
  mutexLock(&g_net_mtx);
  int idx = idx_of(fd);
  if (idx >= 0 && g_socks[idx].peer_idx >= 0) {
    int pidx = g_socks[idx].peer_idx;
    if (g_socks[pidx].in_use) {
      g_socks[pidx].peer_closed = 1;
      condvarWakeAll(&g_socks[pidx].cv);
    }
    condvarWakeAll(&g_poll_cv);
  }
  mutexUnlock(&g_net_mtx);
  return 0;
}

int vk_net_close(int fd) {
  mutexLock(&g_net_mtx);
  int idx = idx_of(fd);
  if (idx < 0) { mutexUnlock(&g_net_mtx); errno = EBADF; return -1; }
  VkVSock *s = &g_socks[idx];
  if (s->peer_idx >= 0 && g_socks[s->peer_idx].in_use) {
    VkVSock *peer = &g_socks[s->peer_idx];
    peer->peer_closed = 1;
    peer->peer_idx = -1;
    condvarWakeAll(&peer->cv);
  }
  free(s->rx_buf);
  while (s->dg_head != s->dg_tail) {
    free(s->dgrams[s->dg_head].data);
    s->dg_head = (s->dg_head + 1) % DGRAM_Q_CAP;
  }
  s->in_use = 0;
  s->listening = 0;
  s->connected = 0;
  condvarWakeAll(&s->cv);
  condvarWakeAll(&g_poll_cv);
  mutexUnlock(&g_net_mtx);
  return 0;
}

int vk_net_setsockopt(int fd, int level, int optname, const void *optval, uint32_t optlen) {
  mutexLock(&g_net_mtx);
  int idx = idx_of(fd);
  if (idx >= 0 && level == BIONIC_SOL_SOCKET && (optname == BIONIC_SO_RCVTIMEO) &&
      optval && optlen >= sizeof(struct bionic_timeval)) {
    const struct bionic_timeval *tv = (const struct bionic_timeval *)optval;
    uint64_t ms = (uint64_t)(tv->tv_sec > 0 ? tv->tv_sec * 1000LL : 0) +
                  (uint64_t)(tv->tv_usec > 0 ? tv->tv_usec / 1000LL : 0);
    g_socks[idx].rcv_timeout_ms = ms;
  }
  mutexUnlock(&g_net_mtx);
  return 0;
}

int vk_net_getsockopt(int fd, int level, int optname, void *optval, uint32_t *optlen) {
  (void)fd;
  if (level == BIONIC_SOL_SOCKET && optname == BIONIC_SO_ERROR && optval && optlen && *optlen >= 4) {
    *(int32_t *)optval = 0;
    *optlen = 4;
    return 0;
  }
  if (optval && optlen && *optlen >= 4) *(int32_t *)optval = 0;
  return 0;
}

int vk_net_getsockname(int fd, void *addr, uint32_t *addrlen) {
  mutexLock(&g_net_mtx);
  int idx = idx_of(fd);
  if (idx < 0) { mutexUnlock(&g_net_mtx); errno = EBADF; return -1; }
  if (addr && addrlen && *addrlen >= sizeof(struct bionic_sockaddr_in)) {
    struct bionic_sockaddr_in *sin = (struct bionic_sockaddr_in *)addr;
    memset(sin, 0, sizeof(*sin));
    sin->sin_family = BIONIC_AF_INET;
    sin->sin_addr = g_socks[idx].local_addr_be ? g_socks[idx].local_addr_be : LOOPBACK_BE;
    sin->sin_port = g_socks[idx].local_port_be;
    *addrlen = sizeof(*sin);
  }
  mutexUnlock(&g_net_mtx);
  return 0;
}

int vk_net_getpeername(int fd, void *addr, uint32_t *addrlen) {
  mutexLock(&g_net_mtx);
  int idx = idx_of(fd);
  if (idx < 0 || !g_socks[idx].connected) { mutexUnlock(&g_net_mtx); errno = ENOTCONN; return -1; }
  if (addr && addrlen && *addrlen >= sizeof(struct bionic_sockaddr_in)) {
    struct bionic_sockaddr_in *sin = (struct bionic_sockaddr_in *)addr;
    memset(sin, 0, sizeof(*sin));
    sin->sin_family = BIONIC_AF_INET;
    sin->sin_addr = g_socks[idx].remote_addr_be ? g_socks[idx].remote_addr_be : LOOPBACK_BE;
    sin->sin_port = g_socks[idx].remote_port_be;
    *addrlen = sizeof(*sin);
  }
  mutexUnlock(&g_net_mtx);
  return 0;
}

int vk_net_fcntl(int fd, int cmd, long arg) {
  mutexLock(&g_net_mtx);
  int idx = idx_of(fd);
  if (idx < 0) { mutexUnlock(&g_net_mtx); errno = EBADF; return -1; }
  int r = 0;
  if (cmd == BIONIC_F_GETFL) {
    r = g_socks[idx].nonblock ? BIONIC_O_NONBLOCK : 0;
  } else if (cmd == BIONIC_F_SETFL) {
    g_socks[idx].nonblock = (arg & BIONIC_O_NONBLOCK) ? 1 : 0;
    r = 0;
  }
  mutexUnlock(&g_net_mtx);
  return r;
}

int vk_net_ioctl(int fd, unsigned long req, void *arg) {
  mutexLock(&g_net_mtx);
  int idx = idx_of(fd);
  if (idx < 0) { mutexUnlock(&g_net_mtx); errno = EBADF; return -1; }
  if (req == BIONIC_FIONBIO && arg) {
    g_socks[idx].nonblock = (*(int *)arg != 0);
    mutexUnlock(&g_net_mtx);
    return 0;
  }
  if (req == BIONIC_FIONREAD && arg) {
    *(int *)arg = sock_defer_preinit_locked(&g_socks[idx]) ? 0 : (int)g_socks[idx].rx_len;
    mutexUnlock(&g_net_mtx);
    return 0;
  }
  mutexUnlock(&g_net_mtx);
  return 0;
}

static int sock_readable_locked(const VkVSock *s) {
  if (sock_defer_preinit_locked(s)) return 0;
  if (s->listening) return s->accept_head != s->accept_tail;
  if (s->type == BIONIC_SOCK_DGRAM) return s->dg_head != s->dg_tail;
  return s->rx_len > 0 || s->peer_closed;
}

void vk_loopback_wake_all(void) {
  if (!g_net_init) return;
  mutexLock(&g_net_mtx);
  for (int i = 0; i < VK_VSOCK_MAX; i++) {
    if (g_socks[i].in_use) condvarWakeAll(&g_socks[i].cv);
  }
  condvarWakeAll(&g_poll_cv);
  mutexUnlock(&g_net_mtx);
}

int vk_net_poll(void *fds_ptr, unsigned long nfds, int timeout_ms) {
  struct bionic_pollfd *fds = (struct bionic_pollfd *)fds_ptr;
  if (!fds && nfds > 0) { errno = EINVAL; return -1; }

  int64_t elapsed = 0;
  mutexLock(&g_net_mtx);
  for (;;) {
    int ready = 0;
    for (unsigned long i = 0; i < nfds; i++) {
      fds[i].revents = 0;
      int idx = idx_of(fds[i].fd);
      if (idx < 0) {
        if (fds[i].fd >= 0) { fds[i].revents = BIONIC_POLLERR; ready++; }
        continue;
      }
      const VkVSock *s = &g_socks[idx];
      if ((fds[i].events & (BIONIC_POLLIN | BIONIC_POLLRDNORM)) && sock_readable_locked(s)) {
        fds[i].revents |= (int16_t)(fds[i].events & (BIONIC_POLLIN | BIONIC_POLLRDNORM));
        if (s->peer_closed && s->rx_len == 0 && !s->listening) fds[i].revents |= BIONIC_POLLHUP;
      }
      if ((fds[i].events & (BIONIC_POLLOUT | BIONIC_POLLWRNORM)) && (s->connected || s->type == BIONIC_SOCK_DGRAM)) {
        fds[i].revents |= (int16_t)(fds[i].events & (BIONIC_POLLOUT | BIONIC_POLLWRNORM));
      }
      if (fds[i].revents) ready++;
    }
    if (ready > 0 || timeout_ms == 0) {
      mutexUnlock(&g_net_mtx);
      return ready;
    }
    if (timeout_ms > 0 && elapsed >= timeout_ms) {
      mutexUnlock(&g_net_mtx);
      return 0;
    }
    u64 step_ms = 20;
    if (timeout_ms > 0 && (u64)(timeout_ms - elapsed) < step_ms)
      step_ms = (u64)(timeout_ms - elapsed);
    condvarWaitTimeout(&g_poll_cv, &g_net_mtx, step_ms * 1000000ULL);
    elapsed += (int64_t)step_ms;
  }
}

typedef struct { unsigned long bits[16]; } vk_fd_set;
static int fdset_has(const vk_fd_set *s, int fd) {
  if (!s || fd < 0 || fd >= 1024) return 0;
  return (int)((s->bits[fd / (8 * sizeof(unsigned long))] >> (fd % (8 * sizeof(unsigned long)))) & 1ul);
}
static void fdset_set(vk_fd_set *s, int fd) {
  if (!s || fd < 0 || fd >= 1024) return;
  s->bits[fd / (8 * sizeof(unsigned long))] |= (1ul << (fd % (8 * sizeof(unsigned long))));
}

int vk_net_select(int nfds, void *readfds, void *writefds, void *exceptfds, void *timeout) {
  vk_fd_set *rf = (vk_fd_set *)readfds;
  vk_fd_set *wf = (vk_fd_set *)writefds;
  vk_fd_set *ef = (vk_fd_set *)exceptfds;
  vk_fd_set orig_r, orig_w;
  if (rf) orig_r = *rf; else memset(&orig_r, 0, sizeof(orig_r));
  if (wf) orig_w = *wf; else memset(&orig_w, 0, sizeof(orig_w));

  int64_t timeout_ms = -1;
  if (timeout) {
    const struct bionic_timeval *tv = (const struct bionic_timeval *)timeout;
    timeout_ms = (tv->tv_sec * 1000LL) + (tv->tv_usec / 1000LL);
    if (timeout_ms < 0) timeout_ms = 0;
  }

  int64_t elapsed = 0;
  mutexLock(&g_net_mtx);
  for (;;) {
    int ready = 0;
    if (rf) memset(rf, 0, sizeof(*rf));
    if (wf) memset(wf, 0, sizeof(*wf));
    if (ef) memset(ef, 0, sizeof(*ef));

    int limit = (nfds > 1024) ? 1024 : nfds;
    for (int fd = VK_VSOCK_FD_BASE; fd < limit; fd++) {
      int rwant = rf && fdset_has(&orig_r, fd);
      int wwant = wf && fdset_has(&orig_w, fd);
      if (!rwant && !wwant) continue;
      int idx = idx_of(fd);
      if (idx < 0) continue;
      const VkVSock *s = &g_socks[idx];
      if (rwant && sock_readable_locked(s)) { fdset_set(rf, fd); ready++; }
      if (wwant && (s->connected || s->type == BIONIC_SOCK_DGRAM)) { fdset_set(wf, fd); ready++; }
    }

    if (ready > 0 || timeout_ms == 0) {
      mutexUnlock(&g_net_mtx);
      return ready;
    }
    if (timeout_ms > 0 && elapsed >= timeout_ms) {
      mutexUnlock(&g_net_mtx);
      return 0;
    }
    u64 step_ms = 20;
    if (timeout_ms > 0 && (u64)(timeout_ms - elapsed) < step_ms)
      step_ms = (u64)(timeout_ms - elapsed);
    condvarWaitTimeout(&g_poll_cv, &g_net_mtx, step_ms * 1000000ULL);
    elapsed += (int64_t)step_ms;
  }
}

int vk_net_getaddrinfo(const char *node, const char *service, const void *hints, void **res) {
  (void)hints;
  if (!res) return -4;
  *res = NULL;

  int is_local = (!node || !node[0] || strcmp(node, "127.0.0.1") == 0 || strcasecmp(node, "localhost") == 0);
  if (!is_local) {
    if (g_vk_cfg.trace_net) LOGI("net", "getaddrinfo(%s) refused (offline)", node ? node : "null");
    return -2; /* EAI_NONAME */
  }

  uint16_t port = service ? (uint16_t)atoi(service) : 0;
  struct bionic_addrinfo *ai = calloc(1, sizeof(struct bionic_addrinfo) + sizeof(struct bionic_sockaddr_in));
  if (!ai) return -10;
  struct bionic_sockaddr_in *sin = (struct bionic_sockaddr_in *)(ai + 1);
  sin->sin_family = BIONIC_AF_INET;
  sin->sin_port = vk_htons(port);
  sin->sin_addr = LOOPBACK_BE;

  ai->ai_family = BIONIC_AF_INET;
  ai->ai_socktype = BIONIC_SOCK_STREAM;
  ai->ai_addrlen = sizeof(struct bionic_sockaddr_in);
  ai->ai_addr = sin;
  *res = ai;
  return 0;
}

void vk_net_freeaddrinfo(void *res) {
  free(res);
}

int vk_net_getnameinfo(const void *addr, uint32_t addrlen, char *host, uint32_t hostlen, char *serv, uint32_t servlen, int flags) {
  (void)flags;
  if (!addr || addrlen < sizeof(struct bionic_sockaddr_in)) return -1;
  const struct bionic_sockaddr_in *sin = (const struct bionic_sockaddr_in *)addr;
  if (host && hostlen) {
    uint32_t ip = vk_htonl(sin->sin_addr);
    snprintf(host, hostlen, "%u.%u.%u.%u", (ip >> 24) & 0xff, (ip >> 16) & 0xff, (ip >> 8) & 0xff, ip & 0xff);
  }
  if (serv && servlen) {
    snprintf(serv, servlen, "%u", (unsigned)vk_htons(sin->sin_port));
  }
  return 0;
}

struct bionic_hostent {
  char *h_name;
  char **h_aliases;
  int h_addrtype;
  int h_length;
  char **h_addr_list;
};

void *vk_net_gethostbyname(const char *name) {
  if (!name || (strcmp(name, "127.0.0.1") != 0 && strcasecmp(name, "localhost") != 0))
    return NULL;
  static struct bionic_hostent he;
  static uint32_t addr = LOOPBACK_BE;
  static char *addr_list[2] = { (char *)&addr, NULL };
  static char *aliases[1] = { NULL };
  static char hname[] = "localhost";
  he.h_name = hname;
  he.h_aliases = aliases;
  he.h_addrtype = BIONIC_AF_INET;
  he.h_length = 4;
  he.h_addr_list = addr_list;
  return &he;
}

int vk_net_gethostname(char *name, size_t len) {
  if (name && len) snprintf(name, len, "switch");
  return 0;
}

uint32_t vk_net_inet_addr(const char *cp) {
  if (!cp) return 0xFFFFFFFFu;
  unsigned a, b, c, d;
  if (sscanf(cp, "%u.%u.%u.%u", &a, &b, &c, &d) != 4 || a > 255 || b > 255 || c > 255 || d > 255)
    return 0xFFFFFFFFu;
  return (a) | (b << 8) | (c << 16) | (d << 24);
}

char *vk_net_inet_ntoa(uint32_t in) {
  static char buf[32];
  snprintf(buf, sizeof(buf), "%u.%u.%u.%u",
           in & 0xffu, (in >> 8) & 0xffu, (in >> 16) & 0xffu, (in >> 24) & 0xffu);
  return buf;
}

int vk_net_inet_pton(int af, const char *src, void *dst) {
  if (!src || !dst) return 0;
  if (af == BIONIC_AF_INET) {
    unsigned a, b, c, d;
    if (sscanf(src, "%u.%u.%u.%u", &a, &b, &c, &d) != 4 || a > 255 || b > 255 || c > 255 || d > 255)
      return 0;
    *(uint32_t *)dst = (a) | (b << 8) | (c << 16) | (d << 24);
    return 1;
  }
  return 0;
}

const char *vk_net_inet_ntop(int af, const void *src, char *dst, uint32_t size) {
  if (!src || !dst || !size) return NULL;
  if (af == BIONIC_AF_INET) {
    const uint8_t *b = (const uint8_t *)src;
    snprintf(dst, size, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
    return dst;
  }
  return NULL;
}

unsigned vk_net_if_nametoindex(const char *ifname) {
  (void)ifname;
  return 0;
}

/* ---- Milestone 1 loopback echo self-test ---- */
typedef struct {
  int srv_fd;
  int ok;
} EchoArg;

static void *echo_server_thread(void *p) {
  EchoArg *a = (EchoArg *)p;
  struct bionic_sockaddr_in cli;
  uint32_t clen = sizeof(cli);
  int cfd = vk_net_accept(a->srv_fd, &cli, &clen);
  if (cfd >= 0) {
    char buf[32] = {0};
    long r = vk_net_recv(cfd, buf, sizeof(buf) - 1, 0);
    if (r == 4 && strcmp(buf, "PING") == 0) {
      vk_net_send(cfd, "PONG", 4, 0);
      a->ok = 1;
    }
    vk_net_close(cfd);
  }
  return NULL;
}

int vk_loopback_selftest(void) {
  vk_loopback_init();
  int sfd = vk_net_socket(BIONIC_AF_INET, BIONIC_SOCK_STREAM, 0);
  if (sfd < 0) return -1;

  struct bionic_sockaddr_in addr;
  memset(&addr, 0, sizeof(addr));
  addr.sin_family = BIONIC_AF_INET;
  addr.sin_addr = LOOPBACK_BE;
  addr.sin_port = vk_htons(17777);

  if (vk_net_bind(sfd, &addr, sizeof(addr)) != 0 || vk_net_listen(sfd, 4) != 0) {
    vk_net_close(sfd);
    return -2;
  }

  EchoArg arg = { .srv_fd = sfd, .ok = 0 };
  pthread_t th;
  if (pthread_create(&th, NULL, echo_server_thread, &arg) != 0) {
    vk_net_close(sfd);
    return -3;
  }

  int cfd = vk_net_socket(BIONIC_AF_INET, BIONIC_SOCK_STREAM, 0);
  int rc = -4;
  if (cfd >= 0 && vk_net_connect(cfd, &addr, sizeof(addr)) == 0) {
    if (vk_net_send(cfd, "PING", 4, 0) == 4) {
      char rep[16] = {0};
      long r = vk_net_recv(cfd, rep, sizeof(rep) - 1, 0);
      if (r == 4 && strcmp(rep, "PONG") == 0) rc = 0;
    }
    vk_net_close(cfd);
  }

  pthread_join(th, NULL);
  vk_net_close(sfd);
  return (rc == 0 && arg.ok) ? 0 : -5;
}
