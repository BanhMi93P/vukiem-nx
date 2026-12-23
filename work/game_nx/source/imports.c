/* imports.c -- Complete 424-symbol import table for libMyGame.so + libfmodM.so */
#define _GNU_SOURCE

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <locale.h>
#include <malloc.h>
#include <math.h>
#include <pthread.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>
#include <wctype.h>
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <switch.h>

#include "config.h"
#include "util.h"
#include "debug_log.h"
#include "so_util.h"
#include "dl_emu.h"
#include "android_fs.h"
#include "nx_loopback.h"
#include "opensles.h"
#include "libc_shim.h"
#include "imports.h"

extern int *__errno(void);
volatile int g_vk_core_ready = 0;

/* Ctype function wrappers (avoid taking address of macros) */
#define VK_CT(n) static int vk_##n(int c) { return n(c); }
VK_CT(isalnum) VK_CT(isalpha) VK_CT(isgraph) VK_CT(islower)
VK_CT(isprint) VK_CT(isspace) VK_CT(isupper) VK_CT(isxdigit)
VK_CT(tolower) VK_CT(toupper)

/* OES buffer map resolved through eglGetProcAddress */
static void *vk_glMapBufferOES(GLenum target, GLenum access) {
  typedef void *(*fn_t)(GLenum, GLenum);
  static fn_t fn = NULL;
  if (!fn) fn = (fn_t)eglGetProcAddress("glMapBufferOES");
  return fn ? fn(target, access) : NULL;
}
static GLboolean vk_glUnmapBufferOES(GLenum target) {
  typedef GLboolean (*fn_t)(GLenum);
  static fn_t fn = NULL;
  if (!fn) fn = (fn_t)eglGetProcAddress("glUnmapBufferOES");
  return fn ? fn(target) : GL_FALSE;
}

/* EGL wrappers to enforce valid surface dimensions on switch-mesa */
static EGLBoolean vk_eglQuerySurface(EGLDisplay d, EGLSurface s, EGLint attr, EGLint *val) {
  EGLBoolean r = eglQuerySurface(d, s, attr, val);
  if (val) {
    if (attr == EGL_WIDTH  && *val <= 0) { *val = screen_width;  r = EGL_TRUE; }
    if (attr == EGL_HEIGHT && *val <= 0) { *val = screen_height; r = EGL_TRUE; }
  }
  return r;
}

/* Small POSIX/process/signal stubs */
static int ret0_i(void) { return 0; }
static int retm1_i(void) { return -1; }
static unsigned ret0_u(void) { return 0; }
static int vk_putchar(int c) { (void)c; return c; }
static int vk_puts(const char *s) {
  if (s) {
    if (strstr(s, "g_InitCore COMPLETED") && !g_vk_core_ready) {
      g_vk_core_ready = 1;
      vk_loopback_wake_all();
    }
    if (strstr(s, "LL_S_ENTERING_GAME")) {
      g_vk_rocker_active = 1;
    } else if (strstr(s, "[SCENE] Klogin_f_VN") || strstr(s, "[SCENE] KloginVN")) {
      g_vk_rocker_active = 0;
      g_vk_world_painted = 0;
    }
    if (!g_vk_cfg.verbose) {
      if (strstr(s, "Lua_Execute") ||
          !strncmp(s, "[SERVE-MOVE-AUDIT]", 18) ||
          !strncmp(s, "[TRACE]", 7)) {
        return 0;
      }
    }
    LOGI("stdout", "%s", s);
  }
  return 0;
}
static int vk_printf(const char *fmt, ...) {
  char buf[512]; va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof(buf), fmt ? fmt : "", ap); va_end(ap);
  if (strstr(buf, "g_InitCore COMPLETED") && !g_vk_core_ready) {
    g_vk_core_ready = 1;
    vk_loopback_wake_all();
  }
  if (strstr(buf, "[RENDER-PAINT]") || strstr(buf, "[HUD-READ]")) {
    g_vk_world_painted = 1;
  }
  if (strstr(buf, "[HUD-READ]") || strstr(buf, "LL_S_ENTERING_GAME")) {
    g_vk_rocker_active = 1;
  } else if (strstr(buf, "[SCENE] Klogin_f_VN") || strstr(buf, "[SCENE] KloginVN")) {
    g_vk_rocker_active = 0;
    g_vk_world_painted = 0;
  }
  if (!g_vk_cfg.verbose) {
    static int s_hud_logged = 0;
    if (!strncmp(buf, "[HUD-READ]", 10)) {
      if (s_hud_logged >= 2) return 0;
      s_hud_logged++;
    }
    if (!strncmp(buf, "[DEBUG]", 7) ||
        !strncmp(buf, "[LUA-INCLUDE-ERROR]", 19) ||
        !strncmp(buf, "[WARN] Item Index Out of Bounds", 31) ||
        !strncmp(buf, "[ATKMOVE]", 9) ||
        !strncmp(buf, "[ATKBTN]", 8) ||
        !strncmp(buf, "[LOAD-NPC-HEAD]", 15) ||
        !strncmp(buf, "[REGION-NPC]", 12) ||
        !strncmp(buf, "[OFFSET-", 8) ||
        !strncmp(buf, "[FRAME-ACTION]", 14) ||
        !strncmp(buf, "[SERVE-MOVE-", 12) ||
        !strncmp(buf, "[SPATIAL-", 9) ||
        !strncmp(buf, "[AF-SERVEMOVE]", 14) ||
        !strncmp(buf, "[FOLLOW]", 8) ||
        !strncmp(buf, "[VISUAL-COMPARE]", 16) ||
        !strncmp(buf, "[NPC-PAINT-CHECK]", 17) ||
        !strncmp(buf, "[NPC-TEMPLATE-DAMAGE]", 21) ||
        !strncmp(buf, "[NAME-RENDER-VN]", 16) ||
        !strncmp(buf, "[CM-", 4) ||
        !strncmp(buf, "[PCMD]", 6) ||
        !strncmp(buf, "[PDOING]", 8) ||
        !strncmp(buf, "[RELATION]", 10) ||
        !strncmp(buf, "[ENTITY-VISUAL-STATE", 20) ||
        !strncmp(buf, "[SERVE-MOVE-AUDIT]", 18) ||
        !strncmp(buf, "[TRACE]", 7) ||
        !strncmp(buf, "[S2C-53]", 8)) {
      return 0;
    }
  }
  LOGI("printf", "%s", buf); return 0;
}
static uint64_t fnv64_alpha(const uint8_t *rgba, size_t count) {
  uint64_t h = 1469598103934665603ULL;
  for (size_t i = 0; i < count; i++) {
    h ^= rgba[i * 4u + 3u];
    h *= 1099511628211ULL;
  }
  return h;
}

static void vk_glTexSubImage2D(GLenum target, GLint level, GLint xoff, GLint yoff,
                               GLsizei width, GLsizei height, GLenum format,
                               GLenum type, const void *pixels) {
  static int s_sub_logs = 0;
  if (s_sub_logs < 12) {
    GLint align = 0;
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &align);
    LOGI("gl", "glTexSubImage2D #%d (%d,%d %dx%d) fmt=0x%x type=0x%x align=%d",
         s_sub_logs, (int)xoff, (int)yoff, (int)width, (int)height,
         (unsigned)format, (unsigned)type, (int)align);
    s_sub_logs++;
  }
  glTexSubImage2D(target, level, xoff, yoff, width, height, format, type, pixels);
}

static void vk_glTexImage2D(GLenum target, GLint level, GLint internalformat,
                            GLsizei width, GLsizei height, GLint border,
                            GLenum format, GLenum type, const void *pixels) {
  if (pixels && format == GL_RGBA && type == GL_UNSIGNED_BYTE) {
    if (width == 511 && height == 2094) {
      uint64_t ah = fnv64_alpha((const uint8_t *)pixels, (size_t)width * (size_t)height);
      if (ah == 0xd6f4eda4b12386c2ULL) {
        size_t bytes = 511u * 2094u * 4u;
        uint8_t *patched = (uint8_t *)malloc(bytes);
        if (patched) {
          memcpy(patched, pixels, bytes);
          for (int y = 193; y < 193 + 66; y++) {
            memset(patched + ((size_t)y * 511u + 0u) * 4u, 0, 66u * 4u);
          }
          for (int y = 1763; y < 1763 + 134; y++) {
            memset(patched + ((size_t)y * 511u + 139u) * 4u, 0, 134u * 4u);
          }
          glTexImage2D(target, level, internalformat, width, height, border, format, type, patched);
          free(patched);
          g_vk_rocker_active = 1;
          LOGI("input", "Cleared virtual joystick rects in UiKgameWorld.png atlas (%dx%d)",
               (int)width, (int)height);
          return;
        }
      }
    }
    if (width == 152 && height == 152) {
      uint64_t ah = fnv64_alpha((const uint8_t *)pixels, (size_t)width * (size_t)height);
      if (ah == 0x191f4fd4d45cad80ULL || ah == 0xfa56e121823752fbULL) {
        void *blank = calloc(1, 152u * 152u * 4u);
        if (blank) {
          glTexImage2D(target, level, internalformat, width, height, border, format, type, blank);
          free(blank);
          LOGI("ui", "Hid top-left social icon %dx%d (alpha=0x%llx)",
               (int)width, (int)height, (unsigned long long)ah);
          return;
        }
      }
    }
    if ((width == 66 && height == 66) || (width == 134 && height == 134)) {
      uint64_t ah = fnv64_alpha((const uint8_t *)pixels, (size_t)width * (size_t)height);
      if ((width == 66 && ah == 0x9b8cc599b92dd046ULL) ||
          (width == 134 && ah == 0x6bbd317ffc5f5dfaULL)) {
        size_t bytes = (size_t)width * (size_t)height * 4u;
        void *blank = calloc(1, bytes);
        if (blank) {
          glTexImage2D(target, level, internalformat, width, height, border, format, type, blank);
          free(blank);
          g_vk_rocker_active = 1;
          LOGI("input", "Hid virtual joystick texture %dx%d (alpha=0x%llx); Left Joy-Con stick active",
               (int)width, (int)height, (unsigned long long)ah);
          return;
        }
      }
    }
  }
  glTexImage2D(target, level, internalformat, width, height, border, format, type, pixels);
}

static int vk_getpid(void) { return 1000; }
static int vk_getppid(void) { return 1; }
static int vk_fork(void) { errno = ENOSYS; return -1; }
static int vk_execl(const char *p, const char *a, ...) { (void)p; (void)a; errno = ENOSYS; return -1; }
static int vk_system(const char *cmd) {
  LOGW("sys", "system(%s) stubbed -> -1", cmd ? cmd : "null");
  errno = ENOSYS; return -1;
}
static int vk_waitpid(int pid, int *st, int opts) { (void)pid; (void)opts; if (st) *st = 0; errno = ECHILD; return -1; }
static int vk_kill(int pid, int sig) { (void)pid; (void)sig; return 0; }
static unsigned vk_alarm(unsigned sec) { (void)sec; return 0; }
static unsigned vk_sleep(unsigned sec) { svcSleepThread((u64)sec * 1000000000ULL); return 0; }
static int vk_mlock(const void *addr, size_t len) { (void)addr; (void)len; return 0; }
static int vk_fchown(int fd, int owner, int group) { (void)fd; (void)owner; (void)group; return 0; }
static int vk_fchmod(int fd, int mode) { (void)fd; (void)mode; return 0; }
static int vk_chmod(const char *p, int mode) { (void)p; (void)mode; return 0; }
static int vk_symlink(const char *a, const char *b) {
  (void)a;
  if (b) {
    char buf[ANDROID_PATH_MAX];
    const char *p = android_path(b, buf, sizeof(buf));
    if (p && android_is_virtual_symlink(b, p)) return 0;
  }
  errno = EPERM;
  return -1;
}
static long vk_readlink(const char *p, char *b, size_t n) {
  if (p && b && n > 0) {
    char mbuf[ANDROID_PATH_MAX], tbuf[ANDROID_PATH_MAX];
    const char *mapped = android_path(p, mbuf, sizeof(mbuf));
    if (mapped && android_virtual_symlink_target(p, mapped, tbuf, sizeof(tbuf))) {
      size_t len = strlen(tbuf);
      if (len > n) len = n;
      memcpy(b, tbuf, len);
      static volatile int rl_cnt = 0;
      if (__atomic_fetch_add(&rl_cnt, 1, __ATOMIC_RELAXED) < 8) {
        LOGI("fs", "readlink virtual symlink %s -> %s", p, tbuf);
      }
      return (long)len;
    }
  }
  errno = EINVAL;
  return -1;
}
static int vk_dup2(int a, int b) { (void)a; return b; }
static int vk_utimes(const char *p, const void *t) { (void)p; (void)t; return 0; }
static int vk_fsync(int fd) {
  if (libc_is_dir_fd(fd)) {
    fsdevCommitDevice("sdmc");
    return 0;
  }
  int r = fsync(fd);
  fsdevCommitDevice("sdmc");
  if (r < 0) {
    LOGW("io", "fsync(fd=%d) rc=%d errno=%d -> 0", fd, r, errno);
  }
  return 0;
}
static int vk_ftruncate(int fd, long len) {
  int r = ftruncate(fd, (off_t)len);
  if (r < 0 || libc_is_savedb_fd(fd)) {
    static volatile int ft_cnt = 0;
    if (r < 0 || __atomic_fetch_add(&ft_cnt, 1, __ATOMIC_RELAXED) < 12) {
      LOGI("savedb", "ftruncate(fd=%d, len=%ld) -> %d errno=%d", fd, len, r, r < 0 ? errno : 0);
    }
  }
  return r;
}
static int vk_prctl(int opt, ...) { (void)opt; return 0; }
static int vk_tcgetattr(int fd, void *t) { (void)fd; if (t) memset(t, 0, 60); return 0; }
static int vk_tcsetattr(int fd, int opt, const void *t) { (void)fd; (void)opt; (void)t; return 0; }
static int vk_sigaction(int s, const void *a, void *o) { (void)s; (void)a; (void)o; return 0; }
static void *vk_signal(int s, void *h) { (void)s; (void)h; return NULL; }
static int vk_sigsetjmp(jmp_buf env, int savemask) { (void)savemask; return setjmp(env); }
static void vk_siglongjmp(jmp_buf env, int val) { longjmp(env, val); }
static void vk__exit(int code) { (void)code; exit(0); }

static int vk_ioctl(int fd, unsigned long req, ...) {
  if (vk_loopback_is_fd(fd)) {
    va_list va; va_start(va, req);
    void *arg = va_arg(va, void *);
    va_end(va);
    return vk_net_ioctl(fd, req, arg);
  }
  return -1;
}

static int vk_fcntl(int fd, int cmd, ...) {
  if (vk_loopback_is_fd(fd)) {
    va_list va; va_start(va, cmd);
    long arg = va_arg(va, long);
    va_end(va);
    return vk_net_fcntl(fd, cmd, arg);
  }
  if (cmd == 3) { /* F_GETFL */
    return libc_is_write_fd(fd) ? 2 : 0;
  }
  if (cmd == 5) { /* Linux ARM64 F_GETLK */
    va_list va; va_start(va, cmd);
    short *fl = va_arg(va, short *);
    va_end(va);
    if (fl) *fl = 2; /* F_UNLCK */
  }
  return 0;
}

static const char *vk_gai_strerror(int e) { (void)e; return "network error"; }

static int vk_open_2(const char *path, int oflag) {
  return open_fake(path, oflag);
}

static void vk_sincos(double x, double *s, double *c) {
  if (s) *s = sin(x);
  if (c) *c = cos(x);
}

DynLibFunction vk_imports[] = {
  /* --- Android Log / C++ ABI / Stack --- */
  { "__android_log_assert", (uintptr_t)&__android_log_assert_fake },
  { "__android_log_print", (uintptr_t)&__android_log_print_fake },
  { "android_set_abort_message", (uintptr_t)&android_set_abort_message_fake },
  { "__cxa_atexit", (uintptr_t)&__cxa_atexit_fake },
  { "__cxa_finalize", (uintptr_t)&__cxa_finalize_fake },
  { "__register_atfork", (uintptr_t)&__register_atfork_fake },
  { "__stack_chk_fail", (uintptr_t)&__stack_chk_fail_fake },
  { "__errno", (uintptr_t)&__errno },

  /* --- Fortify --- */
  { "__FD_CLR_chk", (uintptr_t)&__FD_CLR_chk_fake },
  { "__FD_ISSET_chk", (uintptr_t)&__FD_ISSET_chk_fake },
  { "__FD_SET_chk", (uintptr_t)&__FD_SET_chk_fake },
  { "__fread_chk", (uintptr_t)&__fread_chk_fake },
  { "__fwrite_chk", (uintptr_t)&__fwrite_chk_fake },
  { "__memcpy_chk", (uintptr_t)&__memcpy_chk_fake },
  { "__memmove_chk", (uintptr_t)&__memmove_chk_fake },
  { "__memset_chk", (uintptr_t)&__memset_chk_fake },
  { "__read_chk", (uintptr_t)&__read_chk_fake },
  { "__strcat_chk", (uintptr_t)&__strcat_chk_fake },
  { "__strchr_chk", (uintptr_t)&__strchr_chk_fake },
  { "__strcpy_chk", (uintptr_t)&__strcpy_chk_fake },
  { "__strlen_chk", (uintptr_t)&__strlen_chk_fake },
  { "__strncpy_chk", (uintptr_t)&__strncpy_chk_fake },
  { "__strncpy_chk2", (uintptr_t)&__strncpy_chk2_fake },
  { "__strrchr_chk", (uintptr_t)&__strrchr_chk_fake },
  { "__vsnprintf_chk", (uintptr_t)&__vsnprintf_chk_fake },
  { "__vsprintf_chk", (uintptr_t)&__vsprintf_chk_fake },

  /* --- Bionic Misc --- */
  { "__system_property_get", (uintptr_t)&__system_property_get_fake },
  { "_ctype_", (uintptr_t)&z_ctype_ptr },
  { "_exit", (uintptr_t)&vk__exit },
  { "abort", (uintptr_t)&abort },
  { "exit", (uintptr_t)&exit },
  { "getauxval", (uintptr_t)&getauxval_fake },
  { "getentropy", (uintptr_t)&getentropy_fake },
  { "syscall", (uintptr_t)&syscall_fake },
  { "sysconf", (uintptr_t)&sysconf_fake },
  { "openlog", (uintptr_t)&ret0_i },
  { "closelog", (uintptr_t)&ret0_i },
  { "syslog", (uintptr_t)&ret0_i },

  /* --- Dynamic Linker --- */
  { "dl_iterate_phdr", (uintptr_t)&so_dl_iterate_phdr },
  { "dlopen", (uintptr_t)&dlopen_fake },
  { "dlsym", (uintptr_t)&dlsym_fake },
  { "dlclose", (uintptr_t)&dlclose_fake },
  { "dlerror", (uintptr_t)&dlerror_fake },

  /* --- Memory --- */
  { "malloc", (uintptr_t)&malloc },
  { "calloc", (uintptr_t)&calloc },
  { "realloc", (uintptr_t)&realloc },
  { "free", (uintptr_t)&free },
  { "memalign", (uintptr_t)&memalign },
  { "posix_memalign", (uintptr_t)&posix_memalign_fake },
  { "mmap", (uintptr_t)&mmap_fake },
  { "munmap", (uintptr_t)&munmap_fake },
  { "mprotect", (uintptr_t)&mprotect_fake },
  { "mremap", (uintptr_t)&mremap_fake },
  { "madvise", (uintptr_t)&madvise_fake },
  { "mlock", (uintptr_t)&vk_mlock },

  /* --- Stdio --- */
  { "__sF", (uintptr_t)&fake_sF },
  { "stdin", (uintptr_t)&fake_stdin_ptr },
  { "stdout", (uintptr_t)&fake_stdout_ptr },
  { "stderr", (uintptr_t)&fake_stderr_ptr },
  { "clearerr", (uintptr_t)&clearerr },
  { "fclose", (uintptr_t)&fclose_fake },
  { "fdopen", (uintptr_t)&fdopen },
  { "feof", (uintptr_t)&feof_fake },
  { "ferror", (uintptr_t)&ferror_fake },
  { "fflush", (uintptr_t)&fflush_fake },
  { "fgetc", (uintptr_t)&fgetc_fake },
  { "fgets", (uintptr_t)&fgets_fake },
  { "fileno", (uintptr_t)&fileno_fake },
  { "fopen", (uintptr_t)&fopen_fake },
  { "fprintf", (uintptr_t)&fprintf_fake },
  { "fputc", (uintptr_t)&fputc_fake },
  { "fputs", (uintptr_t)&fputs_fake },
  { "fread", (uintptr_t)&fread_fake },
  { "freopen", (uintptr_t)&freopen_fake },
  { "fscanf", (uintptr_t)&fscanf },
  { "fseek", (uintptr_t)&fseek_fake },
  { "fseeko", (uintptr_t)&fseek_fake },
  { "ftell", (uintptr_t)&ftell_fake },
  { "ftello", (uintptr_t)&ftell_fake },
  { "fwrite", (uintptr_t)&fwrite_fake },
  { "getc", (uintptr_t)&getc_fake },
  { "printf", (uintptr_t)&vk_printf },
  { "putchar", (uintptr_t)&vk_putchar },
  { "puts", (uintptr_t)&vk_puts },
  { "setbuf", (uintptr_t)&setbuf },
  { "snprintf", (uintptr_t)&snprintf },
  { "sprintf", (uintptr_t)&sprintf },
  { "sscanf", (uintptr_t)&sscanf },
  { "tmpnam", (uintptr_t)&tmpnam_fake },
  { "ungetc", (uintptr_t)&ungetc_fake },
  { "vasprintf", (uintptr_t)&vasprintf },
  { "vfprintf", (uintptr_t)&vfprintf_fake },
  { "vsnprintf", (uintptr_t)&vsnprintf },
  { "vsscanf", (uintptr_t)&vsscanf },

  /* --- POSIX Filesystem / Process --- */
  { "access", (uintptr_t)&access_impl },
  { "chdir", (uintptr_t)&chdir },
  { "chmod", (uintptr_t)&vk_chmod },
  { "close", (uintptr_t)&close_fake },
  { "closedir", (uintptr_t)&closedir },
  { "dup2", (uintptr_t)&vk_dup2 },
  { "execl", (uintptr_t)&vk_execl },
  { "fchmod", (uintptr_t)&vk_fchmod },
  { "fchown", (uintptr_t)&vk_fchown },
  { "fcntl", (uintptr_t)&vk_fcntl },
  { "fork", (uintptr_t)&vk_fork },
  { "fstat", (uintptr_t)&fstat_fake },
  { "fsync", (uintptr_t)&vk_fsync },
  { "ftruncate", (uintptr_t)&vk_ftruncate },
  { "getcwd", (uintptr_t)&getcwd_fake },
  { "getenv", (uintptr_t)&getenv_fake },
  { "geteuid", (uintptr_t)&ret0_u },
  { "getpid", (uintptr_t)&vk_getpid },
  { "getppid", (uintptr_t)&vk_getppid },
  { "getpwuid_r", (uintptr_t)&getpwuid_r_fake },
  { "ioctl", (uintptr_t)&vk_ioctl },
  { "kill", (uintptr_t)&vk_kill },
  { "lseek", (uintptr_t)&z_lseek },
  { "lstat", (uintptr_t)&lstat_fake },
  { "mkdir", (uintptr_t)&mkdir_fake },
  { "open", (uintptr_t)&open_fake },
  { "__open_2", (uintptr_t)&vk_open_2 },
  { "opendir", (uintptr_t)&opendir_fake },
  { "prctl", (uintptr_t)&vk_prctl },
  { "pread", (uintptr_t)&pread_impl },
  { "pwrite", (uintptr_t)&pwrite_impl },
  { "read", (uintptr_t)&read_fake },
  { "readdir", (uintptr_t)&readdir_fake },
  { "readlink", (uintptr_t)&vk_readlink },
  { "realpath", (uintptr_t)&realpath_fake },
  { "remove", (uintptr_t)&remove_fake },
  { "rename", (uintptr_t)&rename_fake },
  { "rmdir", (uintptr_t)&rmdir_fake },
  { "setenv", (uintptr_t)&setenv },
  { "stat", (uintptr_t)&stat_fake },
  { "symlink", (uintptr_t)&vk_symlink },
  { "system", (uintptr_t)&vk_system },
  { "tcgetattr", (uintptr_t)&vk_tcgetattr },
  { "tcsetattr", (uintptr_t)&vk_tcsetattr },
  { "unlink", (uintptr_t)&unlink_fake },
  { "utimes", (uintptr_t)&vk_utimes },
  { "waitpid", (uintptr_t)&vk_waitpid },
  { "write", (uintptr_t)&write_fake },

  /* --- Strings / Ctype / Locale / Wide / Math / Time --- */
  { "atof", (uintptr_t)&atof },
  { "atoi", (uintptr_t)&atoi },
  { "atol", (uintptr_t)&atol },
  { "basename", (uintptr_t)&z_basename },
  { "bsearch", (uintptr_t)&bsearch },
  { "isalnum", (uintptr_t)&vk_isalnum },
  { "isalpha", (uintptr_t)&vk_isalpha },
  { "isdigit_l", (uintptr_t)&z_isdigit_l },
  { "isgraph", (uintptr_t)&vk_isgraph },
  { "islower", (uintptr_t)&vk_islower },
  { "islower_l", (uintptr_t)&z_islower_l },
  { "isprint", (uintptr_t)&vk_isprint },
  { "isspace", (uintptr_t)&vk_isspace },
  { "isupper", (uintptr_t)&vk_isupper },
  { "isupper_l", (uintptr_t)&z_isupper_l },
  { "iswlower_l", (uintptr_t)&z_iswlower_l },
  { "isxdigit", (uintptr_t)&vk_isxdigit },
  { "isxdigit_l", (uintptr_t)&z_isxdigit_l },
  { "tolower", (uintptr_t)&vk_tolower },
  { "toupper", (uintptr_t)&vk_toupper },
  { "memchr", (uintptr_t)&memchr },
  { "memcmp", (uintptr_t)&memcmp },
  { "memcpy", (uintptr_t)&memcpy },
  { "memmove", (uintptr_t)&memmove },
  { "memrchr", (uintptr_t)&z_memrchr },
  { "memset", (uintptr_t)&memset },
  { "qsort", (uintptr_t)&qsort },
  { "rand", (uintptr_t)&rand },
  { "srand", (uintptr_t)&srand },
  { "strcat", (uintptr_t)&strcat },
  { "strcasecmp", (uintptr_t)&z_strcasecmp },
  { "strchr", (uintptr_t)&z_strchr },
  { "strcmp", (uintptr_t)&z_strcmp },
  { "strcoll", (uintptr_t)&strcoll },
  { "strcpy", (uintptr_t)&strcpy },
  { "strcspn", (uintptr_t)&strcspn },
  { "strdup", (uintptr_t)&strdup },
  { "strerror", (uintptr_t)&strerror },
  { "strerror_r", (uintptr_t)&strerror_r_fake },
  { "strlen", (uintptr_t)&z_strlen },
  { "strncasecmp", (uintptr_t)&z_strncasecmp },
  { "strncmp", (uintptr_t)&z_strncmp },
  { "strncpy", (uintptr_t)&strncpy },
  { "strnlen", (uintptr_t)&strnlen },
  { "strpbrk", (uintptr_t)&strpbrk },
  { "strrchr", (uintptr_t)&z_strrchr },
  { "strspn", (uintptr_t)&strspn },
  { "strstr", (uintptr_t)&z_strstr },
  { "strtod", (uintptr_t)&strtod },
  { "strtof", (uintptr_t)&strtof },
  { "strtok_r", (uintptr_t)&strtok_r },
  { "strtol", (uintptr_t)&strtol },
  { "strtold_l", (uintptr_t)&strtold_l_fake },
  { "strtoll", (uintptr_t)&strtoll },
  { "strtoll_l", (uintptr_t)&strtoll_l_fake },
  { "strtoul", (uintptr_t)&strtoul },
  { "strtoull_l", (uintptr_t)&strtoull_l_fake },
  { "freelocale", (uintptr_t)&freelocale_fake },
  { "newlocale", (uintptr_t)&newlocale_fake },
  { "setlocale", (uintptr_t)&setlocale },
  { "uselocale", (uintptr_t)&uselocale_fake },
  { "mbrlen", (uintptr_t)&mbrlen },
  { "mbrtowc", (uintptr_t)&mbrtowc },
  { "mbsnrtowcs", (uintptr_t)&z_mbsnrtowcs },
  { "mbsrtowcs", (uintptr_t)&mbsrtowcs },
  { "mbtowc", (uintptr_t)&mbtowc },
  { "wcrtomb", (uintptr_t)&wcrtomb },
  { "wcslen", (uintptr_t)&wcslen },
  { "wcsnrtombs", (uintptr_t)&z_wcsnrtombs },
  { "wmemcpy", (uintptr_t)&wmemcpy },
  { "wmemmove", (uintptr_t)&wmemmove },
  { "wmemset", (uintptr_t)&wmemset },

  /* --- Math --- */
  { "acos", (uintptr_t)&acos },   { "acosf", (uintptr_t)&acosf },
  { "asin", (uintptr_t)&asin },   { "asinf", (uintptr_t)&asinf },
  { "atan", (uintptr_t)&atan },   { "atan2", (uintptr_t)&atan2 },
  { "atan2f", (uintptr_t)&atan2f },
  { "cos", (uintptr_t)&cos },     { "cosf", (uintptr_t)&cosf },
  { "exp", (uintptr_t)&exp },
  { "fmod", (uintptr_t)&fmod },   { "fmodf", (uintptr_t)&fmodf },
  { "frexp", (uintptr_t)&frexp }, { "frexpf", (uintptr_t)&frexpf },
  { "ldexp", (uintptr_t)&ldexp }, { "ldexpf", (uintptr_t)&ldexpf },
  { "log", (uintptr_t)&log },     { "log10", (uintptr_t)&log10 },
  { "log10f", (uintptr_t)&log10f },
  { "pow", (uintptr_t)&pow },     { "powf", (uintptr_t)&powf },
  { "sin", (uintptr_t)&sin },     { "sincos", (uintptr_t)&vk_sincos }, { "sincosf", (uintptr_t)&sincosf_fake },
  { "sinf", (uintptr_t)&sinf },   { "sqrt", (uintptr_t)&sqrt },
  { "tan", (uintptr_t)&tan },     { "tanf", (uintptr_t)&tanf },

  /* --- Time & Signals --- */
  { "alarm", (uintptr_t)&vk_alarm },
  { "clock", (uintptr_t)&clock },
  { "clock_gettime", (uintptr_t)&clock_gettime_fake },
  { "ctime", (uintptr_t)&ctime },
  { "difftime", (uintptr_t)&difftime },
  { "gettimeofday", (uintptr_t)&gettimeofday },
  { "gmtime_r", (uintptr_t)&gmtime_r },
  { "localtime", (uintptr_t)&localtime },
  { "localtime_r", (uintptr_t)&localtime_r },
  { "mktime", (uintptr_t)&mktime },
  { "nanosleep", (uintptr_t)&nanosleep },
  { "sleep", (uintptr_t)&vk_sleep },
  { "strftime", (uintptr_t)&strftime },
  { "strftime_l", (uintptr_t)&strftime_l_fake },
  { "time", (uintptr_t)&time },
  { "usleep", (uintptr_t)&usleep },
  { "longjmp", (uintptr_t)&longjmp },
  { "setjmp", (uintptr_t)&setjmp },
  { "sigaction", (uintptr_t)&vk_sigaction },
  { "sigaddset", (uintptr_t)&ret0_i },
  { "sigdelset", (uintptr_t)&ret0_i },
  { "sigemptyset", (uintptr_t)&ret0_i },
  { "sigfillset", (uintptr_t)&ret0_i },
  { "siglongjmp", (uintptr_t)&vk_siglongjmp },
  { "signal", (uintptr_t)&vk_signal },
  { "sigprocmask", (uintptr_t)&pthread_sigmask_fake },
  { "sigsetjmp", (uintptr_t)&vk_sigsetjmp },

  /* --- Network (In-process Virtual Loopback 127.0.0.1) --- */
  { "accept", (uintptr_t)&vk_net_accept },
  { "bind", (uintptr_t)&vk_net_bind },
  { "connect", (uintptr_t)&vk_net_connect },
  { "freeaddrinfo", (uintptr_t)&vk_net_freeaddrinfo },
  { "gai_strerror", (uintptr_t)&vk_gai_strerror },
  { "getaddrinfo", (uintptr_t)&vk_net_getaddrinfo },
  { "gethostbyname", (uintptr_t)&vk_net_gethostbyname },
  { "gethostname", (uintptr_t)&vk_net_gethostname },
  { "getnameinfo", (uintptr_t)&vk_net_getnameinfo },
  { "getpeername", (uintptr_t)&vk_net_getpeername },
  { "getsockname", (uintptr_t)&vk_net_getsockname },
  { "getsockopt", (uintptr_t)&vk_net_getsockopt },
  { "if_nametoindex", (uintptr_t)&vk_net_if_nametoindex },
  { "inet_addr", (uintptr_t)&vk_net_inet_addr },
  { "inet_ntoa", (uintptr_t)&vk_net_inet_ntoa },
  { "inet_ntop", (uintptr_t)&vk_net_inet_ntop },
  { "inet_pton", (uintptr_t)&vk_net_inet_pton },
  { "listen", (uintptr_t)&vk_net_listen },
  { "poll", (uintptr_t)&vk_net_poll },
  { "recv", (uintptr_t)&vk_net_recv },
  { "recvfrom", (uintptr_t)&vk_net_recvfrom },
  { "select", (uintptr_t)&vk_net_select },
  { "send", (uintptr_t)&vk_net_send },
  { "sendto", (uintptr_t)&vk_net_sendto },
  { "setsockopt", (uintptr_t)&vk_net_setsockopt },
  { "shutdown", (uintptr_t)&vk_net_shutdown },
  { "socket", (uintptr_t)&vk_net_socket },
  { "socketpair", (uintptr_t)&vk_net_socketpair },

  /* --- Pthread --- */
  { "pthread_attr_destroy", (uintptr_t)&pthread_attr_destroy_fake },
  { "pthread_attr_init", (uintptr_t)&pthread_attr_init_fake },
  { "pthread_attr_setdetachstate", (uintptr_t)&pthread_attr_setdetachstate_fake },
  { "pthread_attr_setstacksize", (uintptr_t)&pthread_attr_setstacksize_fake },
  { "pthread_cond_broadcast", (uintptr_t)&pthread_cond_broadcast_fake },
  { "pthread_cond_destroy", (uintptr_t)&pthread_cond_destroy_fake },
  { "pthread_cond_init", (uintptr_t)&pthread_cond_init_fake },
  { "pthread_cond_signal", (uintptr_t)&pthread_cond_signal_fake },
  { "pthread_cond_timedwait", (uintptr_t)&pthread_cond_timedwait_fake },
  { "pthread_cond_wait", (uintptr_t)&pthread_cond_wait_fake },
  { "pthread_create", (uintptr_t)&pthread_create_fake },
  { "pthread_detach", (uintptr_t)&pthread_detach_fake },
  { "pthread_equal", (uintptr_t)&pthread_equal },
  { "pthread_exit", (uintptr_t)&pthread_exit_fake },
  { "pthread_getspecific", (uintptr_t)&pthread_getspecific_fake },
  { "pthread_join", (uintptr_t)&pthread_join_fake },
  { "pthread_key_create", (uintptr_t)&pthread_key_create_fake },
  { "pthread_key_delete", (uintptr_t)&pthread_key_delete_fake },
  { "pthread_mutex_destroy", (uintptr_t)&pthread_mutex_destroy_fake },
  { "pthread_mutex_init", (uintptr_t)&pthread_mutex_init_fake },
  { "pthread_mutex_lock", (uintptr_t)&pthread_mutex_lock_fake },
  { "pthread_mutex_trylock", (uintptr_t)&pthread_mutex_trylock_fake },
  { "pthread_mutex_unlock", (uintptr_t)&pthread_mutex_unlock_fake },
  { "pthread_mutexattr_destroy", (uintptr_t)&ret0_i },
  { "pthread_mutexattr_init", (uintptr_t)&pthread_mutexattr_init_fake },
  { "pthread_mutexattr_settype", (uintptr_t)&pthread_mutexattr_settype_fake },
  { "pthread_once", (uintptr_t)&pthread_once_fake },
  { "pthread_rwlock_destroy", (uintptr_t)&pthread_rwlock_destroy_fake },
  { "pthread_rwlock_init", (uintptr_t)&pthread_rwlock_init_fake },
  { "pthread_rwlock_rdlock", (uintptr_t)&pthread_rwlock_rdlock_fake },
  { "pthread_rwlock_unlock", (uintptr_t)&pthread_rwlock_unlock_fake },
  { "pthread_rwlock_wrlock", (uintptr_t)&pthread_rwlock_wrlock_fake },
  { "pthread_self", (uintptr_t)&pthread_self },
  { "pthread_setspecific", (uintptr_t)&pthread_setspecific_fake },
  { "pthread_sigmask", (uintptr_t)&pthread_sigmask_fake },

  /* --- Android AAssetManager --- */
  { "AAssetManager_fromJava", (uintptr_t)&AAssetManager_fromJava },
  { "AAssetManager_open", (uintptr_t)&AAssetManager_open },
  { "AAsset_read", (uintptr_t)&AAsset_read },
  { "AAsset_getLength", (uintptr_t)&AAsset_getLength },
  { "AAsset_close", (uintptr_t)&AAsset_close },
  { "AAsset_openFileDescriptor", (uintptr_t)&AAsset_openFileDescriptor },
  { "AAssetManager_openDir", (uintptr_t)&AAssetManager_openDir },
  { "AAssetDir_getNextFileName", (uintptr_t)&AAssetDir_getNextFileName },
  { "AAssetDir_close", (uintptr_t)&AAssetDir_close },

  /* --- OpenSL ES --- */
  { "slCreateEngine", (uintptr_t)&slCreateEngine },
  { "SL_IID_ANDROIDSIMPLEBUFFERQUEUE", (uintptr_t)&SL_IID_ANDROIDSIMPLEBUFFERQUEUE },
  { "SL_IID_ENGINE", (uintptr_t)&SL_IID_ENGINE },
  { "SL_IID_METADATAEXTRACTION", (uintptr_t)&SL_IID_METADATAEXTRACTION },
  { "SL_IID_PLAY", (uintptr_t)&SL_IID_PLAY },
  { "SL_IID_PREFETCHSTATUS", (uintptr_t)&SL_IID_PREFETCHSTATUS },
  { "SL_IID_SEEK", (uintptr_t)&SL_IID_SEEK },
  { "SL_IID_VOLUME", (uintptr_t)&SL_IID_VOLUME },

  /* --- EGL / GLES2 (switch-mesa) --- */
  { "eglGetProcAddress", (uintptr_t)&eglGetProcAddress },
  { "eglQuerySurface", (uintptr_t)&vk_eglQuerySurface },
  { "glActiveTexture", (uintptr_t)&glActiveTexture },
  { "glAttachShader", (uintptr_t)&glAttachShader },
  { "glBindAttribLocation", (uintptr_t)&glBindAttribLocation },
  { "glBindBuffer", (uintptr_t)&glBindBuffer },
  { "glBindFramebuffer", (uintptr_t)&glBindFramebuffer },
  { "glBindTexture", (uintptr_t)&glBindTexture },
  { "glBlendFunc", (uintptr_t)&glBlendFunc },
  { "glBufferData", (uintptr_t)&glBufferData },
  { "glBufferSubData", (uintptr_t)&glBufferSubData },
  { "glCheckFramebufferStatus", (uintptr_t)&glCheckFramebufferStatus },
  { "glClear", (uintptr_t)&glClear },
  { "glClearColor", (uintptr_t)&glClearColor },
  { "glClearDepthf", (uintptr_t)&glClearDepthf },
  { "glClearStencil", (uintptr_t)&glClearStencil },
  { "glCompileShader", (uintptr_t)&glCompileShader },
  { "glCompressedTexImage2D", (uintptr_t)&glCompressedTexImage2D },
  { "glCreateProgram", (uintptr_t)&glCreateProgram },
  { "glCreateShader", (uintptr_t)&glCreateShader },
  { "glCullFace", (uintptr_t)&glCullFace },
  { "glDeleteBuffers", (uintptr_t)&glDeleteBuffers },
  { "glDeleteProgram", (uintptr_t)&glDeleteProgram },
  { "glDeleteShader", (uintptr_t)&glDeleteShader },
  { "glDeleteTextures", (uintptr_t)&glDeleteTextures },
  { "glDepthFunc", (uintptr_t)&glDepthFunc },
  { "glDepthMask", (uintptr_t)&glDepthMask },
  { "glDisable", (uintptr_t)&glDisable },
  { "glDisableVertexAttribArray", (uintptr_t)&glDisableVertexAttribArray },
  { "glDrawArrays", (uintptr_t)&glDrawArrays },
  { "glDrawElements", (uintptr_t)&glDrawElements },
  { "glEnable", (uintptr_t)&glEnable },
  { "glEnableVertexAttribArray", (uintptr_t)&glEnableVertexAttribArray },
  { "glFramebufferRenderbuffer", (uintptr_t)&glFramebufferRenderbuffer },
  { "glFramebufferTexture2D", (uintptr_t)&glFramebufferTexture2D },
  { "glFrontFace", (uintptr_t)&glFrontFace },
  { "glGenBuffers", (uintptr_t)&glGenBuffers },
  { "glGenTextures", (uintptr_t)&glGenTextures },
  { "glGenerateMipmap", (uintptr_t)&glGenerateMipmap },
  { "glGetActiveAttrib", (uintptr_t)&glGetActiveAttrib },
  { "glGetActiveUniform", (uintptr_t)&glGetActiveUniform },
  { "glGetAttribLocation", (uintptr_t)&glGetAttribLocation },
  { "glGetBooleanv", (uintptr_t)&glGetBooleanv },
  { "glGetError", (uintptr_t)&glGetError },
  { "glGetFloatv", (uintptr_t)&glGetFloatv },
  { "glGetIntegerv", (uintptr_t)&glGetIntegerv },
  { "glGetProgramInfoLog", (uintptr_t)&glGetProgramInfoLog },
  { "glGetProgramiv", (uintptr_t)&glGetProgramiv },
  { "glGetShaderSource", (uintptr_t)&glGetShaderSource },
  { "glGetShaderiv", (uintptr_t)&glGetShaderiv },
  { "glGetString", (uintptr_t)&glGetString },
  { "glGetUniformLocation", (uintptr_t)&glGetUniformLocation },
  { "glIsEnabled", (uintptr_t)&glIsEnabled },
  { "glLineWidth", (uintptr_t)&glLineWidth },
  { "glLinkProgram", (uintptr_t)&glLinkProgram },
  { "glMapBufferOES", (uintptr_t)&vk_glMapBufferOES },
  { "glPixelStorei", (uintptr_t)&glPixelStorei },
  { "glScissor", (uintptr_t)&glScissor },
  { "glShaderSource", (uintptr_t)&glShaderSource },
  { "glStencilFunc", (uintptr_t)&glStencilFunc },
  { "glStencilMask", (uintptr_t)&glStencilMask },
  { "glStencilOp", (uintptr_t)&glStencilOp },
  { "glTexImage2D", (uintptr_t)&vk_glTexImage2D },
  { "glTexParameteri", (uintptr_t)&glTexParameteri },
  { "glTexSubImage2D", (uintptr_t)&vk_glTexSubImage2D },
  { "glUniform1f", (uintptr_t)&glUniform1f },
  { "glUniform1fv", (uintptr_t)&glUniform1fv },
  { "glUniform1i", (uintptr_t)&glUniform1i },
  { "glUniform2f", (uintptr_t)&glUniform2f },
  { "glUniform2fv", (uintptr_t)&glUniform2fv },
  { "glUniform3f", (uintptr_t)&glUniform3f },
  { "glUniform3fv", (uintptr_t)&glUniform3fv },
  { "glUniform4f", (uintptr_t)&glUniform4f },
  { "glUniform4fv", (uintptr_t)&glUniform4fv },
  { "glUniformMatrix3fv", (uintptr_t)&glUniformMatrix3fv },
  { "glUniformMatrix4fv", (uintptr_t)&glUniformMatrix4fv },
  { "glUnmapBufferOES", (uintptr_t)&vk_glUnmapBufferOES },
  { "glUseProgram", (uintptr_t)&glUseProgram },
  { "glVertexAttribPointer", (uintptr_t)&glVertexAttribPointer },
  { "glViewport", (uintptr_t)&glViewport },
};

const int vk_imports_num = (int)(sizeof(vk_imports) / sizeof(vk_imports[0]));

uintptr_t dynlib_find_export(const char *name) {
  if (!name) return 0;
  for (int i = 0; i < vk_imports_num; i++) {
    if (strcmp(name, vk_imports[i].symbol) == 0)
      return vk_imports[i].func;
  }
  return 0;
}

void vk_resolve_imports(so_module *mod) {
  so_relocate(mod);
  so_resolve(mod, vk_imports, vk_imports_num, 1);
}
