/* dl_emu.c -- dlopen/dlsym/dlclose/dlerror over so_util + Switch shims + Mesa EGL/GLES. */
#include "dl_emu.h"
#include "imports.h"
#include "debug_log.h"
#include "config.h"

#include <EGL/egl.h>
#include <stdio.h>
#include <string.h>

#define HANDLE_HOST ((void *)0x484f5354ULL) /* "HOST" */
#define HANDLE_EGL  ((void *)0x45474c00ULL) /* "EGL"  */
#define HANDLE_GLES ((void *)0x474c4553ULL) /* "GLES" */

static char g_dl_err[256] = {0};
static int  g_dl_err_set = 0;
static int (*g_arena_loader)(const char *basename, so_module **out_mod) = NULL;

void vk_dl_set_arena_loader(int (*loader_fn)(const char *basename, so_module **out_mod)) {
  g_arena_loader = loader_fn;
}

static void set_dl_err(const char *fmt, const char *arg) {
  snprintf(g_dl_err, sizeof(g_dl_err), fmt, arg ? arg : "");
  g_dl_err_set = 1;
}

void *dlopen_fake(const char *filename, int flags) {
  (void)flags;
  if (!filename) return HANDLE_HOST;

  const char *base = strrchr(filename, '/');
  base = base ? base + 1 : filename;

  if (g_vk_cfg.trace_dl) LOGI("dl", "dlopen(%s)", filename);

  /* Pseudo-modules provided natively by Switch shims + Mesa */
  if (!strcmp(base, "libEGL.so") || !strcmp(base, "libEGL.so.1")) return HANDLE_EGL;
  if (!strcmp(base, "libGLESv2.so") || !strcmp(base, "libGLESv3.so") || !strcmp(base, "libGLESv1_CM.so")) return HANDLE_GLES;
  if (!strcmp(base, "libdl.so") || !strcmp(base, "libc.so") || !strcmp(base, "libm.so") ||
      !strcmp(base, "liblog.so") || !strcmp(base, "libandroid.so") || !strcmp(base, "libOpenSLES.so") ||
      !strcmp(base, "libz.so")) {
    return HANDLE_HOST;
  }

  /* Refuse Vulkan / Swappy / AAudio so Cocos2d-x / OpenSL stay on Mesa GLES2 + SDL2 */
  if (strstr(base, "libvulkan") || strstr(base, "libaaudio") || strstr(base, "libswappy")) {
    return NULL;
  }

  so_module *mod = so_find_module(base);
  if (mod) {
    LOGI("dl", "dlopen(%s) -> module %s", filename, base);
    return mod;
  }

  /* On-demand load (for libfmodM.so if not preloaded yet) */
  if (g_arena_loader && g_arena_loader(base, &mod) == 0 && mod) {
    LOGI("dl", "dlopen(%s) -> loaded %s", filename, base);
    return mod;
  }

  LOGW("dl", "dlopen(%s): NOT FOUND", filename);
  set_dl_err("dlopen failed: %s not found", base);
  return NULL;
}

void *dlsym_fake(void *handle, const char *symbol) {
  if (!symbol) {
    set_dl_err("dlsym: null symbol%s", "");
    return NULL;
  }

  void *addr = NULL;
  if (handle == HANDLE_HOST || handle == NULL || handle == (void *)(uintptr_t)-1) {
    uintptr_t shim = dynlib_find_export(symbol);
    if (shim) addr = (void *)shim;
    if (!addr) addr = so_resolve_external(symbol);
    if (!addr && (!strncmp(symbol, "gl", 2) || !strncmp(symbol, "egl", 3)))
      addr = (void *)eglGetProcAddress(symbol);
  } else if (handle == HANDLE_EGL || handle == HANDLE_GLES) {
    uintptr_t shim = dynlib_find_export(symbol);
    if (shim) addr = (void *)shim;
    if (!addr) addr = (void *)eglGetProcAddress(symbol);
  } else if (so_is_module(handle)) {
    /* First search exports of that module, then global exports */
    so_module *m = (so_module *)handle;
    addr = (void *)so_try_find_addr_rx(m, symbol);
    if (!addr) addr = so_resolve_external(symbol);
    LOGI("dl", "dlsym(%s, %s) -> %p", m->name, symbol, addr);
  } else {
    set_dl_err("dlsym: invalid handle%s", "");
    return NULL;
  }

  if (g_vk_cfg.trace_dl) LOGI("dl", "dlsym(%p, %s) -> %p", handle, symbol, addr);
  if (!addr) set_dl_err("dlsym: undefined symbol %s", symbol);
  return addr;
}

int dlclose_fake(void *handle) {
  (void)handle;
  return 0;
}

char *dlerror_fake(void) {
  if (!g_dl_err_set) return NULL;
  g_dl_err_set = 0;
  return g_dl_err;
}
