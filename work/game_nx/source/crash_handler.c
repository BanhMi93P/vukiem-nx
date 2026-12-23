/* crash_handler.c -- Switch user-mode exception handler & lock-free crash log writer. */
#include <switch.h>
#include <stdalign.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <time.h>
#include <unistd.h>

#include "so_util.h"
#include "debug_log.h"
#include "crash_handler.h"
#include "util.h"

alignas(16) u8 __nx_exception_stack[0x10000];
u64 __nx_exception_stack_size = sizeof(__nx_exception_stack);

static uintptr_t g_nro_base = 0;
static size_t    g_nro_size = 0;

static char g_crash_buf[32768];
static char g_crash_path[512];
static char g_crash_maps[2048];
static char g_b1[96];
static char g_b2[96];
static char g_summary[384];

void vk_crash_set_nro_base(uintptr_t base, size_t size) {
  g_nro_base = base;
  g_nro_size = size;
}

__attribute__((weak))
int crash_resolve_module(uintptr_t addr, char *name_out, size_t name_cap, uintptr_t *base_out) {
  (void)addr; (void)name_out; (void)name_cap; (void)base_out;
  return 0;
}

static int mem_readable(uintptr_t addr, size_t len) {
  if (!addr || addr < 0x1000) return 0;
  uintptr_t a = addr, end = addr + len;
  if (end < a) return 0;
  while (a < end) {
    MemoryInfo mi; u32 pi;
    if (R_FAILED(svcQueryMemory(&mi, &pi, a))) return 0;
    if (mi.type == MemType_Unmapped) return 0;
    if ((mi.perm & Perm_R) == 0) return 0;
    uintptr_t block_end = (uintptr_t)mi.addr + mi.size;
    if (block_end <= a) return 0;
    a = block_end;
  }
  return 1;
}

static const char *fmt_sym(uintptr_t v, char *buf, size_t cap) {
  char mod[64];
  uintptr_t base = 0;
  if (crash_resolve_module(v, mod, sizeof(mod), &base)) {
    snprintf(buf, cap, "%s + 0x%lx", mod, (unsigned long)(v - base));
    return buf;
  }
  if (g_nro_base && v >= g_nro_base && v < g_nro_base + g_nro_size) {
    snprintf(buf, cap, "vukiem_nx.nro + 0x%lx", (unsigned long)(v - g_nro_base));
    return buf;
  }
  snprintf(buf, cap, "0x%016lx", (unsigned long)v);
  return buf;
}

static void appendf(char *buf, size_t cap, size_t *pos, const char *fmt, ...) {
  if (!buf || !pos || *pos >= cap) return;
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(buf + *pos, cap - *pos, fmt, ap);
  va_end(ap);
  if (n > 0) {
    size_t add = (size_t)n;
    if (*pos + add >= cap) *pos = cap - 1;
    else *pos += add;
  }
}

static int open_crash_fd(char *out_path, size_t cap, uint64_t up_ms) {
  const char *dir = vk_log_dir();
  time_t t = time(NULL);
  struct tm tm_now;
  if (t > 100000 && localtime_r(&t, &tm_now)) {
    snprintf(out_path, cap, "%s/crash_%04d%02d%02d_%02d%02d%02d.log",
             dir, tm_now.tm_year + 1900, tm_now.tm_mon + 1, tm_now.tm_mday,
             tm_now.tm_hour, tm_now.tm_min, tm_now.tm_sec);
  } else {
    snprintf(out_path, cap, "%s/crash_%08llu.log", dir, (unsigned long long)up_ms);
  }
  int fd = open(out_path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
  if (fd < 0) {
    snprintf(out_path, cap, "sdmc:/crash_%08llu.log", (unsigned long long)up_ms);
    fd = open(out_path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
  }
  return fd;
}

void __libnx_exception_handler(ThreadExceptionDump *ctx) {
  static volatile int g_in_crash = 0;
  if (__atomic_exchange_n(&g_in_crash, 1, __ATOMIC_ACQ_REL) != 0) {
    for (;;) svcSleepThread(1000000000ULL);
  }

  uint64_t up_ms = vk_log_uptime_ms();
  u64 tid = 0;
  svcGetThreadId(&tid, CUR_THREAD_HANDLE);

  size_t pos = 0;
  const size_t cap = sizeof(g_crash_buf);

  appendf(g_crash_buf, cap, &pos, "=== VUKIEM_NX CRASH REPORT ===\n");
  appendf(g_crash_buf, cap, &pos, "Uptime: %llu ms  tid=0x%lx\n",
          (unsigned long long)up_ms, (unsigned long)tid);
  appendf(g_crash_buf, cap, &pos, "error_desc=0x%x  esr=0x%08x  far=0x%016lx  pstate=0x%08x\n",
          ctx->error_desc, ctx->esr, (unsigned long)ctx->far.x, ctx->pstate);
  appendf(g_crash_buf, cap, &pos, "PC: %s\n", fmt_sym(ctx->pc.x, g_b1, sizeof(g_b1)));
  appendf(g_crash_buf, cap, &pos, "LR: %s\n", fmt_sym(ctx->lr.x, g_b2, sizeof(g_b2)));
  appendf(g_crash_buf, cap, &pos, "SP: 0x%016lx  FP(X29): 0x%016lx\n\n",
          (unsigned long)ctx->sp.x, (unsigned long)ctx->fp.x);

  appendf(g_crash_buf, cap, &pos, "Registers:\n");
  for (int i = 0; i < 29; i++) {
    appendf(g_crash_buf, cap, &pos, "  X%-2d = 0x%016lx%s", i, (unsigned long)ctx->cpu_gprs[i].x,
            (i % 2 == 1) ? "\n" : "   ");
  }
  appendf(g_crash_buf, cap, &pos, "\n  X29 = 0x%016lx   X30 = 0x%016lx\n\n",
          (unsigned long)ctx->fp.x, (unsigned long)ctx->lr.x);

  uintptr_t pc_start = (ctx->pc.x >= 32) ? (ctx->pc.x - 32) : ctx->pc.x;
  if (mem_readable(pc_start, 64)) {
    appendf(g_crash_buf, cap, &pos, "Code bytes around PC (0x%016lx):\n ", (unsigned long)pc_start);
    const uint8_t *p = (const uint8_t *)pc_start;
    for (int i = 0; i < 64; i++) {
      appendf(g_crash_buf, cap, &pos, " %02x", p[i]);
      if ((i & 15) == 15) appendf(g_crash_buf, cap, &pos, "\n ");
    }
    appendf(g_crash_buf, cap, &pos, "\n");
  }

  appendf(g_crash_buf, cap, &pos, "Stack Trace (X29):\n");
  uintptr_t fp = (uintptr_t)ctx->fp.x;
  if (!fp || !mem_readable(fp, 16)) {
    appendf(g_crash_buf, cap, &pos, "  (cannot unwind - invalid FP)\n");
  } else {
    for (int d = 0; d < 20 && fp; d++) {
      if (!mem_readable(fp, 16)) break;
      uintptr_t next = ((uintptr_t *)fp)[0];
      uintptr_t ret  = ((uintptr_t *)fp)[1];
      if (!ret) break;
      appendf(g_crash_buf, cap, &pos, "  #%02d %s\n", d, fmt_sym(ret, g_b1, sizeof(g_b1)));
      if (next <= fp) break;
      fp = next;
    }
  }

  uintptr_t sp = (uintptr_t)ctx->sp.x;
  if (mem_readable(sp, 64 * 8)) {
    appendf(g_crash_buf, cap, &pos, "\nStack (64 words @ 0x%016lx):\n", (unsigned long)sp);
    const u64 *q = (const u64 *)sp;
    for (int i = 0; i < 64; i += 2) {
      appendf(g_crash_buf, cap, &pos, "  +%03x: %016lx (%s) | %016lx (%s)\n",
              i * 8,
              (unsigned long)q[i], fmt_sym(q[i], g_b1, sizeof(g_b1)),
              (unsigned long)q[i + 1], fmt_sym(q[i + 1], g_b2, sizeof(g_b2)));
    }
  }

  if (so_dump_maps(g_crash_maps, sizeof(g_crash_maps)) > 0) {
    appendf(g_crash_buf, cap, &pos, "\nLoaded .so Maps:\n%s\n", g_crash_maps);
  }

  appendf(g_crash_buf, cap, &pos, "\nLast Ring Buffer Log Lines:\n");
  if (pos < cap - 1) {
    pos += vk_log_dump_ring_buf(g_crash_buf + pos, cap - pos);
  }

  int fd = open_crash_fd(g_crash_path, sizeof(g_crash_path), up_ms);
  if (fd >= 0) {
    write(fd, g_crash_buf, pos);
    close(fd);
  }

  int slen = snprintf(g_summary, sizeof(g_summary),
                      "[%llums][FATAL][crash] Exception 0x%x tid=0x%lx PC=%s LR=%s FAR=0x%lx -> %s\n",
                      (unsigned long long)up_ms, ctx->error_desc, (unsigned long)tid,
                      fmt_sym(ctx->pc.x, g_b1, sizeof(g_b1)),
                      fmt_sym(ctx->lr.x, g_b2, sizeof(g_b2)),
                      (unsigned long)ctx->far.x, g_crash_path);
  if (slen > 0) {
    int lfd = open(vk_log_path(), O_WRONLY | O_CREAT | O_APPEND, 0666);
    if (lfd >= 0) {
      write(lfd, g_summary, (size_t)slen);
      close(lfd);
    }
  }
  fsdevCommitDevice("sdmc");

  svcBreak(BreakReason_Panic, 0, 0);
  for (;;) svcSleepThread(1000000000ULL);
}
