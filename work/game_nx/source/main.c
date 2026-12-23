/* main.c -- vukiem_nx Nintendo Switch offline loader entry point (Milestone 1 + Phase 2 preview). */
#include <dirent.h>
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <malloc.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <switch.h>

#include "config.h"
#include "util.h"
#include "error.h"
#include "debug_log.h"
#include "crash_handler.h"
#include "so_util.h"
#include "dl_emu.h"
#include "imports.h"
#include "android_fs.h"
#include "nx_loopback.h"
#include "opensles.h"
#include "jni_fake.h"
#include "libc_shim.h"
#include "editbox_nx.h"
#include "audio_jni.h"

/* HOS 21.0.0+ / 22.1.0 stores kernel thread_cpu_time at tpidrro_el0+0x108 (slot 0).
 * libnx <4.10 allocates TLS starting at slot 0, so threadExit() passes thread_cpu_time
 * into eh_globals_dtor() and crashes. Burn slots 0..3 with NULL destructors so all real
 * TLS users (libstdc++, SDL2, Mesa, pthread_key_create_fake) receive slots >= 4. */
extern s32 __real_threadTlsAlloc(void (*destructor)(void *));
static Mutex g_tls_wrap_mtx;
static int   g_tls_slots_burned = 0;

s32 __wrap_threadTlsAlloc(void (*destructor)(void *)) {
  mutexLock(&g_tls_wrap_mtx);
  if (!g_tls_slots_burned) {
    for (int i = 0; i < 8; i++) {
      s32 s = __real_threadTlsAlloc(NULL);
      if (s < 0 || s >= 3) break;
    }
    g_tls_slots_burned = 1;
  }
  s32 slot = __real_threadTlsAlloc(destructor);
  while (slot >= 0 && slot < 4) {
    /* Never hand out slots 0..3 with a destructor; re-leak without dtor and allocate next */
    s32 next = __real_threadTlsAlloc(destructor);
    if (next < 0) { slot = next; break; }
    slot = next;
  }
  mutexUnlock(&g_tls_wrap_mtx);
  return slot;
}

static void  *heap_so_base  = NULL;
static size_t heap_so_limit = 0;

so_module mygame_mod, fmodm_mod;
static int g_mygame_loaded = 0, g_fmodm_loaded = 0;
extern volatile int g_vk_unstuck_req;
static uint8_t g_main_tls[BIONIC_TLS_SIZE] __attribute__((aligned(16)));

typedef int (*talk_init_fn)(void *self);
typedef void *(*talk1_create_fn)(const char *msg, const char *title, int kind, int a3, int a4);
typedef void (*show_talk1_fn)(void *self, const char *msg, const char *title, int a3, int kind, int a5, int a6);
static talk_init_fn    orig_talk_init_6627dc   = NULL;
static talk_init_fn    orig_talk_init_8ea0a4   = NULL;
static talk_init_fn    orig_talk_init_d2836c   = NULL;
static talk1_create_fn orig_talk1_create       = NULL;
static show_talk1_fn   orig_show_talk1_abf7f8  = NULL;
static int g_talk_log_cnt[5] = {0, 0, 0, 0, 0};

static void hook_show_talk1_abf7f8(void *self, const char *msg, const char *title, int a3, int kind, int a5, int a6) {
  if (kind == 1 && (!msg || msg[0] == '\0')) {
    if (g_talk_log_cnt[4]++ < 6) {
      uintptr_t lr = (uintptr_t)__builtin_return_address(0);
      LOGI("talk", "Suppressed empty KuiTalkDialog1 (kind=1 caller=+0x%lx)",
           (unsigned long)(lr - (uintptr_t)mygame_mod.load_virtbase));
    }
    return;
  }
  orig_show_talk1_abf7f8(self, msg, title, a3, kind, a5, a6);
}

static int hook_talk_init_6627dc(void *self) {
  uintptr_t lr = (uintptr_t)__builtin_return_address(0);
  if (g_talk_log_cnt[0]++ < 12)
    LOGI("talk", "KuiTalkDialog::init(0x6627dc) caller=+0x%lx", (unsigned long)(lr - (uintptr_t)mygame_mod.load_virtbase));
  return orig_talk_init_6627dc(self);
}
static int hook_talk_init_8ea0a4(void *self) {
  uintptr_t lr = (uintptr_t)__builtin_return_address(0);
  if (g_talk_log_cnt[1]++ < 12)
    LOGI("talk", "KuiTalkDialog1::init(0x8ea0a4) caller=+0x%lx", (unsigned long)(lr - (uintptr_t)mygame_mod.load_virtbase));
  return orig_talk_init_8ea0a4(self);
}
static int hook_talk_init_d2836c(void *self) {
  uintptr_t lr = (uintptr_t)__builtin_return_address(0);
  if (g_talk_log_cnt[2]++ < 12)
    LOGI("talk", "KuiTalkDialog1VN::init(0xd2836c) caller=+0x%lx", (unsigned long)(lr - (uintptr_t)mygame_mod.load_virtbase));
  return orig_talk_init_d2836c(self);
}
static void *hook_talk1_create(const char *msg, const char *title, int kind, int a3, int a4) {
  uintptr_t lr = (uintptr_t)__builtin_return_address(0);
  if (g_talk_log_cnt[3]++ < 12)
    LOGI("talk", "KuiTalkDialog1::create caller=+0x%lx kind=%d msg='%.48s' title='%.32s'",
         (unsigned long)(lr - (uintptr_t)mygame_mod.load_virtbase), kind,
         msg ? msg : "(null)", title ? title : "(null)");
  return orig_talk1_create(msg, title, kind, a3, a4);
}

int crash_resolve_module(uintptr_t addr, char *name_out, size_t name_cap, uintptr_t *base_out) {
  if (g_mygame_loaded && addr >= (uintptr_t)mygame_mod.load_virtbase &&
      addr < (uintptr_t)mygame_mod.load_virtbase + mygame_mod.load_size) {
    snprintf(name_out, name_cap, "libMyGame.so");
    *base_out = (uintptr_t)mygame_mod.load_virtbase;
    return 1;
  }
  if (g_fmodm_loaded && addr >= (uintptr_t)fmodm_mod.load_virtbase &&
      addr < (uintptr_t)fmodm_mod.load_virtbase + fmodm_mod.load_size) {
    snprintf(name_out, name_cap, "libfmodM.so");
    *base_out = (uintptr_t)fmodm_mod.load_virtbase;
    return 1;
  }
  return 0;
}

void __libnx_initheap(void) {
  void *addr = NULL;
  size_t size = 0;
  size_t mem_avail = 0, mem_used = 0;

  if (envHasHeapOverride()) {
    addr = envGetHeapOverrideAddr();
    size = envGetHeapOverrideSize();
  } else {
    svcGetInfo(&mem_avail, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
    svcGetInfo(&mem_used,  InfoType_UsedMemorySize,  CUR_PROCESS_HANDLE, 0);
    size_t gfx_res = (size_t)GFX_RESERVE_MB * 1024u * 1024u;
    if (mem_avail > mem_used + gfx_res)
      size = (mem_avail - mem_used - gfx_res) & ~0x1FFFFFul;
    if (size == 0) size = (size_t)MEMORY_MB * 1024u * 1024u;
    Result rc = svcSetHeapSize(&addr, size);
    if (R_FAILED(rc))
      diagAbortWithResult(MAKERESULT(Module_Libnx, LibnxError_HeapAllocFailed));
  }

  size_t so_zone = SO_ZONE_BYTES;
  if (so_zone > size / 3) so_zone = (size / 3) & ~0xFFFu;
  size_t fake_heap_size = size - so_zone;

  extern char *fake_heap_start;
  extern char *fake_heap_end;
  fake_heap_start = (char *)addr;
  fake_heap_end   = (char *)addr + fake_heap_size;
  heap_so_base    = (void *)ALIGN_MEM((uintptr_t)addr + fake_heap_size, 0x1000);
  heap_so_limit   = so_zone;
}

static int file_exists(const char *rel) {
  char p[512];
  snprintf(p, sizeof(p), "%s/%s", vk_game_root(), rel);
  struct stat st;
  return stat(p, &st) == 0 && S_ISREG(st.st_mode);
}

static int load_so_into_arena(so_module *mod, const char *filename, int *out_missing) {
  char path[512];
  snprintf(path, sizeof(path), "%s/%s", vk_game_root(), filename);
  if (out_missing) *out_missing = -1;

  int rc = so_load(mod, path, heap_so_base, heap_so_limit);
  if (rc < 0) {
    LOGE("loader", "so_load(%s) failed rc=%d (arena left=%u MB)",
         filename, rc, (unsigned)(heap_so_limit >> 20));
    return -1;
  }

  size_t used = ALIGN_MEM(mod->load_size, 0x1000);
  heap_so_base  = (char *)heap_so_base + used;
  heap_so_limit = (heap_so_limit > used) ? (heap_so_limit - used) : 0;

  vk_resolve_imports(mod);
  int missing = so_last_missing_count();
  if (out_missing) *out_missing = missing;

  so_finalize(mod);
  so_flush_caches(mod);
  so_free_temp(mod);

  LOGI("loader", "Loaded %-16s virt=%p size=%.2f MB unresolved=%d exports=%d",
       filename, mod->load_virtbase, (double)mod->load_size / (1024.0 * 1024.0),
       missing, so_count_exports(mod));
  return 0;
}

static int on_demand_arena_loader(const char *basename, so_module **out_mod) {
  if (!strcmp(basename, "libfmodM.so")) {
    if (!g_fmodm_loaded) {
      int m = 0;
      if (load_so_into_arena(&fmodm_mod, "libfmodM.so", &m) != 0) return -1;
      g_fmodm_loaded = 1;
      so_execute_init_array(&fmodm_mod);
    }
    if (out_mod) *out_mod = &fmodm_mod;
    return 0;
  }
  return -1;
}

static int test_egl_gles2(char *info_out, size_t info_cap) {
  NWindow *win = nwindowGetDefault();
  nwindowSetDimensions(win, screen_width, screen_height);
  EGLDisplay dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
  if (dpy == EGL_NO_DISPLAY) {
    snprintf(info_out, info_cap, "eglGetDisplay failed");
    return -1;
  }
  EGLint maj = 0, min = 0;
  if (!eglInitialize(dpy, &maj, &min)) {
    snprintf(info_out, info_cap, "eglInitialize failed (0x%04x)", eglGetError());
    return -2;
  }
  const EGLint attr[] = {
    EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
    EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
    EGL_DEPTH_SIZE, 16, EGL_NONE
  };
  EGLConfig cfg = NULL; EGLint ncfg = 0;
  if (!eglChooseConfig(dpy, attr, &cfg, 1, &ncfg) || ncfg < 1) {
    eglTerminate(dpy);
    snprintf(info_out, info_cap, "eglChooseConfig failed");
    return -3;
  }
  EGLSurface sfc = eglCreateWindowSurface(dpy, cfg, win, NULL);
  const EGLint ctx_attr[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
  EGLContext ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctx_attr);
  if (!sfc || !ctx || !eglMakeCurrent(dpy, sfc, sfc, ctx)) {
    eglTerminate(dpy);
    snprintf(info_out, info_cap, "EGL surface/context failed (0x%04x)", eglGetError());
    return -4;
  }
  const char *ver = (const char *)glGetString(GL_VERSION);
  const char *ren = (const char *)glGetString(GL_RENDERER);
  snprintf(info_out, info_cap, "EGL %d.%d | %s | %s", maj, min, ver ? ver : "?", ren ? ren : "?");
  eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  eglDestroyContext(dpy, ctx);
  eglDestroySurface(dpy, sfc);
  eglTerminate(dpy);
  return 0;
}

static void boot_cocos2dx(void) {
  LOGI("boot", "=== Starting Phase 2 Cocos2d-x bring-up ===");
  if (!g_mygame_loaded) {
    int m1 = 0;
    if (load_so_into_arena(&mygame_mod, "libMyGame.so", &m1) != 0) fatal_error("Failed to load libMyGame.so");
    g_mygame_loaded = 1;
  }
  if (!g_fmodm_loaded) {
    int m2 = 0;
    if (load_so_into_arena(&fmodm_mod, "libfmodM.so", &m2) != 0) fatal_error("Failed to load libfmodM.so");
    g_fmodm_loaded = 1;
  }

  so_execute_init_array(&fmodm_mod);
  so_execute_init_array(&mygame_mod);

  {
    uintptr_t mb = (uintptr_t)mygame_mod.load_virtbase;
    orig_talk_init_6627dc = (talk_init_fn)hook_arm64_trampoline(mb + 0x6627dcu, (uintptr_t)&hook_talk_init_6627dc);
    orig_talk_init_8ea0a4 = (talk_init_fn)hook_arm64_trampoline(mb + 0x8ea0a4u, (uintptr_t)&hook_talk_init_8ea0a4);
    orig_talk_init_d2836c = (talk_init_fn)hook_arm64_trampoline(mb + 0xd2836cu, (uintptr_t)&hook_talk_init_d2836c);
    orig_talk1_create       = (talk1_create_fn)hook_arm64_trampoline(mb + 0xa3cddcu, (uintptr_t)&hook_talk1_create);
    orig_show_talk1_abf7f8  = (show_talk1_fn)hook_arm64_trampoline(mb + 0xabf7f8u, (uintptr_t)&hook_show_talk1_abf7f8);
    LOGI("talk", "hooks: 6627dc=%d 8ea0a4=%d d2836c=%d a3cddc=%d abf7f8=%d",
         orig_talk_init_6627dc != NULL, orig_talk_init_8ea0a4 != NULL,
         orig_talk_init_d2836c != NULL, orig_talk1_create != NULL,
         orig_show_talk1_abf7f8 != NULL);
  }

  typedef int  (*jni_onload_fn)(void *vm, void *res);
  typedef void (*set_ctx_fn)(void *env, void *thiz, void *ctx, void *am);
  typedef void (*set_audio_fn)(void *env, void *thiz, int support, int sr, int bs);
  typedef void (*native_init_fn)(void *env, void *thiz, int w, int h);
  typedef void (*native_render_fn)(void *env, void *thiz);
  typedef void (*touch_begin_end_fn)(void *env, void *thiz, int id, float x, float y);
  typedef void (*touch_move_fn)(void *env, void *thiz, void *ids, void *xs, void *ys);

  jni_onload_fn      fn_onload = (jni_onload_fn)so_try_find_addr_rx(&mygame_mod, "JNI_OnLoad");
  set_ctx_fn         fn_ctx    = (set_ctx_fn)so_try_find_addr_rx(&mygame_mod, "Java_org_cocos2dx_lib_Cocos2dxHelper_nativeSetContext");
  set_audio_fn       fn_aud    = (set_audio_fn)so_try_find_addr_rx(&mygame_mod, "Java_org_cocos2dx_lib_Cocos2dxHelper_nativeSetAudioDeviceInfo");
  native_init_fn     fn_init   = (native_init_fn)so_try_find_addr_rx(&mygame_mod, "Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeInit");
  native_render_fn   fn_ren    = (native_render_fn)so_try_find_addr_rx(&mygame_mod, "Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeRender");
  touch_begin_end_fn fn_tbeg   = (touch_begin_end_fn)so_try_find_addr_rx(&mygame_mod, "Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeTouchesBegin");
  touch_begin_end_fn fn_tend   = (touch_begin_end_fn)so_try_find_addr_rx(&mygame_mod, "Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeTouchesEnd");
  touch_move_fn      fn_tmov   = (touch_move_fn)so_try_find_addr_rx(&mygame_mod, "Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeTouchesMove");
  (void)fn_tmov;

  NWindow *win = nwindowGetDefault();
  nwindowSetDimensions(win, screen_width, screen_height);
  EGLDisplay dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
  if (!eglInitialize(dpy, NULL, NULL)) fatal_error("eglInitialize failed");
  const EGLint attr[] = {
    EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
    EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
    EGL_DEPTH_SIZE, 16, EGL_STENCIL_SIZE, 8, EGL_NONE
  };
  EGLConfig cfg = NULL; EGLint ncfg = 0;
  if (!eglChooseConfig(dpy, attr, &cfg, 1, &ncfg) || ncfg < 1) fatal_error("eglChooseConfig failed");
  EGLSurface sfc = eglCreateWindowSurface(dpy, cfg, win, NULL);
  const EGLint ctx_attr[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
  EGLContext ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctx_attr);
  if (!sfc || !ctx || !eglMakeCurrent(dpy, sfc, sfc, ctx)) fatal_error("EGL makeCurrent failed");
  eglSwapInterval(dpy, 1);

  if (fn_onload) { LOGI("boot", "Calling JNI_OnLoad"); int ver = fn_onload(fake_vm, NULL); LOGI("boot", "JNI_OnLoad -> 0x%x", ver); }
  if (fn_ctx)    { LOGI("boot", "Calling nativeSetContext"); fn_ctx(fake_env, NULL, jni_make_activity_object(), jni_make_asset_manager_object()); }
  if (fn_aud)    { LOGI("boot", "Calling nativeSetAudioDeviceInfo"); fn_aud(fake_env, NULL, 1, 44100, 1024); }
  if (fn_init)   { LOGI("boot", "Calling nativeInit(%d, %d)", screen_width, screen_height); fn_init(fake_env, NULL, screen_width, screen_height); }

  padConfigureInput(1, HidNpadStyleSet_NpadStandard);
  PadState pad;
  padInitializeDefault(&pad);
  hidInitializeTouchScreen();

  int was_touch = 0;
  int touch_dragged = 0;
  float down_tx = 0.0f, down_ty = 0.0f;
  float last_tx = 0.0f, last_ty = 0.0f;
  const float touch_slop_x = 8.0f * ((float)screen_width / 1280.0f);
  const float touch_slop_y = 8.0f * ((float)screen_height / 720.0f);
  int was_stick = 0;
  int stick_logged = 0;
  unsigned stick_hold_frames = 0;
  float last_sx = 0.0f, last_sy = 0.0f;
  /* Cocos2d-x EXACT_FIT design resolution is 1040 x 603.2; HRocker touch rect is
   * Rect(55, 40, 300, 250) centered at design (205, 165) with radius 120. */
  const float stick_cx = 205.0f * ((float)screen_width / 1040.0f);
  const float stick_cy = (float)screen_height * (1.0f - 165.0f / 603.2f);
  const float stick_rx = 110.0f * ((float)screen_width / 1040.0f);
  const float stick_ry = 110.0f * ((float)screen_height / 603.2f);
  int was_btn_a = 0;
  int btn_a_talking = 0;
  int btn_a_logged = 0;
  /* Bottom-right main attack glove button centered at (896, 488) in 1024x576 frame. */
  const float atk_x = 0.8750f * (float)screen_width;
  const float atk_y = 0.8472f * (float)screen_height;
  int boost_active = 1;
#if 0 /* 1.32-only hardcoded [pathfinder] RAM offsets; disabled on v1.35 */
  int pf_logged = 0;
  unsigned pf_delay = 0;
#endif

  LOGI("boot", "Entering Cocos2d-x render loop");
  for (unsigned frame = 0; appletMainLoop(); frame++) {
    if (boost_active && ((g_vk_core_ready && frame >= 300) || vk_log_uptime_ms() >= 60000)) {
      appletSetCpuBoostMode(ApmCpuBoostMode_Normal);
      boost_active = 0;
      LOGI("boot", "CPU boost -> Normal (core_ready=%d)", (int)g_vk_core_ready);
    }

    padUpdate(&pad);
    u64 btn_held = padGetButtons(&pad);
    u64 btn_down = padGetButtonsDown(&pad);
    if (btn_down & HidNpadButton_Plus) break;
    if ((btn_held & (HidNpadButton_L | HidNpadButton_R)) == (HidNpadButton_L | HidNpadButton_R) &&
        (btn_down & HidNpadButton_B)) {
      g_vk_unstuck_req = 1;
      LOGI("input", "L+R+B -> unstuck requested");
    }

    /* Left Joy-Con analog stick -> virtual HRocker touch (pointer id=1) */
    if (g_vk_rocker_active && fn_tbeg && fn_tmov && fn_tend) {
      HidAnalogStickState lstick = padGetStickPos(&pad, 0);
      float nx = (float)lstick.x / 32767.0f;
      float ny = (float)lstick.y / 32767.0f;
      float mag = sqrtf(nx * nx + ny * ny);
      if (mag >= 0.20f) {
        nx /= mag;
        ny /= mag;
        float sx = stick_cx + nx * stick_rx;
        float sy = stick_cy - ny * stick_ry;
        if (!was_stick) {
          if (!stick_logged) {
            LOGI("input", "Left Joy-Con stick active (center=%.1f,%.1f screen=%dx%d)",
                 stick_cx, stick_cy, screen_width, screen_height);
            stick_logged = 1;
          }
          fn_tbeg(fake_env, NULL, 1, stick_cx, stick_cy);
          /* HRocker::onTouchMoved ignores its very first call (isFirstMove guard),
           * so dispatch two moves immediately to begin walking on frame 0. */
          int32_t id1 = 1;
          float sx0 = stick_cx + nx * (stick_rx * 0.5f);
          float sy0 = stick_cy - ny * (stick_ry * 0.5f);
          void *ids = jni_make_int_array(&id1, 1);
          void *xs0 = jni_make_float_array(&sx0, 1);
          void *ys0 = jni_make_float_array(&sy0, 1);
          fn_tmov(fake_env, NULL, ids, xs0, ys0);
          jni_free_temp(xs0); jni_free_temp(ys0);
          void *xs1 = jni_make_float_array(&sx, 1);
          void *ys1 = jni_make_float_array(&sy, 1);
          fn_tmov(fake_env, NULL, ids, xs1, ys1);
          jni_free_temp(ids); jni_free_temp(xs1); jni_free_temp(ys1);
          last_sx = sx; last_sy = sy;
          was_stick = 1;
          stick_hold_frames = 1;
        } else {
          stick_hold_frames++;
          if (fabsf(sx - last_sx) > 0.25f || fabsf(sy - last_sy) > 0.25f || (stick_hold_frames % 15u) == 0u) {
            int32_t id1 = 1;
            void *ids = jni_make_int_array(&id1, 1);
            void *xs  = jni_make_float_array(&sx, 1);
            void *ys  = jni_make_float_array(&sy, 1);
            fn_tmov(fake_env, NULL, ids, xs, ys);
            jni_free_temp(ids); jni_free_temp(xs); jni_free_temp(ys);
            last_sx = sx; last_sy = sy;
          }
        }
      } else if (was_stick) {
        fn_tend(fake_env, NULL, 1, last_sx, last_sy);
        was_stick = 0;
        stick_hold_frames = 0;
      }
    } else if (was_stick) {
      if (fn_tend) fn_tend(fake_env, NULL, 1, last_sx, last_sy);
      was_stick = 0;
      stick_hold_frames = 0;
    }

    /* Switch button A -> talk to nearest dialog NPC (<=220 MPS), else main attack touch (id=2) */
    if (g_vk_rocker_active && fn_tbeg && fn_tend) {
      int a_down = (padGetButtons(&pad) & HidNpadButton_A) != 0;
      if (a_down && !was_btn_a) {
        int talked = 0;
        if (g_mygame_loaded) {
          uintptr_t b = (uintptr_t)mygame_mod.load_virtbase;
          const uint8_t *g_npc = *(uint8_t *const *)(b + 0x1260e18u);
          const uint8_t *g_player = *(uint8_t *const *)(b + 0x12add78u);
          if ((uintptr_t)g_npc > 0x10000000ULL && (uintptr_t)g_player > 0x10000000ULL) {
            int32_t self_idx = *(const int32_t *)(g_player + 0xc2e0u);
            if (self_idx >= 1 && self_idx < 500) {
              typedef void (*get_mps_fn)(const void *npc, int32_t *x, int32_t *y, int32_t *sw);
              typedef void (*dialog_npc_fn)(void *unused, int target_idx, int flag);
              get_mps_fn fn_get_mps = (get_mps_fn)(b + 0xc36098u);
              const uint8_t *self_npc = g_npc + (size_t)self_idx * 0x177c8u;
              int32_t px = 0, py = 0, psw = -1;
              fn_get_mps(self_npc, &px, &py, &psw);
              int best_idx = 0;
              int64_t best_d2 = 220LL * 220LL + 1LL;
              int near_any_idx = 0, dialogers = 0;
              int64_t near_any_d2 = 0x7fffffffffffffffLL;
              for (int i = 1; i < 500; i++) {
                if (i == self_idx) continue;
                const uint8_t *n = g_npc + (size_t)i * 0x177c8u;
                if (*(const int32_t *)(n + 328u) < 1) continue;
                if (*(const int32_t *)(n + 7164u) < 0) continue;
                if (*(const uint8_t *)(n + 372u) != 3u) continue;
                int32_t doing = *(const int32_t *)(n + 1316u);
                if (doing == 21 || doing == 10) continue;
                int32_t nx_mps = 0, ny_mps = 0, nsw = -1;
                fn_get_mps(n, &nx_mps, &ny_mps, &nsw);
                if (psw < 0 || nsw != psw) continue;
                dialogers++;
                int64_t dx = (int64_t)(nx_mps - px);
                int64_t dy = (int64_t)(ny_mps - py);
                int64_t d2 = dx * dx + dy * dy;
                if (d2 < near_any_d2) {
                  near_any_d2 = d2;
                  near_any_idx = i;
                }
                if (d2 < best_d2) {
                  best_d2 = d2;
                  best_idx = i;
                }
              }
              if (best_idx > 0) {
                ((dialog_npc_fn)(b + 0xd470f0u))(NULL, best_idx, 1);
                LOGI("input", "Button A -> DialogNpc idx=%d dist=%d sw=%d pos=(%d,%d)",
                     best_idx, (int)sqrtf((float)best_d2), (int)psw, (int)px, (int)py);
                talked = 1;
              } else if (!btn_a_logged) {
                LOGI("input", "Button A scan: no NPC <=220 (self=%d sw=%d pos=(%d,%d) dialogers=%d nearest=%d dist=%d)",
                     (int)self_idx, (int)psw, (int)px, (int)py, dialogers, near_any_idx,
                     near_any_idx ? (int)sqrtf((float)near_any_d2) : -1);
              }
            }
          }
        }
        if (talked) {
          btn_a_talking = 1;
        } else {
          if (!btn_a_logged) {
            LOGI("input", "Button A -> attack active (pos=%.1f,%.1f screen=%dx%d)",
                 atk_x, atk_y, screen_width, screen_height);
            btn_a_logged = 1;
          }
          fn_tbeg(fake_env, NULL, 2, atk_x, atk_y);
          btn_a_talking = 0;
        }
        was_btn_a = 1;
      } else if (!a_down && was_btn_a) {
        if (!btn_a_talking) fn_tend(fake_env, NULL, 2, atk_x, atk_y);
        was_btn_a = 0;
        btn_a_talking = 0;
      }
    } else if (was_btn_a) {
      if (!btn_a_talking && fn_tend) fn_tend(fake_env, NULL, 2, atk_x, atk_y);
      was_btn_a = 0;
      btn_a_talking = 0;
    }

#if 0 /* 1.32-only hardcoded [pathfinder] RAM offsets; disabled on v1.35 */
    if (!g_vk_world_painted) {
      pf_logged = 0;
      pf_delay = 0;
    } else if (g_mygame_loaded && !pf_logged) {
      pf_delay++;
      if (pf_delay == 120) {
        uintptr_t b = (uintptr_t)mygame_mod.load_virtbase;
        uint8_t pf_loaded = *(const uint8_t *)(b + 0x14194c0);
        uint8_t sp_inited = *(const uint8_t *)(b + 0x14193e8 + 272);
        int32_t orig_x = *(const int32_t *)(b + 0x14194b8);
        int32_t orig_y = *(const int32_t *)(b + 0x14194bc);
        void *reg_ptr = *(void *const *)(b + 0x14194a8);
        int32_t reg_w = *(const int32_t *)(b + 0x14194b0);
        int32_t reg_h = *(const int32_t *)(b + 0x14194b4);
        int32_t grid_w = *(const int32_t *)(b + 0x1419250 + 184);
        int32_t grid_h = *(const int32_t *)(b + 0x1419250 + 188);
        uintptr_t obs_beg = *(const uintptr_t *)(b + 0x1419250 + 64);
        uintptr_t obs_end = *(const uintptr_t *)(b + 0x1419250 + 72);
        int obs_rows = (obs_end >= obs_beg) ? (int)((obs_end - obs_beg) / 24u) : -1;
        const int64_t *sp_rect = (const int64_t *)(b + 0x14194d0);
        const int64_t *pf_rect = (const int64_t *)(b + 0x1419338);
        const uint8_t *sw = *(const uint8_t *const *)(b + 0x13f2bd0);
        int32_t sw_id = sw ? *(const int32_t *)(sw + 20) : -1;
        int reg_nonnull = 0, r221_obs = -1, r221_ones = -1;
        if (reg_ptr && reg_w > 0 && reg_h > 0 && reg_w * reg_h <= 4096) {
          void *const *arr = (void *const *)reg_ptr;
          int total_regs = reg_w * reg_h;
          for (int i = 0; i < total_regs; i++) {
            if (arr[i]) reg_nonnull++;
          }
          if (221 >= sp_rect[0] && 221 <= sp_rect[2] &&
              193 >= sp_rect[1] && 193 <= sp_rect[3]) {
            int idx = (int)((193 - sp_rect[1]) * reg_w + (221 - sp_rect[0]));
            if (idx >= 0 && idx < total_regs && arr[idx]) {
              const uint32_t *cells = (const uint32_t *)arr[idx];
              r221_obs = 0;
              r221_ones = 0;
              for (int k = 0; k < 512; k++) {
                if ((cells[k] & 0xf0u) != 0) r221_obs++;
                if (cells[k] == 1u) r221_ones++;
              }
            }
          }
        }
        LOGI("pathfinder", "loaded=%u spInit=%u swId=%d orig=(%d,%d) gridWH=(%d,%d) obsRows=%d",
             (unsigned)pf_loaded, (unsigned)sp_inited, (int)sw_id, (int)orig_x, (int)orig_y,
             (int)grid_w, (int)grid_h, obs_rows);
        LOGI("pathfinder", "spRect=(%lld,%lld,%lld,%lld) pfRect=(%lld,%lld,%lld,%lld) regPtr=%p regWH=(%d,%d) nonnull=%d r221=(obs=%d,ones=%d)",
             (long long)sp_rect[0], (long long)sp_rect[1], (long long)sp_rect[2], (long long)sp_rect[3],
             (long long)pf_rect[0], (long long)pf_rect[1], (long long)pf_rect[2], (long long)pf_rect[3],
             reg_ptr, (int)reg_w, (int)reg_h, reg_nonnull, r221_obs, r221_ones);
        pf_logged = 1;
      }
    }
#endif

    HidTouchScreenState ts;
    if (hidGetTouchScreenStates(&ts, 1) > 0 && ts.count > 0) {
      float tx = (float)ts.touches[0].x * ((float)screen_width / 1280.0f);
      float ty = (float)ts.touches[0].y * ((float)screen_height / 720.0f);
      int suppress_social = (g_vk_rocker_active && !was_touch &&
          tx < 104.0f * ((float)screen_width / 1280.0f) &&
          ty < 56.0f * ((float)screen_height / 720.0f));
      if (!suppress_social) {
        if (!was_touch) {
          down_tx = tx; down_ty = ty;
          touch_dragged = 0;
          last_tx = tx; last_ty = ty;
          if (fn_tbeg) fn_tbeg(fake_env, NULL, 0, tx, ty);
        } else if (fn_tmov) {
          int send_move = 0;
          if (!touch_dragged) {
            if (fabsf(tx - down_tx) > touch_slop_x || fabsf(ty - down_ty) > touch_slop_y) {
              touch_dragged = 1;
              send_move = 1;
            }
          } else if (fabsf(tx - last_tx) > 0.5f || fabsf(ty - last_ty) > 0.5f) {
            send_move = 1;
          }
          if (send_move) {
            int32_t id0 = 0;
            void *ids = jni_make_int_array(&id0, 1);
            void *xs  = jni_make_float_array(&tx, 1);
            void *ys  = jni_make_float_array(&ty, 1);
            fn_tmov(fake_env, NULL, ids, xs, ys);
            jni_free_temp(ids);
            jni_free_temp(xs);
            jni_free_temp(ys);
            last_tx = tx; last_ty = ty;
          }
        }
        was_touch = 1;
      }
    } else if (was_touch) {
      if (fn_tend) fn_tend(fake_env, NULL, 0, last_tx, last_ty);
      was_touch = 0;
      touch_dragged = 0;
    }

    if (fn_ren) fn_ren(fake_env, NULL);
    EGLBoolean sw = eglSwapBuffers(dpy, sfc);
    if (vk_editbox_poll()) {
      was_touch = 0;
      touch_dragged = 0;
      if (was_stick) {
        if (fn_tend) fn_tend(fake_env, NULL, 1, last_sx, last_sy);
        was_stick = 0;
        stick_hold_frames = 0;
      }
      if (was_btn_a) {
        if (!btn_a_talking && fn_tend) fn_tend(fake_env, NULL, 2, atk_x, atk_y);
        was_btn_a = 0;
        btn_a_talking = 0;
      }
    }
    if (frame <= 5 || frame == 10 || frame == 30 || frame == 60 || (frame % 300 == 0)) {
      LOGI("render", "frame=%u swap=%d egl=0x%04x gl=0x%04x",
           frame, (int)sw, (unsigned)eglGetError(), (unsigned)glGetError());
    }
  }
  eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  eglDestroyContext(dpy, ctx);
  eglDestroySurface(dpy, sfc);
  eglTerminate(dpy);
}

static int run_selftest(AppletType atype, int nxlink_up) {
  consoleInit(NULL);
  padConfigureInput(1, HidNpadStyleSet_NpadStandard);
  PadState pad;
  padInitializeDefault(&pad);

  printf("=== Vu Kiem Offline NX v0.1 (v%s) - Milestone 1 Self-Test ===\n", VK_VERSION_NAME);
  printf("Root   : %s (loose files, no APK)\n", vk_game_root());
  printf("Screen : %dx%d | AppletType=%d | nxlink=%d\n", screen_width, screen_height, (int)atype, nxlink_up);

  const char *req[] = {
    "base.apk", "libMyGame.so", "libfmodM.so",
    "assets/package.ini", "assets/update10/FsjxClient.ini",
    "data/package.ini", "data/server_data.pak", "data/paks_complete.tag",
    "server_data/pak/maps.pak"
  };
  int files_ok = 1;
  for (unsigned i = 0; i < sizeof(req)/sizeof(*req); i++) {
    int ok = file_exists(req[i]);
    if (!ok) {
      printf("  [MISSING] %s\n", req[i]);
      LOGE("selftest", "Missing file: %s", req[i]);
      files_ok = 0;
    }
  }
  printf("Loose files & R2 data check : %s\n", files_ok ? "PASS" : "FAIL");
  consoleUpdate(NULL);

  int mg_unres = -1, fm_unres = -1;
  if (files_ok) {
    if (load_so_into_arena(&mygame_mod, "libMyGame.so", &mg_unres) == 0) g_mygame_loaded = 1;
    if (load_so_into_arena(&fmodm_mod, "libfmodM.so", &fm_unres) == 0) g_fmodm_loaded = 1;
  }

  int lb_rc = vk_loopback_selftest();
  LOGI("selftest", "loopback selftest rc=%d", lb_rc);

  void *a = AAssetManager_open(NULL, "package.ini", 0);
  int a_len = a ? (int)AAsset_getLength(a) : -1;
  if (a) AAsset_close(a);
  LOGI("selftest", "AAsset package.ini=%d B", a_len);

  consoleExit(NULL);

  char gl_info[256] = {0};
  int gl_rc = test_egl_gles2(gl_info, sizeof(gl_info));
  LOGI("selftest", "Mesa GLES2 test rc=%d (%s)", gl_rc, gl_info);

  consoleInit(NULL);
  printf("=== Vu Kiem Offline NX - Milestone 1 Summary ===\n\n");
  printf("  [1] Loose files + R2 data : %s\n", files_ok ? "PASS" : "FAIL");
  printf("  [2] libMyGame.so          : %s (unres=%d)\n", g_mygame_loaded ? "PASS" : "FAIL", mg_unres);
  printf("  [3] libfmodM.so           : %s (unres=%d)\n", g_fmodm_loaded ? "PASS" : "FAIL", fm_unres);
  printf("  [4] Loopback 127.0.0.1    : %s (rc=%d)\n", lb_rc == 0 ? "PASS" : "FAIL", lb_rc);
  printf("  [5] AAssetManager (loose) : %s (%d B)\n", a_len > 0 ? "PASS" : "FAIL", a_len);
  printf("  [6] Switch-Mesa EGL/GLES2 : %s (%s)\n\n", gl_rc == 0 ? "PASS" : "FAIL", gl_info);
  printf("Log: %s/logs/latest.log\n\n", vk_game_root());
  printf("Press A to boot game (Phase 2 preview) | Press + to exit.\n");
  consoleUpdate(NULL);

  int launch_game = 0;
  if (!g_vk_cfg.skip_pause) {
    while (appletMainLoop()) {
      padUpdate(&pad);
      u64 down = padGetButtonsDown(&pad);
      if (down & HidNpadButton_A) { launch_game = 1; break; }
      if (down & HidNpadButton_Plus) break;
      svcSleepThread(16000000ULL);
    }
  }
  consoleExit(NULL);
  if (launch_game) boot_cocos2dx();
  return 0;
}

int main(int argc, char *argv[]) {
  MemoryInfo nro_mi; u32 nro_pi;
  if (R_SUCCEEDED(svcQueryMemory(&nro_mi, &nro_pi, (u64)&main)) && nro_mi.size) {
    vk_crash_set_nro_base((uintptr_t)nro_mi.addr, (size_t)nro_mi.size);
  }

  const char *root = vk_resolve_game_root(argc, argv);
  vk_debug_cfg_load(root);
  vk_identity_load(root);
  vk_log_init(root, g_vk_cfg.verbose, g_vk_cfg.nxlink);
  appletSetCpuBoostMode(ApmCpuBoostMode_FastLoad);

  int nxlink_up = 0;
  if (g_vk_cfg.nxlink) nxlink_up = (nxlinkStdio() >= 0);

  LOGI("main", "=== vukiem_nx v0.1 (Vu Kiem Offline v%s) built %s %s (CPU FastLoad) ===",
       VK_VERSION_NAME, __DATE__, __TIME__);
  LOGI("main", "root=%s android_id=%s selftest_only=%d nro_base=%p",
       root, g_vk_sys.android_id, g_vk_cfg.selftest_only, (void *)nro_mi.addr);

  AppletType atype = appletGetAppletType();
  if (atype == AppletType_LibraryApplet && !g_vk_cfg.force_applet_ok) {
    LOGW("main", "Running in Applet Mode (low memory); Title Override recommended.");
  }

  vk_set_main_tls(g_main_tls);
  install_bionic_tls(g_main_tls);
  android_fs_init();
  vk_loopback_init();
  jni_init();
  Result psm_rc = psmInitialize();
  if (R_FAILED(psm_rc)) LOGW("main", "psmInitialize failed: 0x%x", (unsigned)psm_rc);
  vk_dl_set_arena_loader(on_demand_arena_loader);
  chdir(root);

  if (appletGetOperationMode() == AppletOperationMode_Console) {
    screen_width = VK_DOCKED_W;
    screen_height = VK_DOCKED_H;
  }

  padConfigureInput(1, HidNpadStyleSet_NpadStandard);
  PadState boot_pad;
  padInitializeDefault(&boot_pad);
  padUpdate(&boot_pad);
  int want_selftest = ((padGetButtons(&boot_pad) & (HidNpadButton_L | HidNpadButton_Minus)) != 0)
                   || (g_vk_cfg.selftest_only >= 2);

  if (want_selftest) {
    run_selftest(atype, nxlink_up);
  } else {
    boot_cocos2dx();
  }

  appletSetCpuBoostMode(ApmCpuBoostMode_Normal);
  vk_audio_shutdown();
  opensles_shutdown();
  nx_sd_flush();
  psmExit();
  vk_log_shutdown_ok();
  return 0;
}
