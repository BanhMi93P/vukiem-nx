/* debug_log.c -- thread-safe logging, 256-line ring buffer, 8 MB cap, fflush/fsync. */
#include <switch.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <time.h>

#include "config.h"
#include "util.h"
#include "debug_log.h"

#define RING_LINES 256
#define RING_COLS  256
#define LOG_MAX_BYTES (8u * 1024u * 1024u)

static Mutex    g_lock;
static int      g_lock_init = 0;
static FILE    *g_fp = NULL;
static char     g_log_dir[512] = GAME_HOME "/logs";
static char     g_log_path[576] = GAME_HOME "/logs/latest.log";
static int      g_verbose = 0;
static int      g_nxlink = 0;
static int      g_exit_logged = 0;
static size_t   g_bytes_written = 0;
static uint64_t g_start_ns = 0;
static uint64_t g_last_sync_ns = 0;

static char     g_ring[RING_LINES][RING_COLS];
static unsigned g_ring_head = 0;
static unsigned g_ring_count = 0;
static void    *g_main_tls = NULL;

static uint64_t now_ns(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

uint64_t vk_log_uptime_ms(void) {
  if (!g_start_ns) return 0;
  return (now_ns() - g_start_ns) / 1000000ull;
}

const char *vk_log_dir(void) { return g_log_dir; }
const char *vk_log_path(void) { return g_log_path; }

static void ensure_lock(void) {
  if (!g_lock_init) {
    mutexInit(&g_lock);
    g_lock_init = 1;
  }
}

static void ring_push_locked(const char *line) {
  snprintf(g_ring[g_ring_head], RING_COLS, "%s", line);
  g_ring_head = (g_ring_head + 1) % RING_LINES;
  if (g_ring_count < RING_LINES) g_ring_count++;
}

static void atexit_handler(void) {
  if (!g_exit_logged && g_fp) {
    vk_log_write(VK_LOG_WARN, "atexit", "Process exited without explicit Exit OK");
  }
  debug_log_flush();
}

void vk_log_init(const char *root, int verbose, int use_nxlink) {
  ensure_lock();
  g_start_ns = now_ns();
  g_verbose = verbose;
  g_nxlink = use_nxlink;

  const char *r = root ? root : GAME_HOME;
  char d1[512], d2[576];
  snprintf(d1, sizeof(d1), "%s/logs", r);
  mkdir(r, 0777);
  mkdir(d1, 0777);

  snprintf(d2, sizeof(d2), "%s/latest.log", d1);
  FILE *f = fopen(d2, "w");
  if (f) {
    snprintf(g_log_dir, sizeof(g_log_dir), "%s", d1);
    snprintf(g_log_path, sizeof(g_log_path), "%s", d2);
  } else {
    snprintf(d2, sizeof(d2), "%s/latest.log", r);
    f = fopen(d2, "w");
    if (f) {
      snprintf(g_log_dir, sizeof(g_log_dir), "%s", r);
      snprintf(g_log_path, sizeof(g_log_path), "%s", d2);
    } else {
      f = fopen("sdmc:/vukiem_nx_latest.log", "w");
      snprintf(g_log_dir, sizeof(g_log_dir), "sdmc:");
      snprintf(g_log_path, sizeof(g_log_path), "sdmc:/vukiem_nx_latest.log");
    }
  }

  g_fp = f;
  g_bytes_written = 0;
  g_exit_logged = 0;
  atexit(atexit_handler);

  if (g_fp) {
    setvbuf(g_fp, NULL, _IOFBF, 16 * 1024);
  }
}

static const char *lvl_str(VkLogLevel lvl) {
  switch (lvl) {
    case VK_LOG_INFO:  return "INFO";
    case VK_LOG_WARN:  return "WARN";
    case VK_LOG_ERROR: return "ERROR";
    case VK_LOG_FATAL: return "FATAL";
    default:           return "INFO";
  }
}

static void emit_line(const char *formatted, int force_sync) {
  ensure_lock();
  mutexLock(&g_lock);

  ring_push_locked(formatted);

  if (g_fp) {
    if (g_bytes_written >= LOG_MAX_BYTES) {
      fclose(g_fp);
      g_fp = fopen(g_log_path, "w");
      g_bytes_written = 0;
      if (g_fp) {
        setvbuf(g_fp, NULL, _IOFBF, 16 * 1024);
        const char *hdr = "[0ms][WARN][log] latest.log rotated at 8MB limit\n";
        fputs(hdr, g_fp);
        g_bytes_written += strlen(hdr);
      }
    }
    if (g_fp) {
      size_t len = strlen(formatted);
      fputs(formatted, g_fp);
      if (len == 0 || formatted[len - 1] != '\n') fputc('\n', g_fp);
      uint64_t now = now_ns();
      if (force_sync) {
        fflush(g_fp);
        fsync(fileno(g_fp));
        g_last_sync_ns = now;
      } else if (now - g_last_sync_ns >= 4000000000ULL) {
        fflush(g_fp);
        g_last_sync_ns = now;
      }
      g_bytes_written += len + 1;
    }
  }

  if (g_nxlink) {
    fputs(formatted, stdout);
    size_t len = strlen(formatted);
    if (len == 0 || formatted[len - 1] != '\n') putchar('\n');
    fflush(stdout);
  }

  mutexUnlock(&g_lock);
}

void vk_log_write(VkLogLevel lvl, const char *mod, const char *fmt, ...) {
  char msg[1024];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(msg, sizeof(msg), fmt, ap);
  va_end(ap);

  char line[1280];
  snprintf(line, sizeof(line), "[%llums][%s][%s] %s",
           (unsigned long long)vk_log_uptime_ms(),
           lvl_str(lvl),
           mod ? mod : "core",
           msg);
  emit_line(line, lvl >= VK_LOG_WARN);
}

void vk_log_shutdown_ok(void) {
  g_exit_logged = 1;
  vk_log_write(VK_LOG_INFO, "main", "Exit OK (uptime=%llums)",
               (unsigned long long)vk_log_uptime_ms());
  debug_log_flush();
  ensure_lock();
  mutexLock(&g_lock);
  if (g_fp) {
    fsync(fileno(g_fp));
    fclose(g_fp);
    g_fp = NULL;
  }
  mutexUnlock(&g_lock);
}

void vk_log_dump_ring(void *file_ptr) {
  FILE *out = (FILE *)file_ptr;
  if (!out) return;
  unsigned start = (g_ring_count == RING_LINES) ? g_ring_head : 0;
  for (unsigned i = 0; i < g_ring_count; i++) {
    const char *s = g_ring[(start + i) % RING_LINES];
    fputs(s, out);
    size_t len = strlen(s);
    if (len == 0 || s[len - 1] != '\n') fputc('\n', out);
  }
}

size_t vk_log_dump_ring_buf(char *out, size_t cap) {
  if (!out || cap == 0) return 0;
  size_t pos = 0;
  unsigned cnt = g_ring_count;
  if (cnt > RING_LINES) cnt = RING_LINES;
  unsigned start = (cnt == RING_LINES) ? (g_ring_head % RING_LINES) : 0;
  for (unsigned i = 0; i < cnt && pos + 2 < cap; i++) {
    const char *s = g_ring[(start + i) % RING_LINES];
    size_t len = strnlen(s, RING_COLS - 1);
    if (pos + len + 1 >= cap) break;
    memcpy(out + pos, s, len);
    pos += len;
    if (len == 0 || out[pos - 1] != '\n') out[pos++] = '\n';
  }
  out[pos] = '\0';
  return pos;
}

void debug_log_flush(void) {
  ensure_lock();
  mutexLock(&g_lock);
  if (g_fp) {
    fflush(g_fp);
    fsync(fileno(g_fp));
  }
  mutexUnlock(&g_lock);
}

int debugPrintf(char *text, ...) {
  char msg[1024];
  va_list ap;
  va_start(ap, text);
  vsnprintf(msg, sizeof(msg), text, ap);
  va_end(ap);

  if (!g_verbose) {
    if ((!strncmp(msg, "dlsym", 5) || !strncmp(msg, "dlopen", 6)) && !g_vk_cfg.trace_dl)
      return 0;
  }

  char line[1280];
  snprintf(line, sizeof(line), "[%llums][INFO][shim] %s",
           (unsigned long long)vk_log_uptime_ms(), msg);
  emit_line(line, 0);
  return 0;
}

void install_bionic_tls(void *buf) {
  memset(buf, 0, BIONIC_TLS_SIZE);
  armSetTlsRw((uint8_t *)buf + BIONIC_TLS_TP_OFFSET);
}

void vk_set_main_tls(void *buf) { g_main_tls = buf; }
void vk_reassert_main_tls(void) { if (g_main_tls) install_bionic_tls(g_main_tls); }

int ret0(void) { return 0; }
int retm1(void) { return -1; }
