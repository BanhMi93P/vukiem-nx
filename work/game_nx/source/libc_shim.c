/* libc_shim.c -- Bionic ARM64 ABI compatibility layer for Vu Kiem Offline NX. */
#define _GNU_SOURCE

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <math.h>
#include <pthread.h>
#include <setjmp.h>
#include <stdalign.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>
#include <wctype.h>
#include <switch.h>

#include "config.h"
#include "util.h"
#include "debug_log.h"
#include "android_fs.h"
#include "nx_loopback.h"
#include "so_util.h"
#include "crash_handler.h"
#include "libc_shim.h"

uint64_t __stack_chk_guard_fake = 0x0ull;
uint8_t fake_sF[3][0x100];
FILE *fake_stdin_ptr  = (FILE *)&fake_sF[0];
FILE *fake_stdout_ptr = (FILE *)&fake_sF[1];
FILE *fake_stderr_ptr = (FILE *)&fake_sF[2];
static char z_ctype_table[257];
const char *z_ctype_ptr = z_ctype_table;

__attribute__((constructor)) static void z_ctype_init(void) {
  z_ctype_table[0] = 0; /* EOF (-1) */
  for (int c = 0; c < 256; c++) {
    unsigned char f = 0;
    if (isupper(c))  f |= 0x01;
    if (islower(c))  f |= 0x02;
    if (isdigit(c))  f |= 0x04;
    if (isspace(c))  f |= 0x08;
    if (ispunct(c))  f |= 0x10;
    if (iscntrl(c))  f |= 0x20;
    if (isxdigit(c)) f |= 0x40;
    if (c == ' ')    f |= 0x80;
    z_ctype_table[c + 1] = (char)f;
  }
}

/* ---- Logging & System ---- */
int __android_log_print_fake(int prio, const char *tag, const char *fmt, ...) {
  (void)prio;
  char msg[1024];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(msg, sizeof(msg), fmt ? fmt : "", ap);
  va_end(ap);
  LOGI(tag ? tag : "android", "%s", msg);
  return 0;
}

void __android_log_assert_fake(const char *cond, const char *tag, const char *fmt, ...) {
  char msg[512];
  if (fmt) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
  } else {
    snprintf(msg, sizeof(msg), "(none)");
  }
  LOGF(tag ? tag : "assert", "Assertion (%s): %s", cond ? cond : "?", msg);
  abort();
}

void android_set_abort_message_fake(const char *msg) {
  LOGF("abort", "%s", msg ? msg : "(null)");
}

void __stack_chk_fail_fake(void) {
  LOGF("stack", "__stack_chk_fail triggered");
  abort();
}

int __cxa_atexit_fake(void (*fn)(void *), void *arg, void *dso) { (void)fn; (void)arg; (void)dso; return 0; }
void __cxa_finalize_fake(void *dso) { (void)dso; }
int __register_atfork_fake(void) { return 0; }

int __system_property_get_fake(const char *name, char *value) {
  if (!value) return 0;
  const char *v = "";
  if (name) {
    if      (!strcmp(name, "ro.build.version.sdk"))      v = "33";
    else if (!strcmp(name, "ro.build.version.release"))  v = "13";
    else if (!strcmp(name, "ro.build.version.codename")) v = "REL";
    else if (!strcmp(name, "ro.product.cpu.abi"))        v = "arm64-v8a";
    else if (!strcmp(name, "ro.product.cpu.abilist"))    v = "arm64-v8a";
    else if (!strcmp(name, "ro.product.cpu.abilist64"))  v = "arm64-v8a";
    else if (!strcmp(name, "ro.product.model"))          v = g_vk_sys.device_model;
    else if (!strcmp(name, "ro.product.manufacturer"))   v = g_vk_sys.device_brand;
    else if (!strcmp(name, "ro.product.brand"))          v = g_vk_sys.device_brand;
    else if (!strcmp(name, "ro.product.name"))           v = g_vk_sys.device_model;
    else if (!strcmp(name, "ro.product.device"))         v = g_vk_sys.device_model;
    else if (!strcmp(name, "ro.build.product"))          v = g_vk_sys.device_model;
    else if (!strcmp(name, "ro.build.host"))             v = g_vk_sys.build_host;
    else if (!strcmp(name, "ro.hardware"))               v = "nx";
    else if (!strcmp(name, "ro.build.fingerprint"))      v = "Nintendo/Switch/Switch:13/REL/10007:user/release-keys";
    else if (!strcmp(name, "persist.sys.timezone"))      v = "Asia/Ho_Chi_Minh";
  }
  size_t n = strlen(v);
  if (n > 91) n = 91;
  memcpy(value, v, n);
  value[n] = '\0';
  return (int)n;
}

unsigned long getauxval_fake(unsigned long type) {
  if (type == 16) return 0x2UL;    /* AT_HWCAP: HWCAP_ASIMD (NEON) */
  if (type == 6)  return 0x1000UL; /* AT_PAGESZ */
  return 0;
}

int clock_gettime_fake(int bionic_clk, struct timespec *tp) {
  /* Android Bionic: 0=CLOCK_REALTIME, 1=CLOCK_MONOTONIC, 5=CLOCK_REALTIME_COARSE, 6=CLOCK_MONOTONIC_COARSE, 7=CLOCK_BOOTTIME */
  clockid_t nx_clk = (bionic_clk == 0 || bionic_clk == 5) ? CLOCK_REALTIME : CLOCK_MONOTONIC;
  return clock_gettime(nx_clk, tp);
}

#define ARM64_SYS_GETTID            178
#define ARM64_SYS_FUTEX             98
#define ARM64_SYS_SCHED_SETAFFINITY 122
#define ARM64_SYS_GETRANDOM         278

#define FUTEX_WAIT        0
#define FUTEX_WAKE        1
#define FUTEX_WAIT_BITSET 9
#define FUTEX_WAKE_BITSET 10
#define FUTEX_CMD_MASK    0x7f
#define FUTEX_BUCKETS     128

static Mutex   g_futex_lock[FUTEX_BUCKETS];
static CondVar g_futex_cond[FUTEX_BUCKETS];

static long futex_impl(volatile int32_t *uaddr, int op, int val, const struct timespec *to) {
  int cmd = op & FUTEX_CMD_MASK;
  unsigned h = (unsigned)(((uintptr_t)uaddr >> 4) & (FUTEX_BUCKETS - 1));
  if (cmd == FUTEX_WAIT || cmd == FUTEX_WAIT_BITSET) {
    long ret = 0;
    mutexLock(&g_futex_lock[h]);
    if (*uaddr != val) {
      errno = EAGAIN;
      ret = -1;
    } else if (to) {
      u64 ns = (u64)to->tv_sec * 1000000000ULL + (u64)to->tv_nsec;
      if (R_FAILED(condvarWaitTimeout(&g_futex_cond[h], &g_futex_lock[h], ns))) {
        errno = ETIMEDOUT;
        ret = -1;
      }
    } else {
      condvarWaitTimeout(&g_futex_cond[h], &g_futex_lock[h], 16000000ULL);
    }
    mutexUnlock(&g_futex_lock[h]);
    return ret;
  }
  if (cmd == FUTEX_WAKE || cmd == FUTEX_WAKE_BITSET) {
    mutexLock(&g_futex_lock[h]);
    condvarWakeAll(&g_futex_cond[h]);
    mutexUnlock(&g_futex_lock[h]);
    return val > 0 ? val : 0;
  }
  errno = ENOSYS;
  return -1;
}

long syscall_fake(long number, ...) {
  if (number == ARM64_SYS_GETTID) {
    u64 tid = 1;
    if (R_SUCCEEDED(svcGetThreadId(&tid, CUR_THREAD_HANDLE)) && tid)
      return (long)(tid & 0x7fffffff);
    return 1;
  }
  if (number == ARM64_SYS_FUTEX) {
    va_list va; va_start(va, number);
    volatile int32_t *uaddr = va_arg(va, volatile int32_t *);
    int op = va_arg(va, int);
    int val = va_arg(va, int);
    const struct timespec *to = va_arg(va, const struct timespec *);
    va_end(va);
    return futex_impl(uaddr, op, val, to);
  }
  if (number == ARM64_SYS_SCHED_SETAFFINITY) return 0;
  if (number == ARM64_SYS_GETRANDOM) {
    va_list va; va_start(va, number);
    void *buf = va_arg(va, void *);
    size_t len = va_arg(va, size_t);
    va_end(va);
    if (buf && len) randomGet(buf, len);
    return (long)len;
  }
  errno = ENOSYS;
  return -1;
}

long sysconf_fake(int name) {
  switch (name) {
    case 39: case 40: return 0x1000;
    case 96: case 97: return 3;
    case 98: return (1024LL * 1024 * 1024) / 0x1000;
    default: return -1;
  }
}

int getentropy_fake(void *buf, size_t len) {
  if (!buf) { errno = EFAULT; return -1; }
  if (len > 256) { errno = EIO; return -1; }
  if (len > 0) randomGet(buf, len);
  return 0;
}

/* ---- Fortify wrappers ---- */
void *__memcpy_chk_fake(void *d, const void *s, size_t n, size_t dl) { (void)dl; return memcpy(d, s, n); }
void *__memmove_chk_fake(void *d, const void *s, size_t n, size_t dl) { (void)dl; return memmove(d, s, n); }
void *__memset_chk_fake(void *d, int c, size_t n, size_t dl) { (void)dl; return memset(d, c, n); }
char *__strcat_chk_fake(char *d, const char *s, size_t dl) { (void)dl; return strcat(d, s); }
char *__strchr_chk_fake(const char *s, int c, size_t sl) { (void)sl; return z_strchr(s, c); }
char *__strcpy_chk_fake(char *d, const char *s, size_t dl) { (void)dl; return strcpy(d, s); }
size_t __strlen_chk_fake(const char *s, size_t sl) { (void)sl; return z_strlen(s); }
char *__strncpy_chk_fake(char *d, const char *s, size_t n, size_t dl) { (void)dl; return strncpy(d, s, n); }
char *__strncpy_chk2_fake(char *d, const char *s, size_t n, size_t dl, size_t sl) { (void)dl; (void)sl; return strncpy(d, s, n); }
char *__strrchr_chk_fake(const char *s, int c, size_t sl) { (void)sl; return z_strrchr(s, c); }
int __vsnprintf_chk_fake(char *s, size_t m, int f, size_t sl, const char *fmt, va_list va) { (void)f;(void)sl; return vsnprintf(s, m, fmt, va); }
int __vsprintf_chk_fake(char *s, int f, size_t sl, const char *fmt, va_list va) { (void)f;(void)sl; return vsprintf(s, fmt, va); }
long __read_chk_fake(int fd, void *buf, size_t count, size_t buflen) { (void)buflen; return read_fake(fd, buf, count); }
size_t __fread_chk_fake(void *ptr, size_t size, size_t n, FILE *stream, size_t buflen) { (void)buflen; return fread_fake(ptr, size, n, stream); }
size_t __fwrite_chk_fake(const void *ptr, size_t size, size_t n, FILE *stream, size_t buflen) { (void)buflen; return fwrite_fake(ptr, size, n, stream); }
void __FD_SET_chk_fake(int fd, void *set, size_t setlen) {
  (void)setlen;
  if (set && fd >= 0 && fd < 1024) ((unsigned long *)set)[fd / (8 * sizeof(long))] |= (1ul << (fd % (8 * sizeof(long))));
}
void __FD_CLR_chk_fake(int fd, void *set, size_t setlen) {
  (void)setlen;
  if (set && fd >= 0 && fd < 1024) ((unsigned long *)set)[fd / (8 * sizeof(long))] &= ~(1ul << (fd % (8 * sizeof(long))));
}
int __FD_ISSET_chk_fake(int fd, const void *set, size_t setlen) {
  (void)setlen;
  if (set && fd >= 0 && fd < 1024) return (int)((((const unsigned long *)set)[fd / (8 * sizeof(long))] >> (fd % (8 * sizeof(long)))) & 1ul);
  return 0;
}

/* ---- SD flush & write tracking ---- */
#define WFD_MAX 4096
static unsigned char g_write_fd[WFD_MAX];
static unsigned char g_ro_bin_fd[WFD_MAX];
static unsigned char g_savedb_fd[WFD_MAX];
static uint64_t      g_fd_ino[WFD_MAX];
static volatile int  g_diag_db_fd = -1;
static volatile int  g_diag_db_pread_cnt = 0;
static volatile int  g_sd_dirty = 0;
static Mutex         g_pio_lock;
static int           g_pio_init = 0;
static uint64_t path_ino(const char *path);

static void pio_lock(void) {
  if (!g_pio_init) { mutexInit(&g_pio_lock); g_pio_init = 1; }
  mutexLock(&g_pio_lock);
}

/* ---- Open writable fd tracking (Horizon OS TargetLocked workaround for stat/access/unlink) ---- */
#define OTAB_MAX 64
typedef struct {
  int  fd;
  int  delete_on_close;
  char path[ANDROID_PATH_MAX];
} OpenWriteEntry;
static OpenWriteEntry g_otab[OTAB_MAX];
static Mutex          g_otab_lock;
static int            g_otab_init = 0;

static void otab_lock(void) {
  if (!g_otab_init) {
    mutexInit(&g_otab_lock);
    for (int i = 0; i < OTAB_MAX; i++) g_otab[i].fd = -1;
    g_otab_init = 1;
  }
  mutexLock(&g_otab_lock);
}

static void otab_add(int fd, const char *mapped_path) {
  if (fd < 0 || !mapped_path || !mapped_path[0]) return;
  otab_lock();
  int free_idx = -1;
  for (int i = 0; i < OTAB_MAX; i++) {
    if (g_otab[i].fd == fd) { free_idx = i; break; }
    if (free_idx < 0 && g_otab[i].fd < 0) free_idx = i;
  }
  if (free_idx >= 0) {
    g_otab[free_idx].fd = fd;
    g_otab[free_idx].delete_on_close = 0;
    snprintf(g_otab[free_idx].path, sizeof(g_otab[free_idx].path), "%s", mapped_path);
  }
  mutexUnlock(&g_otab_lock);
}

static int otab_find_path(const char *mapped_path) {
  if (!mapped_path || !mapped_path[0]) return -1;
  int found = -1;
  otab_lock();
  for (int i = 0; i < OTAB_MAX; i++) {
    if (g_otab[i].fd >= 0 && !g_otab[i].delete_on_close &&
        strcmp(g_otab[i].path, mapped_path) == 0) {
      found = g_otab[i].fd;
      break;
    }
  }
  mutexUnlock(&g_otab_lock);
  return found;
}

static int otab_mark_delete(const char *mapped_path) {
  if (!mapped_path || !mapped_path[0]) return 0;
  int marked = 0;
  otab_lock();
  for (int i = 0; i < OTAB_MAX; i++) {
    if (g_otab[i].fd >= 0 && strcmp(g_otab[i].path, mapped_path) == 0) {
      g_otab[i].delete_on_close = 1;
      marked = 1;
    }
  }
  mutexUnlock(&g_otab_lock);
  return marked;
}

static int otab_remove_on_close(int fd, char *out_del_path, size_t out_sz) {
  int need_del = 0;
  if (out_del_path && out_sz > 0) out_del_path[0] = '\0';
  if (fd < 0) return 0;
  otab_lock();
  for (int i = 0; i < OTAB_MAX; i++) {
    if (g_otab[i].fd == fd) {
      if (g_otab[i].delete_on_close && out_del_path && out_sz > 0) {
        snprintf(out_del_path, out_sz, "%s", g_otab[i].path);
        need_del = 1;
      }
      g_otab[i].fd = -1;
      g_otab[i].delete_on_close = 0;
      g_otab[i].path[0] = '\0';
      break;
    }
  }
  mutexUnlock(&g_otab_lock);
  return need_del;
}

int libc_is_write_fd(int fd)  { return (fd >= 0 && fd < WFD_MAX && g_write_fd[fd]) ? 1 : 0; }
int libc_is_savedb_fd(int fd) { return (fd >= 0 && fd < WFD_MAX && g_savedb_fd[fd]) ? 1 : 0; }

/* ---- 2 MB (512 x 4 KB) LRU page cache for read-only .bin files ---- */
#define BPC_PAGES     512
#define BPC_PAGE_SIZE 4096
typedef struct {
  int      fd;
  long     page_off;
  long     valid_len;
  uint64_t last_use;
} BinPageSlot;

static BinPageSlot g_bpc_slots[BPC_PAGES];
static uint8_t    *g_bpc_slab = NULL;
static Mutex       g_bpc_lock;
static int         g_bpc_init = 0;
static uint64_t    g_bpc_clock = 0;

static void bpc_ensure_init(void) {
  if (!g_bpc_init) {
    mutexInit(&g_bpc_lock);
    for (int i = 0; i < BPC_PAGES; i++) g_bpc_slots[i].fd = -1;
    g_bpc_slab = (uint8_t *)malloc((size_t)BPC_PAGES * BPC_PAGE_SIZE);
    g_bpc_init = 1;
  }
}

static void bpc_invalidate_fd(int fd) {
  if (!g_bpc_init || fd < 0) return;
  mutexLock(&g_bpc_lock);
  for (int i = 0; i < BPC_PAGES; i++) {
    if (g_bpc_slots[i].fd == fd) g_bpc_slots[i].fd = -1;
  }
  mutexUnlock(&g_bpc_lock);
}

static long bpc_pread_fd(int fd, void *buf, size_t n, long off) {
  if (fd < 0 || fd >= WFD_MAX || !g_ro_bin_fd[fd]) return -2;
  if (off < 0 || n == 0 || n > BPC_PAGE_SIZE) return -2;
  long in_page = off & (BPC_PAGE_SIZE - 1);
  if (in_page + (long)n > BPC_PAGE_SIZE) return -2;

  bpc_ensure_init();
  if (!g_bpc_slab) return -2;

  long page_off = off & ~(long)(BPC_PAGE_SIZE - 1);
  mutexLock(&g_bpc_lock);
  int hit = -1;
  int empty = -1;
  int lru = 0;
  for (int i = 0; i < BPC_PAGES; i++) {
    if (g_bpc_slots[i].fd == fd && g_bpc_slots[i].page_off == page_off) {
      hit = i;
      break;
    }
    if (g_bpc_slots[i].fd < 0 && empty < 0) empty = i;
    if (g_bpc_slots[i].last_use < g_bpc_slots[lru].last_use) lru = i;
  }

  if (hit >= 0) {
    g_bpc_slots[hit].last_use = ++g_bpc_clock;
    long avail = g_bpc_slots[hit].valid_len - in_page;
    long copy_n = (avail <= 0) ? 0 : (((long)n < avail) ? (long)n : avail);
    if (copy_n > 0) {
      memcpy(buf, g_bpc_slab + (size_t)hit * BPC_PAGE_SIZE + (size_t)in_page, (size_t)copy_n);
    }
    mutexUnlock(&g_bpc_lock);
    return copy_n;
  }

  /* Miss: read full 4 KB page from fd */
  int slot = (empty >= 0) ? empty : lru;
  uint8_t *dst = g_bpc_slab + (size_t)slot * BPC_PAGE_SIZE;
  long cur = lseek(fd, 0, SEEK_CUR);
  if (cur < 0 || lseek(fd, page_off, SEEK_SET) < 0) {
    mutexUnlock(&g_bpc_lock);
    return -1;
  }
  long total = 0;
  while (total < BPC_PAGE_SIZE) {
    long r = read(fd, dst + total, (size_t)(BPC_PAGE_SIZE - total));
    if (r <= 0) break;
    total += r;
  }
  lseek(fd, cur, SEEK_SET);

  g_bpc_slots[slot].fd = fd;
  g_bpc_slots[slot].page_off = page_off;
  g_bpc_slots[slot].valid_len = total;
  g_bpc_slots[slot].last_use = ++g_bpc_clock;

  long avail = total - in_page;
  long copy_n = (avail <= 0) ? 0 : (((long)n < avail) ? (long)n : avail);
  if (copy_n > 0) {
    memcpy(buf, dst + (size_t)in_page, (size_t)copy_n);
  }
  mutexUnlock(&g_bpc_lock);
  return copy_n;
}

static void mark_write_fd(int fd) {
  g_sd_dirty = 1;
  if (fd >= 0 && fd < WFD_MAX) g_write_fd[fd] = 1;
}
static void commit_write_fd(int fd) {
  if (fd >= 0 && fd < WFD_MAX && g_write_fd[fd]) {
    g_write_fd[fd] = 0;
    g_sd_dirty = 0;
    fsdevCommitDevice("sdmc");
  }
}
void nx_sd_flush(void) {
  debug_log_flush();
  if (g_sd_dirty) {
    g_sd_dirty = 0;
    fsdevCommitDevice("sdmc");
  }
}

/* ---- Read-ahead cache for large .pak / .bin reads ---- */
#define RA_SLOTS 64
#define RA_WIN   (256u * 1024u)
typedef struct {
  int      fd;
  long     pos;
  long     size;
  long     base;
  long     len;
  uint64_t last_use;
  uint8_t *buf;
} RaCache;

static RaCache  g_ra[RA_SLOTS];
static Mutex    g_ra_lock;
static int      g_ra_init = 0;
static uint64_t g_ra_clock = 0;

static void ra_ensure_lock(void) {
  if (!g_ra_init) {
    mutexInit(&g_ra_lock);
    for (int i = 0; i < RA_SLOTS; i++) g_ra[i].fd = -1;
    g_ra_init = 1;
  }
}

static RaCache *ra_find_locked(int fd) {
  if (fd < 0) return NULL;
  for (int i = 0; i < RA_SLOTS; i++) if (g_ra[i].fd == fd) return &g_ra[i];
  return NULL;
}

static void ra_attach(int fd, long size) {
  if (fd < 0 || size < 16384) return;
  ra_ensure_lock();
  mutexLock(&g_ra_lock);
  RaCache *slot = ra_find_locked(fd);
  if (!slot) {
    for (int i = 0; i < RA_SLOTS; i++) if (g_ra[i].fd < 0) { slot = &g_ra[i]; break; }
    if (!slot) {
      slot = &g_ra[0];
      for (int i = 1; i < RA_SLOTS; i++) if (g_ra[i].last_use < slot->last_use) slot = &g_ra[i];
      if (slot->fd >= 0) lseek(slot->fd, slot->pos, SEEK_SET);
    }
  }
  if (!slot->buf) slot->buf = malloc(RA_WIN);
  if (slot->buf) {
    slot->fd = fd; slot->pos = 0; slot->size = size;
    slot->base = 0; slot->len = 0; slot->last_use = ++g_ra_clock;
  }
  mutexUnlock(&g_ra_lock);
}

static void ra_detach(int fd) {
  if (fd < 0 || !g_ra_init) return;
  mutexLock(&g_ra_lock);
  RaCache *c = ra_find_locked(fd);
  if (c) c->fd = -1;
  mutexUnlock(&g_ra_lock);
}

static int ra_fill_locked(RaCache *c, int fd, long off) {
  if (off < 0 || off >= c->size) return 0;
  long fill_base = (c->size <= (long)RA_WIN) ? 0 : (off & ~4095L);
  long rem = c->size - fill_base;
  long want = rem < (long)RA_WIN ? rem : (long)RA_WIN;
  if (lseek(fd, fill_base, SEEK_SET) < 0) return -1;
  long r = 0;
  while (r < want) {
    long k = read(fd, c->buf + r, (size_t)(want - r));
    if (k <= 0) break;
    r += k;
  }
  if (r <= 0) return 0;
  c->base = fill_base; c->len = r;
  return 1;
}

static long ra_read_fd(int fd, void *buf, size_t count) {
  if (!g_ra_init) return -2;
  mutexLock(&g_ra_lock);
  RaCache *c = ra_find_locked(fd);
  if (!c) { mutexUnlock(&g_ra_lock); return -2; }
  c->last_use = ++g_ra_clock;
  size_t done = 0;
  while (done < count && c->pos < c->size) {
    if (c->len == 0 || c->pos < c->base || c->pos >= c->base + c->len) {
      if (ra_fill_locked(c, fd, c->pos) <= 0) break;
    }
    long avail = (c->base + c->len) - c->pos;
    if (avail <= 0) break;
    size_t n = (count - done < (size_t)avail) ? count - done : (size_t)avail;
    memcpy((char *)buf + done, c->buf + (c->pos - c->base), n);
    c->pos += (long)n;
    done += n;
  }
  mutexUnlock(&g_ra_lock);
  return (long)done;
}

static long ra_pread_fd(int fd, void *buf, size_t count, long off) {
  if (!g_ra_init) return -2;
  mutexLock(&g_ra_lock);
  RaCache *c = ra_find_locked(fd);
  if (!c) { mutexUnlock(&g_ra_lock); return -2; }
  if (off < 0) { mutexUnlock(&g_ra_lock); errno = EINVAL; return -1; }
  c->last_use = ++g_ra_clock;
  long cur = off;
  size_t done = 0;
  while (done < count && cur < c->size) {
    if (c->len == 0 || cur < c->base || cur >= c->base + c->len) {
      if (ra_fill_locked(c, fd, cur) <= 0) break;
    }
    long avail = (c->base + c->len) - cur;
    if (avail <= 0) break;
    size_t n = (count - done < (size_t)avail) ? count - done : (size_t)avail;
    memcpy((char *)buf + done, c->buf + (cur - c->base), n);
    cur += (long)n;
    done += n;
  }
  mutexUnlock(&g_ra_lock);
  return (long)done;
}

/* ---- Path helpers & mkdir -p ---- */
static void mkdir_parents(const char *filepath) {
  char tmp[ANDROID_PATH_MAX];
  snprintf(tmp, sizeof(tmp), "%s", filepath);
  char *last = strrchr(tmp, '/');
  if (!last || last == tmp) return;
  *last = '\0';
  const char *colon = strchr(tmp, ':');
  size_t start = colon ? (size_t)(colon - tmp + 2) : 1;
  for (size_t i = start; tmp[i]; i++) {
    if (tmp[i] == '/') {
      tmp[i] = '\0';
      mkdir(tmp, 0777);
      tmp[i] = '/';
    }
  }
  mkdir(tmp, 0777);
}

static int read_fallback_path(const char *orig, const char *mapped, char *alt, size_t cap) {
  if (!mapped) return 0;
  struct stat st;
  if (stat(mapped, &st) == 0) return 0;
  /* Fallback to assets/<orig> for relative paths like settings/..., ui/..., jx50ai/... */
  if (orig && orig[0] != '/') {
    snprintf(alt, cap, "%s/assets/%s", vk_game_root(), orig);
    if (stat(alt, &st) == 0) return 1;
  }
  /* Also if mapped into saves/jx50ai/..., check assets/jx50ai/... */
  const char *jx = strstr(mapped, "/saves/jx50ai/");
  if (jx) {
    snprintf(alt, cap, "%s/assets/jx50ai/%s", vk_game_root(), jx + strlen("/saves/jx50ai/"));
    if (stat(alt, &st) == 0) return 1;
  }
  return 0;
}

/* ---- Fake __sF & stdio ---- */
static int is_fake_file(const void *f) {
  const uint8_t *p = (const uint8_t *)f;
  const uint8_t *b = (const uint8_t *)fake_sF;
  return p >= b && p < b + sizeof(fake_sF);
}

/* ---- In-RAM FILE* cache for server_data.pak / maps.pak (eliminates SD seek amplification) ---- */
#define RAMPAK_MAX 8
#define RAMF_MAX   32
typedef struct {
  char     path[ANDROID_PATH_MAX];
  uint8_t *data;
  size_t   size;
} RamPakBuf;
typedef struct {
  uint8_t *data;
  size_t   size;
  size_t   pos;
  int      eof;
  int      in_use;
} RamFile;
static RamPakBuf g_rampak[RAMPAK_MAX];
static int       g_rampak_n = 0;
static RamFile   g_ramf[RAMF_MAX];
static Mutex     g_ramf_lock;
static int       g_ramf_init = 0;

static void ramf_lock(void) {
  if (!g_ramf_init) { mutexInit(&g_ramf_lock); g_ramf_init = 1; }
  mutexLock(&g_ramf_lock);
}

static int is_ram_file(const void *f) {
  const uint8_t *p = (const uint8_t *)f;
  const uint8_t *b = (const uint8_t *)g_ramf;
  return p >= b && p < (const uint8_t *)(g_ramf + RAMF_MAX);
}

static int str_ends_with(const char *s, const char *sfx) {
  if (!s || !sfx) return 0;
  size_t sl = strlen(s), xl = strlen(sfx);
  return (sl >= xl && strcmp(s + sl - xl, sfx) == 0);
}

static int should_rampak(const char *mapped) {
  return str_ends_with(mapped, "/server_data.pak") ||
         str_ends_with(mapped, "/maps.pak") ||
         str_ends_with(mapped, "/maps01.pak");
}

static FILE *rampak_open(const char *mapped) {
  if (!mapped || !mapped[0]) return NULL;
  uint8_t *found_data = NULL;
  size_t   found_size = 0;

  ramf_lock();
  for (int i = 0; i < g_rampak_n; i++) {
    if (strcmp(g_rampak[i].path, mapped) == 0) {
      found_data = g_rampak[i].data;
      found_size = g_rampak[i].size;
      break;
    }
  }
  mutexUnlock(&g_ramf_lock);

  if (!found_data) {
    uint64_t t0 = vk_log_uptime_ms();
    int fd = open(mapped, O_RDONLY);
    if (fd < 0) return NULL;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size <= 0 || (uint64_t)st.st_size > 80u * 1024u * 1024u) {
      close(fd);
      return NULL;
    }
    size_t sz = (size_t)st.st_size;
    uint8_t *buf = (uint8_t *)malloc(sz);
    if (!buf) {
      close(fd);
      return NULL;
    }
    size_t off = 0;
    while (off < sz) {
      size_t chunk = sz - off;
      if (chunk > 1024u * 1024u) chunk = 1024u * 1024u;
      ssize_t r = read(fd, buf + off, chunk);
      if (r <= 0) break;
      off += (size_t)r;
    }
    close(fd);
    if (off != sz) {
      free(buf);
      return NULL;
    }
    uint64_t t1 = vk_log_uptime_ms();
    LOGI("io", "RAM-cached %s (%zu KB) in %llu ms",
         mapped, sz / 1024u, (unsigned long long)(t1 - t0));

    ramf_lock();
    for (int i = 0; i < g_rampak_n; i++) {
      if (strcmp(g_rampak[i].path, mapped) == 0) {
        found_data = g_rampak[i].data;
        found_size = g_rampak[i].size;
        break;
      }
    }
    if (found_data) {
      mutexUnlock(&g_ramf_lock);
      free(buf);
    } else if (g_rampak_n < RAMPAK_MAX) {
      snprintf(g_rampak[g_rampak_n].path, sizeof(g_rampak[g_rampak_n].path), "%s", mapped);
      g_rampak[g_rampak_n].data = buf;
      g_rampak[g_rampak_n].size = sz;
      g_rampak_n++;
      found_data = buf;
      found_size = sz;
      mutexUnlock(&g_ramf_lock);
    } else {
      mutexUnlock(&g_ramf_lock);
      free(buf);
      return NULL;
    }
  }

  ramf_lock();
  FILE *res = NULL;
  for (int i = 0; i < RAMF_MAX; i++) {
    if (!g_ramf[i].in_use) {
      g_ramf[i].data   = found_data;
      g_ramf[i].size   = found_size;
      g_ramf[i].pos    = 0;
      g_ramf[i].eof    = 0;
      g_ramf[i].in_use = 1;
      res = (FILE *)&g_ramf[i];
      break;
    }
  }
  mutexUnlock(&g_ramf_lock);
  return res;
}

static const char *virtual_proc_file(const char *path, char *out, size_t cap) {
  if (!path || !out || cap == 0) return NULL;
  if (!strcmp(path, "/proc/self/maps") || !strcmp(path, "/proc/self/smaps")) {
    char mbuf[4096];
    int n = so_dump_maps(mbuf, sizeof(mbuf));
    if (n < 0) n = 0;
    snprintf(out, cap, "%s/saves/.proc_maps", vk_game_root());
    int wfd = open(out, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (wfd >= 0) {
      ssize_t w = write(wfd, mbuf, (size_t)n);
      (void)w;
      close(wfd);
    }
    return out;
  }
  const char *fname = NULL;
  const char *content = NULL;
  size_t len = 0;
  int force_refresh = 0;
  if (!strcmp(path, "/proc/self/cmdline")) {
    fname = ".proc_cmdline";
    content = g_vk_sys.package;
    len = strlen(g_vk_sys.package) + 1;
    force_refresh = 1;
  } else if (!strcmp(path, "/proc/meminfo")) {
    fname = ".proc_meminfo";
    content = "MemTotal:        4194304 kB\nMemFree:         2097152 kB\nMemAvailable:    2097152 kB\n";
    len = strlen(content);
  } else if (!strcmp(path, "/proc/version")) {
    fname = ".proc_version";
    content = "Linux version 5.10.0-switch (aarch64)\n";
    len = strlen(content);
  } else {
    return NULL;
  }
  snprintf(out, cap, "%s/saves/%s", vk_game_root(), fname);
  struct stat st;
  if (force_refresh || stat(out, &st) != 0) {
    int wfd = open(out, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (wfd >= 0) {
      ssize_t w = write(wfd, content, len);
      (void)w;
      close(wfd);
    }
  }
  return out;
}

static FILE *ramfile_open_const(const uint8_t *data, size_t size) {
  if (!data || size == 0) return NULL;
  ramf_lock();
  FILE *res = NULL;
  for (int i = 0; i < RAMF_MAX; i++) {
    if (!g_ramf[i].in_use) {
      g_ramf[i].data   = (uint8_t *)data;
      g_ramf[i].size   = size;
      g_ramf[i].pos    = 0;
      g_ramf[i].eof    = 0;
      g_ramf[i].in_use = 1;
      res = (FILE *)&g_ramf[i];
      break;
    }
  }
  mutexUnlock(&g_ramf_lock);
  return res;
}

FILE *fopen_fake(const char *path, const char *mode) {
  int writing = mode && (strpbrk(mode, "wa+") != NULL);
  if (!writing && path) {
    size_t vlen = 0;
    const uint8_t *vdata = android_virtual_transparent_png(path, &vlen);
    if (vdata) {
      FILE *vf = ramfile_open_const(vdata, vlen);
      if (vf) return vf;
    }
  }
  char pbuf[ANDROID_PATH_MAX];
  if (!writing && virtual_proc_file(path, pbuf, sizeof(pbuf))) {
    return fopen(pbuf, mode ? mode : "r");
  }
  char rbuf[ANDROID_PATH_MAX];
  const char *mapped = android_path(path, rbuf, sizeof(rbuf));
  if (!mapped) { errno = ENOENT; return NULL; }
  if (!writing && android_fast_missing_read(mapped)) { errno = ENOENT; return NULL; }
  if (writing) android_note_server_dir_write(mapped);

  if (!writing && should_rampak(mapped)) {
    FILE *rf = rampak_open(mapped);
    if (rf) return rf;
  }

  FILE *f = fopen(mapped, mode);
  if (!f && writing) {
    mkdir_parents(mapped);
    f = fopen(mapped, mode);
  }
  if (!f && !writing) {
    char alt[ANDROID_PATH_MAX];
    if (read_fallback_path(path, mapped, alt, sizeof(alt))) {
      f = fopen(alt, mode);
      if (f && g_vk_cfg.trace_io) LOGI("io", "fopen fallback %s -> %s", path, alt);
    }
  }
  if (g_vk_cfg.trace_io) {
    static volatile int fopen_log_cnt = 0;
    static volatile int status_log_cnt = 0;
    int is_proc_status = (path && !strcmp(path, "/proc/self/status"));
    if (!is_proc_status || __atomic_fetch_add(&status_log_cnt, 1, __ATOMIC_RELAXED) < 2) {
      if (!f || writing || __atomic_fetch_add(&fopen_log_cnt, 1, __ATOMIC_RELAXED) < 40) {
        LOGI("io", "fopen(%s -> %s, %s) -> %p", path ? path : "null", mapped, mode ? mode : "", (void *)f);
      }
    }
  }
  if (!f) return NULL;
  if (writing) {
    mark_write_fd(fileno(f));
    size_t wbuf = (strstr(mapped, ".bin") || strstr(mapped, ".pak") || strstr(mapped, ".mp3"))
                    ? (512u * 1024u) : (64u * 1024u);
    setvbuf(f, NULL, _IOFBF, wbuf);
  } else if (strstr(mapped, ".pak") || strstr(mapped, ".bin")) {
    setvbuf(f, NULL, _IOFBF, 16 * 1024);
  }
  return f;
}

FILE *freopen_fake(const char *path, const char *mode, FILE *f) {
  if (!f || is_fake_file(f)) return fopen_fake(path, mode);
  char rbuf[ANDROID_PATH_MAX];
  const char *mapped = path ? android_path(path, rbuf, sizeof(rbuf)) : NULL;
  return freopen(mapped ? mapped : path, mode, f);
}

int fclose_fake(FILE *f) {
  if (!f) return 0;
  if (is_fake_file(f)) return 0;
  if (is_ram_file(f)) {
    ramf_lock();
    ((RamFile *)f)->in_use = 0;
    mutexUnlock(&g_ramf_lock);
    return 0;
  }
  int fd = fileno(f);
  int r = fclose(f);
  commit_write_fd(fd);
  return r;
}

size_t fread_fake(void *ptr, size_t size, size_t n, FILE *f) {
  if (!f || is_fake_file(f)) return 0;
  if (is_ram_file(f)) {
    RamFile *rf = (RamFile *)f;
    if (!ptr || size == 0 || n == 0) return 0;
    size_t avail = (rf->pos < rf->size) ? (rf->size - rf->pos) : 0;
    size_t max_items = avail / size;
    size_t got_items = (n < max_items) ? n : max_items;
    size_t bytes = got_items * size;
    if (bytes > 0) {
      memcpy(ptr, rf->data + rf->pos, bytes);
      rf->pos += bytes;
    }
    if (got_items < n) rf->eof = 1;
    return got_items;
  }
  return fread(ptr, size, n, f);
}
size_t fwrite_fake(const void *ptr, size_t size, size_t n, FILE *f) {
  if (!f || is_ram_file(f)) return 0;
  if (is_fake_file(f)) return n;
  return fwrite(ptr, size, n, f);
}
int fprintf_fake(FILE *f, const char *fmt, ...) {
  if (!f || is_fake_file(f)) return 0;
  if (is_ram_file(f)) return -1;
  va_list va; va_start(va, fmt); int r = vfprintf(f, fmt, va); va_end(va); return r;
}
int vfprintf_fake(FILE *f, const char *fmt, va_list va) {
  if (!f || is_fake_file(f)) return 0;
  if (is_ram_file(f)) return -1;
  return vfprintf(f, fmt, va);
}
int fputc_fake(int c, FILE *f) {
  if (!f || is_ram_file(f)) return -1;
  return is_fake_file(f) ? c : fputc(c, f);
}
int fputs_fake(const char *s, FILE *f) {
  if (!f || is_ram_file(f)) return -1;
  return is_fake_file(f) ? 0 : fputs(s, f);
}
int fgetc_fake(FILE *f) {
  if (!f || is_fake_file(f)) return -1;
  if (is_ram_file(f)) {
    RamFile *rf = (RamFile *)f;
    if (rf->pos >= rf->size) { rf->eof = 1; return -1; }
    return (int)rf->data[rf->pos++];
  }
  return fgetc(f);
}
char *fgets_fake(char *s, int n, FILE *f) {
  if (!f || is_fake_file(f)) return NULL;
  if (is_ram_file(f)) {
    RamFile *rf = (RamFile *)f;
    if (!s || n <= 0) return NULL;
    if (n == 1) { s[0] = '\0'; return s; }
    if (rf->pos >= rf->size) { rf->eof = 1; return NULL; }
    int out = 0;
    while (out < n - 1 && rf->pos < rf->size) {
      uint8_t c = rf->data[rf->pos++];
      s[out++] = (char)c;
      if (c == '\n') break;
    }
    s[out] = '\0';
    return s;
  }
  return fgets(s, n, f);
}
int getc_fake(FILE *f) { return fgetc_fake(f); }
int ungetc_fake(int c, FILE *f) {
  if (!f || is_fake_file(f)) return -1;
  if (is_ram_file(f)) {
    RamFile *rf = (RamFile *)f;
    if (c == -1 || rf->pos == 0) return -1;
    rf->pos--;
    rf->eof = 0;
    return (unsigned char)c;
  }
  return ungetc(c, f);
}
int fflush_fake(FILE *f) { return (!f || is_fake_file(f) || is_ram_file(f)) ? 0 : fflush(f); }
int feof_fake(FILE *f) {
  if (!f || is_fake_file(f)) return 1;
  if (is_ram_file(f)) return ((RamFile *)f)->eof;
  return feof(f);
}
int ferror_fake(FILE *f) { return (!f || is_fake_file(f) || is_ram_file(f)) ? 0 : ferror(f); }
int fileno_fake(FILE *f) {
  if (!f || is_ram_file(f)) return -1;
  if (is_fake_file(f)) return (int)(((const uint8_t *)f - &fake_sF[0][0]) / 0x100);
  return fileno(f);
}
int fseek_fake(FILE *f, long off, int whence) {
  if (!f || is_fake_file(f)) return -1;
  if (is_ram_file(f)) {
    RamFile *rf = (RamFile *)f;
    int64_t np = -1;
    if (whence == SEEK_SET)      np = (int64_t)off;
    else if (whence == SEEK_CUR) np = (int64_t)rf->pos + (int64_t)off;
    else if (whence == SEEK_END) np = (int64_t)rf->size + (int64_t)off;
    if (np < 0) return -1;
    rf->pos = (size_t)np;
    rf->eof = 0;
    return 0;
  }
  return fseek(f, off, whence);
}
long ftell_fake(FILE *f) {
  if (!f || is_fake_file(f)) return -1;
  if (is_ram_file(f)) return (long)((RamFile *)f)->pos;
  return ftell(f);
}
char *tmpnam_fake(char *s) {
  static int seq = 0;
  static char buf[ANDROID_PATH_MAX];
  char *out = s ? s : buf;
  snprintf(out, ANDROID_PATH_MAX, "%s/saves/.tmp_%d", vk_game_root(), ++seq);
  return out;
}

/* ---- POSIX fd I/O ---- */
#define LINUX_O_CREAT  0100
#define LINUX_O_EXCL   0200
#define LINUX_O_TRUNC  01000
#define LINUX_O_APPEND 02000
#define VK_URANDOM_FD  0x7001
#define VK_DIR_FD      0x7002

int libc_is_dir_fd(int fd) { return fd == VK_DIR_FD; }

static int convert_open_flags(int flags) {
  int out = flags & 3;
  if (flags & LINUX_O_CREAT)  out |= O_CREAT;
  if (flags & LINUX_O_EXCL)   out |= O_EXCL;
  if (flags & LINUX_O_TRUNC)  out |= O_TRUNC;
  if (flags & LINUX_O_APPEND) out |= O_APPEND;
  return out;
}

int open_fake(const char *path, int flags, ...) {
  int mode = 0666;
  if (flags & LINUX_O_CREAT) { va_list va; va_start(va, flags); mode = va_arg(va, int); va_end(va); }

  if (path && (!strcmp(path, "/dev/urandom") || !strcmp(path, "/dev/random"))) {
    return VK_URANDOM_FD;
  }

  if ((flags & 3) == 0 && !(flags & LINUX_O_CREAT)) {
    char pbuf[ANDROID_PATH_MAX];
    if (virtual_proc_file(path, pbuf, sizeof(pbuf))) {
      return open(pbuf, O_RDONLY);
    }
  }

  char rbuf[ANDROID_PATH_MAX];
  const char *mapped = android_path(path, rbuf, sizeof(rbuf));
  if (!mapped) { errno = ENOENT; return -1; }

  int cvt = convert_open_flags(flags);
  int writing = (flags & 3) != 0 || (flags & LINUX_O_CREAT);
  if (!writing && android_fast_missing_read(mapped)) { errno = ENOENT; return -1; }
  if (writing) android_note_server_dir_write(mapped);
  const char *used_path = mapped;
  int fd = open(mapped, cvt, mode);
  if (fd < 0 && writing) {
    mkdir_parents(mapped);
    fd = open(mapped, cvt, mode);
  }
  char alt[ANDROID_PATH_MAX];
  if (fd < 0 && !writing) {
    struct stat dst;
    if (stat(mapped, &dst) == 0 && S_ISDIR(dst.st_mode)) {
      if (g_vk_cfg.trace_io) LOGI("io", "open(dir %s -> %s) -> VK_DIR_FD", path ? path : "null", mapped);
      return VK_DIR_FD;
    }
    if (read_fallback_path(path, mapped, alt, sizeof(alt))) {
      fd = open(alt, cvt, mode);
      if (fd >= 0) used_path = alt;
    }
  }
  int is_savedb = (path && (strstr(path, "fmod_dsp_cache") != NULL || strstr(path, "offline_save") != NULL));
  if (fd >= 0 && fd < WFD_MAX) {
    g_fd_ino[fd] = path_ino(used_path);
    g_savedb_fd[fd] = is_savedb ? 1 : 0;
  }
  if (is_savedb) {
    static volatile int sdb_open_cnt = 0;
    if (__atomic_fetch_add(&sdb_open_cnt, 1, __ATOMIC_RELAXED) < 40) {
      LOGI("savedb", "open(%s -> %s, 0x%x) -> fd=%d errno=%d",
           path, used_path, flags, fd, fd < 0 ? errno : 0);
    }
  }
  int is_db = (path && strstr(path, "gl_shader_cache") != NULL);
  if (is_db) {
    if (fd >= 0) { g_diag_db_fd = fd; g_diag_db_pread_cnt = 0; }
    if (g_vk_cfg.trace_io) {
      LOGI("io", "open_db(%s -> %s, 0x%x) -> fd=%d ino=0x%llx",
           path, used_path, flags, fd,
           (unsigned long long)((fd >= 0 && fd < WFD_MAX) ? g_fd_ino[fd] : 0ULL));
    }
  } else if (g_vk_cfg.trace_io && (fd < 0 || writing)) {
    LOGI("io", "open(%s -> %s, 0x%x) -> %d", path ? path : "null", used_path, flags, fd);
  }
  if (fd >= 0) {
    if (fd < WFD_MAX) g_ro_bin_fd[fd] = (!writing && strstr(used_path, ".bin") != NULL) ? 1 : 0;
    if (writing) {
      mark_write_fd(fd);
      otab_add(fd, used_path);
    }
    else {
      struct stat st;
      if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size >= 16384 &&
          strstr(used_path, ".pak")) {
        ra_attach(fd, (long)st.st_size);
      }
    }
  }
  return fd;
}

long read_fake(int fd, void *buf, size_t count) {
  if (fd == VK_URANDOM_FD) {
    if (buf && count) randomGet(buf, count);
    return (long)count;
  }
  if (vk_loopback_is_fd(fd)) return vk_net_recv(fd, buf, count, 0);
  long rr = ra_read_fd(fd, buf, count);
  if (rr != -2) return rr;
  size_t total = 0;
  while (total < count) {
    long r = read(fd, (char *)buf + total, count - total);
    if (r < 0) { if (total) break; return -1; }
    if (r == 0) break;
    total += (size_t)r;
  }
  if (libc_is_savedb_fd(fd)) {
    static volatile int sdb_rd_cnt = 0;
    if (__atomic_fetch_add(&sdb_rd_cnt, 1, __ATOMIC_RELAXED) < 10) {
      LOGI("savedb", "read(fd=%d, n=%zu) -> %zu", fd, count, total);
    }
  }
  return (long)total;
}

long write_fake(int fd, const void *buf, size_t count) {
  if (vk_loopback_is_fd(fd)) return vk_net_send(fd, buf, count, 0);
  long r = write(fd, buf, count);
  if (libc_is_savedb_fd(fd)) {
    static volatile int sdb_wr_cnt = 0;
    if (__atomic_fetch_add(&sdb_wr_cnt, 1, __ATOMIC_RELAXED) < 10) {
      LOGI("savedb", "write(fd=%d, n=%zu) -> %ld", fd, count, r);
    }
  }
  return r;
}

int close_fake(int fd) {
  if (fd == VK_URANDOM_FD || fd == VK_DIR_FD) return 0;
  if (vk_loopback_is_fd(fd)) return vk_net_close(fd);
  if (fd == g_diag_db_fd) {
    if (g_vk_cfg.trace_io) LOGI("io", "close_db(fd=%d)", fd);
    g_diag_db_fd = -1;
  }
  if (fd >= 0 && fd < WFD_MAX) {
    if (g_savedb_fd[fd]) {
      static volatile int sdb_cls_cnt = 0;
      if (__atomic_fetch_add(&sdb_cls_cnt, 1, __ATOMIC_RELAXED) < 30) {
        LOGI("savedb", "close(fd=%d)", fd);
      }
      g_savedb_fd[fd] = 0;
    }
    g_fd_ino[fd] = 0;
    g_ro_bin_fd[fd] = 0;
  }
  char del_path[ANDROID_PATH_MAX];
  int need_del = otab_remove_on_close(fd, del_path, sizeof(del_path));
  bpc_invalidate_fd(fd);
  ra_detach(fd);
  int r = close(fd);
  commit_write_fd(fd);
  if (need_del) {
    int ur = unlink(del_path);
    fsdevCommitDevice("sdmc");
    if (strstr(del_path, "fmod_dsp_cache") || strstr(del_path, "offline_save")) {
      LOGI("savedb", "deferred-unlink(%s) -> %d errno=%d", del_path, ur, ur < 0 ? errno : 0);
    }
  }
  return r;
}

long pread_impl(int fd, void *buf, size_t n, long off) {
  if (fd == VK_URANDOM_FD) {
    if (buf && n) randomGet(buf, n);
    return (long)n;
  }
  long rr = ra_pread_fd(fd, buf, n, off);
  if (rr != -2) return rr;
  long br = bpc_pread_fd(fd, buf, n, off);
  if (br != -2) return br;
  pio_lock();
  long cur = lseek(fd, 0, SEEK_CUR);
  if (cur < 0 || lseek(fd, off, SEEK_SET) < 0) {
    mutexUnlock(&g_pio_lock);
    if (fd == g_diag_db_fd) LOGW("io", "pread_db(fd=%d, n=%zu, off=%ld) lseek FAIL cur=%ld errno=%d", fd, n, off, cur, errno);
    return -1;
  }
  size_t total = 0;
  while (total < n) {
    long r = read(fd, (char *)buf + total, n - total);
    if (r <= 0) break;
    total += (size_t)r;
  }
  lseek(fd, cur, SEEK_SET);
  mutexUnlock(&g_pio_lock);
  if (libc_is_savedb_fd(fd)) {
    static volatile int sdb_pr_cnt = 0;
    if (__atomic_fetch_add(&sdb_pr_cnt, 1, __ATOMIC_RELAXED) < 10) {
      LOGI("savedb", "pread(fd=%d, n=%zu, off=%ld) -> %zu", fd, n, off, total);
    }
  }
  if (g_vk_cfg.trace_io && fd == g_diag_db_fd && __atomic_fetch_add(&g_diag_db_pread_cnt, 1, __ATOMIC_RELAXED) < 12) {
    LOGI("io", "pread_db(fd=%d, n=%zu, off=%ld) -> %zu", fd, n, off, total);
  }
  return (long)total;
}

long pwrite_impl(int fd, const void *buf, size_t n, long off) {
  bpc_invalidate_fd(fd);
  if (fd >= 0 && fd < WFD_MAX) g_ro_bin_fd[fd] = 0;
  pio_lock();
  long cur = lseek(fd, 0, SEEK_CUR);
  if (cur < 0 || lseek(fd, off, SEEK_SET) < 0) {
    mutexUnlock(&g_pio_lock);
    if (libc_is_savedb_fd(fd) || g_vk_cfg.trace_io) {
      LOGW("savedb", "pwrite(fd=%d, n=%zu, off=%ld) lseek FAIL cur=%ld errno=%d", fd, n, off, cur, errno);
    }
    return -1;
  }
  size_t total = 0;
  int err = 0;
  while (total < n) {
    long w = write(fd, (const char *)buf + total, n - total);
    if (w < 0) { err = errno; break; }
    if (w == 0) break;
    total += (size_t)w;
  }
  lseek(fd, cur, SEEK_SET);
  mutexUnlock(&g_pio_lock);
  if (total == 0 && err != 0) {
    errno = err;
    if (libc_is_savedb_fd(fd) || g_vk_cfg.trace_io) {
      LOGW("savedb", "pwrite(fd=%d, n=%zu, off=%ld) FAIL errno=%d", fd, n, off, err);
    }
    return -1;
  }
  if (libc_is_savedb_fd(fd)) {
    static volatile int sdb_pw_cnt = 0;
    if (__atomic_fetch_add(&sdb_pw_cnt, 1, __ATOMIC_RELAXED) < 16) {
      LOGI("savedb", "pwrite(fd=%d, n=%zu, off=%ld) -> %zu", fd, n, off, total);
    }
  }
  return (long)total;
}

long z_lseek(int fd, long off, int whence) {
  if (g_ra_init) {
    mutexLock(&g_ra_lock);
    RaCache *c = ra_find_locked(fd);
    if (c) {
      long np = (whence == SEEK_SET) ? off : (whence == SEEK_CUR) ? c->pos + off : c->size + off;
      if (np < 0) { mutexUnlock(&g_ra_lock); errno = EINVAL; return -1; }
      c->pos = np;
      c->last_use = ++g_ra_clock;
      mutexUnlock(&g_ra_lock);
      return np;
    }
    mutexUnlock(&g_ra_lock);
  }
  return lseek(fd, off, whence);
}

int rename_fake(const char *oldp, const char *newp) {
  char b1[ANDROID_PATH_MAX], b2[ANDROID_PATH_MAX];
  const char *po = android_path(oldp, b1, sizeof(b1));
  const char *pn = android_path(newp, b2, sizeof(b2));
  if (!po || !pn) { errno = ENOENT; return -1; }
  int is_sdb = ((oldp && (strstr(oldp, "fmod_dsp_cache") || strstr(oldp, "offline_save"))) ||
                (newp && (strstr(newp, "fmod_dsp_cache") || strstr(newp, "offline_save"))));
  int rc = -1;
  if (rename(po, pn) == 0) {
    fsdevCommitDevice("sdmc");
    rc = 0;
  } else {
    struct stat st;
    if (stat(pn, &st) == 0) {
      remove(pn);
      if (rename(po, pn) == 0) { fsdevCommitDevice("sdmc"); rc = 0; }
    }
  }
  if (is_sdb) LOGI("savedb", "rename(%s -> %s) -> %d errno=%d", po, pn, rc, rc < 0 ? errno : 0);
  return rc;
}

int remove_fake(const char *path) {
  char b[ANDROID_PATH_MAX];
  const char *p = android_path(path, b, sizeof(b));
  if (!p) { errno = ENOENT; return -1; }
  if (android_is_virtual_symlink(path, p)) {
    LOGW("fs", "Blocked remove of virtual symlink target: %s -> %s", path ? path : "null", p);
    errno = ENOENT;
    return -1;
  }
  int r = remove(p);
  if (r != 0 && otab_mark_delete(p)) { r = 0; errno = 0; }
  return r;
}

int unlink_fake(const char *path) {
  char b[ANDROID_PATH_MAX];
  const char *p = android_path(path, b, sizeof(b));
  if (!p) { errno = ENOENT; return -1; }
  if (android_is_virtual_symlink(path, p)) {
    LOGW("fs", "Blocked unlink of virtual symlink target: %s -> %s", path ? path : "null", p);
    errno = ENOENT;
    return -1;
  }
  int r = unlink(p);
  int deferred = 0;
  if (r != 0 && otab_mark_delete(p)) { r = 0; errno = 0; deferred = 1; }
  if (path && (strstr(path, "fmod_dsp_cache") || strstr(path, "offline_save"))) {
    static volatile int sdb_unl_cnt = 0;
    if (__atomic_fetch_add(&sdb_unl_cnt, 1, __ATOMIC_RELAXED) < 16) {
      LOGI("savedb", "unlink(%s -> %s) -> %d%s", path, p, r, deferred ? " (deferred)" : "");
    }
  } else if (g_vk_cfg.trace_io) {
    static volatile int unl_cnt = 0;
    if (__atomic_fetch_add(&unl_cnt, 1, __ATOMIC_RELAXED) < 16) {
      LOGI("io", "unlink(%s -> %s) -> %d", path ? path : "null", p, r);
    }
  }
  return r;
}

int mkdir_fake(const char *path, unsigned mode) {
  (void)mode;
  char b[ANDROID_PATH_MAX];
  const char *p = android_path(path, b, sizeof(b));
  if (!p) { errno = EACCES; return -1; }
  char tmp[ANDROID_PATH_MAX];
  snprintf(tmp, sizeof(tmp), "%s/.", p);
  mkdir_parents(tmp);
  int r = mkdir(p, 0777);
  if (r != 0 && errno == EEXIST) r = 0;
  return r;
}

int rmdir_fake(const char *path) {
  char b[ANDROID_PATH_MAX];
  const char *p = android_path(path, b, sizeof(b));
  if (!p) { errno = ENOENT; return -1; }
  return rmdir(p);
}

int access_impl(const char *path, int mode) {
  (void)mode;
  char b[ANDROID_PATH_MAX];
  const char *p = android_path(path, b, sizeof(b));
  int rc = -1;
  if (!p || android_fast_missing_read(p)) {
    errno = ENOENT;
  } else {
    struct stat st;
    if (stat(p, &st) == 0) rc = 0;
    else if (otab_find_path(p) >= 0) rc = 0;
    else {
      char alt[ANDROID_PATH_MAX];
      if (read_fallback_path(path, p, alt, sizeof(alt))) rc = 0;
    }
  }
  if (g_vk_cfg.trace_io) {
    static volatile int acc_cnt = 0;
    if (rc != 0 || __atomic_fetch_add(&acc_cnt, 1, __ATOMIC_RELAXED) < 32) {
      LOGI("io", "access(%s -> %s) -> %d", path ? path : "null", p ? p : "null", rc);
    }
  }
  return rc;
}

void *opendir_fake(const char *path) {
  char b[ANDROID_PATH_MAX];
  const char *p = android_path(path, b, sizeof(b));
  if (!p) { errno = ENOENT; return NULL; }
  return opendir(p);
}

struct bionic_dirent {
  uint64_t d_ino; int64_t d_off; uint16_t d_reclen; uint8_t d_type; char d_name[256];
};

void *readdir_fake(void *dirp) {
  static struct bionic_dirent out;
  struct dirent *e = readdir((DIR *)dirp);
  if (!e) return NULL;
  memset(&out, 0, sizeof(out));
  out.d_ino = e->d_ino;
  out.d_reclen = sizeof(out);
  out.d_type = e->d_type;
  snprintf(out.d_name, sizeof(out.d_name), "%s", e->d_name);
  return &out;
}

struct bionic_timespec { int64_t tv_sec; int64_t tv_nsec; };
struct bionic_stat {
  uint64_t st_dev; uint64_t st_ino; uint32_t st_mode; uint32_t st_nlink;
  uint32_t st_uid; uint32_t st_gid; uint64_t st_rdev; uint64_t __pad1;
  int64_t st_size; int32_t st_blksize; int32_t __pad2; int64_t st_blocks;
  struct bionic_timespec st_atim; struct bionic_timespec st_mtim; struct bionic_timespec st_ctim;
  uint32_t __unused4; uint32_t __unused5;
};

static uint64_t path_ino(const char *path) {
  uint64_t h = 1469598103934665603ULL;
  for (const unsigned char *p = (const unsigned char *)(path ? path : ""); *p; p++) {
    h ^= *p; h *= 1099511628211ULL;
  }
  return h ? h : 1ULL;
}

static void convert_stat(const struct stat *in, struct bionic_stat *out, uint64_t fallback_ino) {
  memset(out, 0, sizeof(*out));
  out->st_dev = in->st_dev;
  out->st_ino = in->st_ino ? in->st_ino : fallback_ino;
  out->st_mode = in->st_mode;
  out->st_nlink = in->st_nlink;
  out->st_uid = in->st_uid;
  out->st_gid = in->st_gid;
  out->st_rdev = in->st_rdev;
  out->st_size = in->st_size;
  out->st_blksize = in->st_blksize ? in->st_blksize : 4096;
  out->st_blocks = in->st_blocks;
  out->st_atim.tv_sec = in->st_atime;
  out->st_mtim.tv_sec = in->st_mtime;
  out->st_ctim.tv_sec = in->st_ctime;
}

int stat_fake(const char *path, void *st_out) {
  char b[ANDROID_PATH_MAX];
  const char *p = android_path(path, b, sizeof(b));
  int r = -1;
  if (!p || android_fast_missing_read(p)) {
    errno = ENOENT;
  } else {
    struct stat real;
    uint64_t ino_fb = path_ino(p);
    r = stat(p, &real);
    if (r != 0) {
      int ofd = otab_find_path(p);
      if (ofd >= 0) {
        r = fstat(ofd, &real);
        if (r == 0) {
          if (ofd < WFD_MAX && g_fd_ino[ofd]) ino_fb = g_fd_ino[ofd];
          if (path && (strstr(path, "fmod_dsp_cache") || strstr(path, "offline_save"))) {
            static volatile int sdb_st_cnt = 0;
            if (__atomic_fetch_add(&sdb_st_cnt, 1, __ATOMIC_RELAXED) < 16) {
              LOGI("savedb", "stat-open-fallback(%s, fd=%d) -> size=%lld",
                   path, ofd, (long long)real.st_size);
            }
          }
        }
      }
    }
    if (r != 0) {
      char alt[ANDROID_PATH_MAX];
      if (read_fallback_path(path, p, alt, sizeof(alt))) r = stat(alt, &real);
    }
    if (r == 0) convert_stat(&real, (struct bionic_stat *)st_out, ino_fb);
  }
  if (g_vk_cfg.trace_io) {
    static volatile int st_cnt = 0;
    if (r != 0 || __atomic_fetch_add(&st_cnt, 1, __ATOMIC_RELAXED) < 32) {
      LOGI("io", "stat(%s -> %s) -> %d", path ? path : "null", p ? p : "null", r);
    }
  }
  return r;
}

int fstat_fake(int fd, void *st_out) {
  if (fd == VK_URANDOM_FD) {
    if (st_out) {
      struct bionic_stat *bs = (struct bionic_stat *)st_out;
      memset(bs, 0, sizeof(*bs));
      bs->st_mode = 0020666; /* S_IFCHR | 0666 */
      bs->st_blksize = 4096;
    }
    return 0;
  }
  if (fd == VK_DIR_FD) {
    if (st_out) {
      struct bionic_stat *bs = (struct bionic_stat *)st_out;
      memset(bs, 0, sizeof(*bs));
      bs->st_mode = 0040755; /* S_IFDIR | 0755 */
      bs->st_nlink = 1;
      bs->st_blksize = 4096;
      bs->st_ino = 0x7002;
    }
    return 0;
  }
  struct stat real;
  int r = fstat(fd, &real);
  if (r == 0) {
    uint64_t fb = (fd >= 0 && fd < WFD_MAX && g_fd_ino[fd])
                    ? g_fd_ino[fd]
                    : (((uint64_t)(fd + 1) * 2654435761ULL) | 1ULL);
    convert_stat(&real, (struct bionic_stat *)st_out, fb);
    if (libc_is_savedb_fd(fd)) {
      static volatile int sdb_fs_cnt = 0;
      if (__atomic_fetch_add(&sdb_fs_cnt, 1, __ATOMIC_RELAXED) < 10) {
        struct bionic_stat *bs = (struct bionic_stat *)st_out;
        LOGI("savedb", "fstat(fd=%d) -> size=%lld ino=0x%llx",
             fd, (long long)bs->st_size, (unsigned long long)bs->st_ino);
      }
    }
    if (g_vk_cfg.trace_io && fd == g_diag_db_fd) {
      struct bionic_stat *bs = (struct bionic_stat *)st_out;
      LOGI("io", "fstat_db(fd=%d) -> size=%lld ino=0x%llx real_ino=0x%llx",
           fd, (long long)bs->st_size, (unsigned long long)bs->st_ino, (unsigned long long)real.st_ino);
    }
  }
  return r;
}

int lstat_fake(const char *path, void *st_out) {
  int r = stat_fake(path, st_out);
  if (r == 0 && st_out && path) {
    char b[ANDROID_PATH_MAX];
    const char *p = android_path(path, b, sizeof(b));
    if (p && android_is_virtual_symlink(path, p)) {
      struct bionic_stat *bs = (struct bionic_stat *)st_out;
      bs->st_mode = (bs->st_mode & ~0170000u) | 0120000u; /* S_IFLNK */
      static volatile int vsym_cnt = 0;
      if (__atomic_fetch_add(&vsym_cnt, 1, __ATOMIC_RELAXED) < 8) {
        LOGI("fs", "lstat virtual symlink %s -> S_IFLNK (%s)", path, p);
      }
    }
  }
  return r;
}

char *realpath_fake(const char *path, char *resolved) {
  if (!path) return NULL;
  char b[ANDROID_PATH_MAX];
  const char *p = android_path(path, b, sizeof(b));
  if (!p) p = path;
  if (!resolved) resolved = malloc(0x1000);
  if (!resolved) return NULL;
  snprintf(resolved, 0x1000, "%s", p);
  return resolved;
}

char *getcwd_fake(char *buf, size_t size) {
  char *r = getcwd(buf, size);
  if (!r) return r;
  const char *c = strchr(r, ':');
  if (c && c[1] == '/') memmove(r, c + 1, strlen(c + 1) + 1);
  return r;
}

char *getenv_fake(const char *name) {
  if (name && !strcmp(name, "OPENSSL_armcap"))
    return (char *)"1"; /* NEON only; avoid cntvct_el0 (bit 0x2) SIGILL trap on HOS */
  if (name && (!strcmp(name, "HOME") || !strcmp(name, "TMPDIR")))
    return (char *)vk_game_root();
  return getenv(name);
}

struct bionic_passwd {
  char *pw_name; char *pw_passwd; uint32_t pw_uid; uint32_t pw_gid;
  char *pw_gecos; char *pw_dir; char *pw_shell;
};

int getpwuid_r_fake(int uid, void *pwd_ptr, char *buf, size_t buflen, void **result) {
  (void)uid;
  struct bionic_passwd *pw = (struct bionic_passwd *)pwd_ptr;
  if (!pw || !buf || buflen < 128) {
    if (result) *result = NULL;
    return ERANGE;
  }
  snprintf(buf, buflen, "%s", vk_game_root());
  pw->pw_name = "switch";
  pw->pw_passwd = "";
  pw->pw_uid = 0;
  pw->pw_gid = 0;
  pw->pw_gecos = "";
  pw->pw_dir = buf;
  pw->pw_shell = "/bin/sh";
  if (result) *result = pw;
  return 0;
}

/* ---- Memory (clean heap-backed mmap/munmap/mremap with MAP_SHARED aliasing) ---- */
#define BIONIC_PROT_WRITE    0x02
#define BIONIC_MAP_SHARED    0x01
#define BIONIC_MAP_ANONYMOUS 0x20
#define MAP_TRACK_MAX 1024
static struct {
  void    *ptr;
  size_t   len;
  int      fd;
  uint64_t ino;
  long     offset;
  int      flags;
  int      prot;
  int      refcnt;
} g_maps[MAP_TRACK_MAX];
static int g_maps_n = 0;
static Mutex g_maps_lock;
static int g_maps_init = 0;

static void maps_lock(void) {
  if (!g_maps_init) { mutexInit(&g_maps_lock); g_maps_init = 1; }
  mutexLock(&g_maps_lock);
}

int posix_memalign_fake(void **out, size_t align, size_t size) {
  void *p = memalign(align ? align : 8, size ? size : 1);
  if (!p) return ENOMEM;
  *out = p;
  return 0;
}

void *mmap_fake(void *addr, size_t length, int prot, int flags, int fd, long offset) {
  (void)addr;
  if (length == 0) length = 1;
  uint64_t ino = (!(flags & BIONIC_MAP_ANONYMOUS) && fd >= 0 && fd < WFD_MAX) ? g_fd_ino[fd] : 0;

  if (!(flags & BIONIC_MAP_ANONYMOUS) && fd >= 0 && (flags & BIONIC_MAP_SHARED) && ino != 0) {
    maps_lock();
    for (int i = 0; i < g_maps_n; i++) {
      if ((g_maps[i].flags & BIONIC_MAP_SHARED) && g_maps[i].ino == ino &&
          g_maps[i].offset == offset && g_maps[i].len == length) {
        g_maps[i].fd = fd;
        g_maps[i].refcnt++;
        void *existing = g_maps[i].ptr;
        mutexUnlock(&g_maps_lock);
        return existing;
      }
    }
    mutexUnlock(&g_maps_lock);
  }

  void *p = memalign(0x1000, length);
  if (!p) { errno = ENOMEM; return (void *)-1; }
  if (flags & BIONIC_MAP_ANONYMOUS) {
    memset(p, 0, length);
  } else if (fd >= 0) {
    long got = pread_impl(fd, p, length, offset);
    if (got < 0) got = 0;
    if ((size_t)got < length) memset((char *)p + got, 0, length - (size_t)got);
  }
  if (fd >= 0 && libc_is_savedb_fd(fd)) {
    static volatile int sdb_mm_cnt = 0;
    if (__atomic_fetch_add(&sdb_mm_cnt, 1, __ATOMIC_RELAXED) < 16) {
      LOGI("savedb", "mmap(fd=%d, len=%zu, off=%ld, flags=0x%x) -> %p", fd, length, offset, flags, p);
    }
  }
  maps_lock();
  if (g_maps_n < MAP_TRACK_MAX) {
    g_maps[g_maps_n].ptr    = p;
    g_maps[g_maps_n].len    = length;
    g_maps[g_maps_n].fd     = fd;
    g_maps[g_maps_n].ino    = ino;
    g_maps[g_maps_n].offset = offset;
    g_maps[g_maps_n].flags  = flags;
    g_maps[g_maps_n].prot   = prot;
    g_maps[g_maps_n].refcnt = 1;
    g_maps_n++;
  }
  mutexUnlock(&g_maps_lock);
  return p;
}

int munmap_fake(void *addr, size_t length) {
  (void)length;
  maps_lock();
  for (int i = 0; i < g_maps_n; i++) {
    if (g_maps[i].ptr == addr) {
      g_maps[i].refcnt--;
      if (g_maps[i].refcnt > 0) {
        mutexUnlock(&g_maps_lock);
        return 0;
      }
      int mfd = g_maps[i].fd;
      long moff = g_maps[i].offset;
      size_t mlen = g_maps[i].len;
      int mflags = g_maps[i].flags;
      int mprot = g_maps[i].prot;
      g_maps[i] = g_maps[--g_maps_n];
      mutexUnlock(&g_maps_lock);
      if (!(mflags & BIONIC_MAP_ANONYMOUS) && mfd >= 0 &&
          (mflags & BIONIC_MAP_SHARED) && (mprot & BIONIC_PROT_WRITE)) {
        pwrite_impl(mfd, addr, mlen, moff);
      }
      free(addr);
      return 0;
    }
  }
  mutexUnlock(&g_maps_lock);
  return 0;
}

int mprotect_fake(void *addr, size_t len, int prot) { (void)addr; (void)len; (void)prot; return 0; }
int madvise_fake(void *addr, size_t len, int advice) { (void)addr; (void)len; (void)advice; return 0; }

void *mremap_fake(void *old_addr, size_t old_sz, size_t new_sz, int flags, ...) {
  (void)flags;
  void *np = memalign(0x1000, new_sz ? new_sz : 1);
  if (!np) { errno = ENOMEM; return (void *)-1; }
  size_t copy_sz = old_sz < new_sz ? old_sz : new_sz;
  if (old_addr && copy_sz) memcpy(np, old_addr, copy_sz);
  if (new_sz > copy_sz) memset((char *)np + copy_sz, 0, new_sz - copy_sz);
  munmap_fake(old_addr, old_sz);
  maps_lock();
  if (g_maps_n < MAP_TRACK_MAX) {
    memset(&g_maps[g_maps_n], 0, sizeof(g_maps[g_maps_n]));
    g_maps[g_maps_n].ptr    = np;
    g_maps[g_maps_n].len    = new_sz;
    g_maps[g_maps_n].fd     = -1;
    g_maps[g_maps_n].refcnt = 1;
    g_maps_n++;
  }
  mutexUnlock(&g_maps_lock);
  return np;
}

/* ---- Pthread (4-byte-alignment-safe for Bionic ARM64 structs) ---- */
static Mutex g_pt_init_lock;
static Mutex g_rw_init_lock;
static int   g_pt_locks_init = 0;

static void ensure_pt_locks(void) {
  if (!g_pt_locks_init) {
    mutexInit(&g_pt_init_lock);
    mutexInit(&g_rw_init_lock);
    g_pt_locks_init = 1;
  }
}

static void *pt_load_ptr(void *slot) {
  if (((uintptr_t)slot & 7u) == 0)
    return __atomic_load_n((void **)slot, __ATOMIC_ACQUIRE);
  ensure_pt_locks();
  mutexLock(&g_pt_init_lock);
  void *v = NULL;
  memcpy(&v, slot, sizeof(v));
  mutexUnlock(&g_pt_init_lock);
  return v;
}
static void *pt_load_ptr_locked(void *slot) {
  if (((uintptr_t)slot & 7u) == 0)
    return __atomic_load_n((void **)slot, __ATOMIC_RELAXED);
  void *v = NULL;
  memcpy(&v, slot, sizeof(v));
  return v;
}
static void pt_store_ptr_locked(void *slot, void *val) {
  if (((uintptr_t)slot & 7u) == 0) {
    __atomic_store_n((void **)slot, val, __ATOMIC_RELEASE);
  } else {
    memcpy(slot, &val, sizeof(val));
    __atomic_thread_fence(__ATOMIC_RELEASE);
  }
}

static int newlib_pt_err_to_linux(int rc) {
  if (rc == 0) return 0;
  if (rc == ETIMEDOUT) return 110;
  if (rc == EDEADLK) return 35;
  if (rc == ENOSYS) return 38;
  if (rc == EOVERFLOW) return 75;
  return rc;
}

int pthread_mutex_init_fake(pthread_mutex_t **uid, const int *attr) {
  pthread_mutex_t *m = calloc(1, sizeof(pthread_mutex_t));
  if (!m) return -1;
  int recursive = (attr && *attr == 1);
  int ret;
  if (recursive) {
    pthread_mutexattr_t a; pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    ret = pthread_mutex_init(m, &a);
    pthread_mutexattr_destroy(&a);
  } else {
    ret = pthread_mutex_init(m, NULL);
  }
  if (ret != 0) { free(m); return -1; }
  pt_store_ptr_locked(uid, m);
  return 0;
}

int pthread_mutex_destroy_fake(pthread_mutex_t **uid) {
  if (!uid) return 0;
  ensure_pt_locks();
  mutexLock(&g_pt_init_lock);
  pthread_mutex_t *cur = (pthread_mutex_t *)pt_load_ptr_locked(uid);
  if ((uintptr_t)cur >= 0x10000) {
    pt_store_ptr_locked(uid, NULL);
    pthread_mutex_destroy(cur);
    free(cur);
  }
  mutexUnlock(&g_pt_init_lock);
  return 0;
}

static int ensure_mutex(pthread_mutex_t **uid) {
  void *cur = pt_load_ptr(uid);
  if ((uintptr_t)cur < 0x10000) {
    ensure_pt_locks();
    mutexLock(&g_pt_init_lock);
    cur = pt_load_ptr_locked(uid);
    if ((uintptr_t)cur < 0x10000) {
      int recursive = ((uintptr_t)cur == 0x4000);
      int a = 1;
      pthread_mutex_t *tmp = NULL;
      int rc = pthread_mutex_init_fake(&tmp, recursive ? &a : NULL);
      if (rc != 0) { mutexUnlock(&g_pt_init_lock); return rc; }
      pt_store_ptr_locked(uid, tmp);
    }
    mutexUnlock(&g_pt_init_lock);
  }
  return 0;
}

int pthread_mutex_lock_fake(pthread_mutex_t **uid) {
  if (ensure_mutex(uid) != 0) return ENOMEM;
  return newlib_pt_err_to_linux(pthread_mutex_lock((pthread_mutex_t *)pt_load_ptr(uid)));
}
int pthread_mutex_trylock_fake(pthread_mutex_t **uid) {
  if (ensure_mutex(uid) != 0) return ENOMEM;
  return newlib_pt_err_to_linux(pthread_mutex_trylock((pthread_mutex_t *)pt_load_ptr(uid)));
}
int pthread_mutex_unlock_fake(pthread_mutex_t **uid) {
  if (ensure_mutex(uid) != 0) return ENOMEM;
  return newlib_pt_err_to_linux(pthread_mutex_unlock((pthread_mutex_t *)pt_load_ptr(uid)));
}
int pthread_mutexattr_init_fake(int *a) { if (a) *a = 0; return 0; }
int pthread_mutexattr_settype_fake(int *a, int t) { if (a) *a = t; return 0; }

int pthread_cond_init_fake(pthread_cond_t **cnd, const int *attr) {
  (void)attr;
  pthread_cond_t *c = calloc(1, sizeof(pthread_cond_t));
  if (!c) return -1;
  if (pthread_cond_init(c, NULL) < 0) { free(c); return -1; }
  pt_store_ptr_locked(cnd, c);
  return 0;
}
static int ensure_cond(pthread_cond_t **cnd) {
  void *cur = pt_load_ptr(cnd);
  if ((uintptr_t)cur < 0x10000) {
    ensure_pt_locks();
    mutexLock(&g_pt_init_lock);
    cur = pt_load_ptr_locked(cnd);
    if ((uintptr_t)cur < 0x10000) {
      pthread_cond_t *tmp = NULL;
      int rc = pthread_cond_init_fake(&tmp, NULL);
      if (rc != 0) { mutexUnlock(&g_pt_init_lock); return rc; }
      pt_store_ptr_locked(cnd, tmp);
    }
    mutexUnlock(&g_pt_init_lock);
  }
  return 0;
}
int pthread_cond_destroy_fake(pthread_cond_t **cnd) {
  if (!cnd) return 0;
  ensure_pt_locks();
  mutexLock(&g_pt_init_lock);
  pthread_cond_t *cur = (pthread_cond_t *)pt_load_ptr_locked(cnd);
  if ((uintptr_t)cur >= 0x10000) {
    pt_store_ptr_locked(cnd, NULL);
    pthread_cond_destroy(cur);
    free(cur);
  }
  mutexUnlock(&g_pt_init_lock);
  return 0;
}
int pthread_cond_broadcast_fake(pthread_cond_t **cnd) {
  if (ensure_cond(cnd) != 0) return ENOMEM;
  return newlib_pt_err_to_linux(pthread_cond_broadcast((pthread_cond_t *)pt_load_ptr(cnd)));
}
int pthread_cond_signal_fake(pthread_cond_t **cnd) {
  if (ensure_cond(cnd) != 0) return ENOMEM;
  return newlib_pt_err_to_linux(pthread_cond_signal((pthread_cond_t *)pt_load_ptr(cnd)));
}
int pthread_cond_wait_fake(pthread_cond_t **cnd, pthread_mutex_t **mtx) {
  if (ensure_cond(cnd) != 0 || ensure_mutex(mtx) != 0) return ENOMEM;
  return newlib_pt_err_to_linux(pthread_cond_wait((pthread_cond_t *)pt_load_ptr(cnd), (pthread_mutex_t *)pt_load_ptr(mtx)));
}
int pthread_cond_timedwait_fake(pthread_cond_t **cnd, pthread_mutex_t **mtx, const struct timespec *t) {
  if (!t) return EINVAL;
  if (ensure_cond(cnd) != 0 || ensure_mutex(mtx) != 0) return ENOMEM;
  struct timespec ts = *t;
  if (ts.tv_sec < 0) {
    ts.tv_sec = 0;
    ts.tv_nsec = 0;
  } else if (ts.tv_nsec >= 1000000000L) {
    ts.tv_sec += ts.tv_nsec / 1000000000L;
    ts.tv_nsec %= 1000000000L;
  } else if (ts.tv_nsec < 0) {
    ts.tv_nsec = 0;
  }
  int rc = pthread_cond_timedwait((pthread_cond_t *)pt_load_ptr(cnd), (pthread_mutex_t *)pt_load_ptr(mtx), &ts);
  return newlib_pt_err_to_linux(rc);
}

typedef struct { RwLock lock; } FakeRwLock;
static void *rw_load_ptr(void *slot) {
  if (((uintptr_t)slot & 7u) == 0)
    return __atomic_load_n((void **)slot, __ATOMIC_ACQUIRE);
  ensure_pt_locks();
  mutexLock(&g_rw_init_lock);
  void *v = NULL; memcpy(&v, slot, sizeof(v));
  mutexUnlock(&g_rw_init_lock);
  return v;
}
static void *rw_load_ptr_locked(void *slot) {
  if (((uintptr_t)slot & 7u) == 0)
    return __atomic_load_n((void **)slot, __ATOMIC_RELAXED);
  void *v = NULL; memcpy(&v, slot, sizeof(v)); return v;
}
static void rw_store_ptr_locked(void *slot, void *val) {
  if (((uintptr_t)slot & 7u) == 0) __atomic_store_n((void **)slot, val, __ATOMIC_RELEASE);
  else { memcpy(slot, &val, sizeof(val)); __atomic_thread_fence(__ATOMIC_RELEASE); }
}
static FakeRwLock *get_rwlock(void **storage) {
  void *cur = rw_load_ptr(storage);
  if ((uintptr_t)cur < 0x10000) {
    ensure_pt_locks();
    mutexLock(&g_rw_init_lock);
    cur = rw_load_ptr_locked(storage);
    if ((uintptr_t)cur < 0x10000) {
      FakeRwLock *l = calloc(1, sizeof(*l));
      if (l) rwlockInit(&l->lock);
      rw_store_ptr_locked(storage, l);
      cur = l;
    }
    mutexUnlock(&g_rw_init_lock);
  }
  return (FakeRwLock *)cur;
}
int pthread_rwlock_init_fake(void **rw, const void *attr) {
  (void)attr;
  if (!rw) return 0;
  ensure_pt_locks();
  mutexLock(&g_rw_init_lock);
  rw_store_ptr_locked(rw, NULL);
  mutexUnlock(&g_rw_init_lock);
  return 0;
}
int pthread_rwlock_destroy_fake(void **rw) {
  if (!rw) return 0;
  ensure_pt_locks();
  mutexLock(&g_rw_init_lock);
  void *cur = rw_load_ptr_locked(rw);
  if ((uintptr_t)cur >= 0x10000) { rw_store_ptr_locked(rw, NULL); free(cur); }
  mutexUnlock(&g_rw_init_lock);
  return 0;
}
int pthread_rwlock_rdlock_fake(void **rw) { FakeRwLock *f = get_rwlock(rw); if (!f) return ENOMEM; rwlockReadLock(&f->lock); return 0; }
int pthread_rwlock_wrlock_fake(void **rw) { FakeRwLock *f = get_rwlock(rw); if (!f) return ENOMEM; rwlockWriteLock(&f->lock); return 0; }
int pthread_rwlock_unlock_fake(void **rw) {
  FakeRwLock *f = get_rwlock(rw);
  if (!f) return 0;
  if (rwlockIsWriteLockHeldByCurrentThread(&f->lock)) rwlockWriteUnlock(&f->lock);
  else rwlockReadUnlock(&f->lock);
  return 0;
}

int pthread_once_fake(volatile int *once, void (*init)(void)) {
  if (!once || !init) return -1;
  if (__sync_lock_test_and_set(once, 1) == 0) (*init)();
  return 0;
}

#define ATTR_MAGIC 0x41545452
typedef struct { uint32_t magic; uint32_t detach; size_t stacksize; } OurAttr;
int pthread_attr_init_fake(void *a) { if (a) { OurAttr *o = a; o->magic = ATTR_MAGIC; o->detach = 0; o->stacksize = 0; } return 0; }
int pthread_attr_destroy_fake(void *a) { (void)a; return 0; }
int pthread_attr_setdetachstate_fake(void *a, int s) { if (a) { OurAttr *o = a; if (o->magic == ATTR_MAGIC) o->detach = (uint32_t)s; } return 0; }
int pthread_attr_setstacksize_fake(void *a, size_t s) { if (a) { OurAttr *o = a; if (o->magic == ATTR_MAGIC) o->stacksize = s; } return 0; }

typedef struct ThreadStart {
  void *(*entry)(void *);
  void *arg;
  pthread_t handle;
  volatile int finished;
  volatile int detached;
  struct ThreadStart *next;
  alignas(16) uint8_t tls[BIONIC_TLS_SIZE];
} ThreadStart;

static pthread_mutex_t g_thread_lock = PTHREAD_MUTEX_INITIALIZER;
static ThreadStart *g_threads = NULL;

static void reap_detached_threads(void) {
  for (;;) {
    ThreadStart *victim = NULL;
    pthread_mutex_lock(&g_thread_lock);
    ThreadStart **pp = &g_threads;
    while (*pp) {
      ThreadStart *cur = *pp;
      if (cur->detached && __atomic_load_n(&cur->finished, __ATOMIC_ACQUIRE)) {
        *pp = cur->next;
        victim = cur;
        break;
      }
      pp = &cur->next;
    }
    pthread_mutex_unlock(&g_thread_lock);
    if (!victim) break;
    pthread_join(victim->handle, NULL);
    free(victim);
  }
}

static void *thread_trampoline(void *p) {
  ThreadStart *ts = (ThreadStart *)p;
  install_bionic_tls(ts->tls);
  void *ret = ts->entry(ts->arg);
  __atomic_store_n(&ts->finished, 1, __ATOMIC_RELEASE);
  return ret;
}

int pthread_create_fake(pthread_t *thread, const void *bionic_attr, void *entry, void *arg) {
  reap_detached_threads();
  ThreadStart *ts = calloc(1, sizeof(*ts));
  if (!ts) return ENOMEM;
  ts->entry = (void *(*)(void *))entry;
  ts->arg = arg;
  size_t stack = 2u << 20;
  if (bionic_attr) {
    const OurAttr *o = (const OurAttr *)bionic_attr;
    if (o->magic == ATTR_MAGIC) {
      if (o->stacksize > stack) stack = o->stacksize;
      if (o->detach == 1) ts->detached = 1;
    }
  }
  pthread_attr_t attr; pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, stack);
  pthread_mutex_lock(&g_thread_lock);
  int r = pthread_create(thread, &attr, thread_trampoline, ts);
  if (r == 0) {
    ts->handle = *thread;
    ts->next = g_threads;
    g_threads = ts;
  }
  pthread_mutex_unlock(&g_thread_lock);
  pthread_attr_destroy(&attr);
  if (r != 0) { free(ts); return newlib_pt_err_to_linux(r); }
  {
    static volatile int thr_log_cnt = 0;
    int idx = __atomic_fetch_add(&thr_log_cnt, 1, __ATOMIC_RELAXED);
    if (idx < 64) {
      char mod[96];
      uintptr_t base = 0;
      if (crash_resolve_module((uintptr_t)entry, mod, sizeof(mod), &base)) {
        LOGI("thr", "pthread_create #%d entry=%s+0x%lx detached=%d",
             idx, mod, (unsigned long)((uintptr_t)entry - base), ts->detached);
      } else {
        LOGI("thr", "pthread_create #%d entry=%p detached=%d", idx, entry, ts->detached);
      }
    }
  }
  return 0;
}

int pthread_detach_fake(pthread_t thread) {
  pthread_mutex_lock(&g_thread_lock);
  for (ThreadStart *cur = g_threads; cur; cur = cur->next) {
    if (pthread_equal(cur->handle, thread)) {
      cur->detached = 1;
      break;
    }
  }
  pthread_mutex_unlock(&g_thread_lock);
  reap_detached_threads();
  return 0;
}

void pthread_exit_fake(void *retval) {
  pthread_t self = pthread_self();
  pthread_mutex_lock(&g_thread_lock);
  for (ThreadStart *cur = g_threads; cur; cur = cur->next) {
    if (pthread_equal(cur->handle, self)) {
      __atomic_store_n(&cur->finished, 1, __ATOMIC_RELEASE);
      break;
    }
  }
  pthread_mutex_unlock(&g_thread_lock);
  pthread_exit(retval);
}

int pthread_join_fake(pthread_t thread, void **retval) {
  int r = pthread_join(thread, retval);
  if (r == 0) {
    ThreadStart *victim = NULL;
    pthread_mutex_lock(&g_thread_lock);
    ThreadStart **pp = &g_threads;
    while (*pp) {
      ThreadStart *cur = *pp;
      if (pthread_equal(cur->handle, thread)) {
        *pp = cur->next;
        victim = cur;
        break;
      }
      pp = &cur->next;
    }
    pthread_mutex_unlock(&g_thread_lock);
    free(victim);
  }
  return newlib_pt_err_to_linux(r);
}
int pthread_sigmask_fake(int how, const void *set, void *old) { (void)how; (void)set; (void)old; return 0; }

#define FAKE_KEYS_MAX 128
static pthread_mutex_t g_key_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct { int used; void (*dtor)(void *); } g_key_table[FAKE_KEYS_MAX];
static pthread_key_t g_master_key;
static int g_master_key_ready = 0;
typedef struct { void *values[FAKE_KEYS_MAX]; } KeyValues;

static void master_key_dtor(void *p) {
  KeyValues *kv = p;
  for (int iter = 0; iter < 4; iter++) {
    int again = 0;
    for (int i = 0; i < FAKE_KEYS_MAX; i++) {
      void *v = kv->values[i];
      if (g_key_table[i].used && g_key_table[i].dtor && v) {
        kv->values[i] = NULL;
        g_key_table[i].dtor(v);
        again = 1;
      }
    }
    if (!again) break;
  }
  free(kv);
}
int pthread_key_create_fake(unsigned *key, void (*dtor)(void *)) {
  pthread_mutex_lock(&g_key_mutex);
  if (!g_master_key_ready) {
    if (pthread_key_create(&g_master_key, master_key_dtor) != 0) {
      pthread_mutex_unlock(&g_key_mutex);
      return EAGAIN;
    }
    g_master_key_ready = 1;
  }
  for (unsigned i = 0; i < FAKE_KEYS_MAX; i++) {
    if (!g_key_table[i].used) {
      g_key_table[i].used = 1;
      g_key_table[i].dtor = dtor;
      *key = i + 1;
      pthread_mutex_unlock(&g_key_mutex);
      return 0;
    }
  }
  pthread_mutex_unlock(&g_key_mutex);
  return EAGAIN;
}
int pthread_key_delete_fake(unsigned key) {
  if (key == 0 || key > FAKE_KEYS_MAX) return EINVAL;
  pthread_mutex_lock(&g_key_mutex);
  g_key_table[key - 1].used = 0; g_key_table[key - 1].dtor = NULL;
  pthread_mutex_unlock(&g_key_mutex);
  return 0;
}
void *pthread_getspecific_fake(unsigned key) {
  if (key == 0 || key > FAKE_KEYS_MAX || !g_master_key_ready) return NULL;
  KeyValues *kv = pthread_getspecific(g_master_key);
  return kv ? kv->values[key - 1] : NULL;
}
int pthread_setspecific_fake(unsigned key, const void *value) {
  if (key == 0 || key > FAKE_KEYS_MAX || !g_master_key_ready) return EINVAL;
  KeyValues *kv = pthread_getspecific(g_master_key);
  if (!kv) { kv = calloc(1, sizeof(*kv)); if (!kv) return ENOMEM; pthread_setspecific(g_master_key, kv); }
  kv->values[key - 1] = (void *)value;
  return 0;
}

/* ---- Locale & safe strings ---- */
void *newlocale_fake(int mask, const char *locale, void *base) { (void)mask; (void)locale; (void)base; return (void *)1; }
void freelocale_fake(void *loc) { (void)loc; }
void *uselocale_fake(void *loc) { (void)loc; return (void *)1; }
int z_isdigit_l(int c, void *l) { (void)l; return isdigit(c); }
int z_islower_l(int c, void *l) { (void)l; return islower(c); }
int z_isupper_l(int c, void *l) { (void)l; return isupper(c); }
int z_isxdigit_l(int c, void *l) { (void)l; return isxdigit(c); }
int z_iswlower_l(int wc, void *l) { (void)l; return iswlower(wc); }
size_t strftime_l_fake(char *s, size_t max, const char *fmt, const void *tm, void *loc) { (void)loc; return strftime(s, max, fmt, (const struct tm *)tm); }
long double strtold_l_fake(const char *s, char **end, void *loc) { (void)loc; return strtold(s, end); }
long long strtoll_l_fake(const char *s, char **end, int base, void *loc) { (void)loc; return strtoll(s, end, base); }
unsigned long long strtoull_l_fake(const char *s, char **end, int base, void *loc) { (void)loc; return strtoull(s, end, base); }

size_t z_mbsnrtowcs(wchar_t *dst, const char **src, size_t nms, size_t len, void *ps) {
  (void)ps;
  size_t i = 0; const char *s = *src;
  while (i < nms && s[i] && (!dst || i < len)) { if (dst) dst[i] = (unsigned char)s[i]; i++; }
  if (dst && i < len) { dst[i] = 0; *src = NULL; }
  return i;
}
size_t z_wcsnrtombs(char *dst, const wchar_t **src, size_t nwc, size_t len, void *ps) {
  (void)ps;
  size_t i = 0; const wchar_t *s = *src;
  while (i < nwc && s[i] && (!dst || i < len)) { if (dst) dst[i] = (char)s[i]; i++; }
  if (dst && i < len) { dst[i] = 0; *src = NULL; }
  return i;
}

int z_strcmp(const char *a, const char *b) { if (a == b) return 0; if (!a) return -1; if (!b) return 1; return strcmp(a, b); }
int z_strncmp(const char *a, const char *b, size_t n) { if (a == b || n == 0) return 0; if (!a) return -1; if (!b) return 1; return strncmp(a, b, n); }
int z_strcasecmp(const char *a, const char *b) { if (a == b) return 0; if (!a) return -1; if (!b) return 1; return strcasecmp(a, b); }
int z_strncasecmp(const char *a, const char *b, size_t n) { if (a == b || n == 0) return 0; if (!a) return -1; if (!b) return 1; return strncasecmp(a, b, n); }
char *z_strstr(const char *h, const char *n) { return (h && n) ? strstr(h, n) : NULL; }
char *z_strchr(const char *s, int c) { return s ? strchr(s, c) : NULL; }
char *z_strrchr(const char *s, int c) { return s ? strrchr(s, c) : NULL; }
size_t z_strlen(const char *s) { return s ? strlen(s) : 0; }
char *z_basename(const char *path) {
  if (!path || !*path) return (char *)".";
  const char *s = strrchr(path, '/');
  return (char *)(s ? s + 1 : path);
}
void *z_memrchr(const void *s, int c, size_t n) {
  const unsigned char *p = (const unsigned char *)s + n;
  while (n--) if (*--p == (unsigned char)c) return (void *)p;
  return NULL;
}
int strerror_r_fake(int err, char *buf, size_t len) {
  if (err == 110) err = ETIMEDOUT;
  else if (err == 35) err = EDEADLK;
  else if (err == 38) err = ENOSYS;
  else if (err == 75) err = EOVERFLOW;
  snprintf(buf, len, "%s", strerror(err));
  return 0;
}
void sincosf_fake(float x, float *s, float *c) { *s = sinf(x); *c = cosf(x); }

static int newlib_errno_to_linux(int e) {
  if (e <= 0) return 5; /* EIO */
  if (e == ENOSYS) return 38;
  if (e == ETIMEDOUT) return 110;
  return e;
}

int64_t vk_linux_svc_dispatch(uint64_t nr, uint64_t a0, uint64_t a1, uint64_t a2,
                              uint64_t a3, uint64_t a4, uint64_t a5) {
  (void)a4; (void)a5;
  errno = 0;
  int64_t r = 0;
  switch (nr) {
    case 48:  r = access_impl((const char *)(uintptr_t)a1, (int)a2); break;
    case 56: {
      const char *p = (const char *)(uintptr_t)a1;
      r = open_fake(p, (int)a2, (int)a3);
      static volatile int open_log_cnt = 0;
      if (r < 0 || __atomic_fetch_add(&open_log_cnt, 1, __ATOMIC_RELAXED) < 32) {
        LOGI("svc", "openat(%s, 0x%x) -> %lld", p ? p : "null", (int)a2, (long long)r);
      }
      break;
    }
    case 57:  r = close_fake((int)a0); break;
    case 62:  r = z_lseek((int)a0, (long)a1, (int)a2); break;
    case 63:  r = read_fake((int)a0, (void *)(uintptr_t)a1, (size_t)a2); break;
    case 64:  r = write_fake((int)a0, (const void *)(uintptr_t)a1, (size_t)a2); break;
    case 67:  r = pread_impl((int)a0, (void *)(uintptr_t)a1, (size_t)a2, (long)a3); break;
    case 68:  r = pwrite_impl((int)a0, (const void *)(uintptr_t)a1, (size_t)a2, (long)a3); break;
    case 79:  r = stat_fake((const char *)(uintptr_t)a1, (void *)(uintptr_t)a2); break;
    case 80:  r = fstat_fake((int)a0, (void *)(uintptr_t)a1); break;
    case 98:  r = syscall_fake(ARM64_SYS_FUTEX, (uintptr_t)a0, (int)a1, (int)a2, (uintptr_t)a3); break;
    case 113: r = clock_gettime_fake((int)a0, (struct timespec *)(uintptr_t)a1); break;
    case 172: return 1000;
    case 178: return syscall_fake(ARM64_SYS_GETTID);
    case 278: if (a0 && a1) randomGet((void *)(uintptr_t)a0, (size_t)a1); return (int64_t)a1;
    default:
      LOGW("svc", "Unhandled Linux ARM64 svc #%llu (a0=0x%llx a1=0x%llx)",
           (unsigned long long)nr, (unsigned long long)a0, (unsigned long long)a1);
      return -38;
  }
  if ((nr == 62 || nr == 63 || nr == 67 || nr == 80) && (int)a0 != VK_URANDOM_FD) {
    static volatile int io_svc_cnt = 0;
    if (r < 0 || __atomic_fetch_add(&io_svc_cnt, 1, __ATOMIC_RELAXED) < 24) {
      LOGI("svc", "nr=%llu fd=%d a2=0x%llx a3=0x%llx -> %lld",
           (unsigned long long)nr, (int)a0, (unsigned long long)a2, (unsigned long long)a3, (long long)r);
    }
  }
  if (r < 0) return -(int64_t)newlib_errno_to_linux(errno);
  return r;
}
