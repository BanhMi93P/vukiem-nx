/* editbox_nx.c -- Cocos2d-x EditBox backed by Nintendo Switch Swkbd applet. */
#include "editbox_nx.h"
#include "jni_fake.h"
#include "so_util.h"
#include "debug_log.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <switch.h>

#define MAX_EDITBOX_SLOTS 128

extern so_module mygame_mod;

typedef struct {
  int  used;
  char text[512];
  char placeholder[256];
  int  max_len;
  int  input_mode; /* 0=ANY,1=EMAIL,2=NUMERIC,3=PHONE,4=URL,5=DECIMAL,6=SINGLE_LINE */
  int  input_flag; /* 0=PASSWORD, 1=SENSITIVE, ... */
  int  return_type;
  int  visible;
} EditBoxSlot;

static EditBoxSlot g_slots[MAX_EDITBOX_SLOTS];
static volatile int g_pending_open_id = 0;
static uint64_t g_cooldown_until_ms = 0;

typedef void (*eb_begin_fn)(void *env, void *cls, int index);
typedef void (*eb_changed_fn)(void *env, void *cls, int index, void *jstr);
typedef void (*eb_end_fn)(void *env, void *cls, int index, void *jstr, int action);

static eb_begin_fn   g_fn_begin = NULL;
static eb_changed_fn g_fn_changed = NULL;
static eb_end_fn     g_fn_end = NULL;
static int           g_syms_resolved = 0;

static EditBoxSlot *get_slot(int index) {
  if (index < 1 || index > MAX_EDITBOX_SLOTS) return NULL;
  EditBoxSlot *s = &g_slots[index - 1];
  return s->used ? s : NULL;
}

static void resolve_callbacks(void) {
  if (g_syms_resolved) return;
  g_syms_resolved = 1;
  g_fn_begin   = (eb_begin_fn)so_try_find_addr_rx(&mygame_mod, "Java_org_cocos2dx_lib_Cocos2dxEditBoxHelper_editBoxEditingDidBegin");
  g_fn_changed = (eb_changed_fn)so_try_find_addr_rx(&mygame_mod, "Java_org_cocos2dx_lib_Cocos2dxEditBoxHelper_editBoxEditingChanged");
  g_fn_end     = (eb_end_fn)so_try_find_addr_rx(&mygame_mod, "Java_org_cocos2dx_lib_Cocos2dxEditBoxHelper_editBoxEditingDidEnd");
  LOGI("editbox", "callbacks resolved: begin=%p changed=%p end=%p",
       (void *)g_fn_begin, (void *)g_fn_changed, (void *)g_fn_end);
}

int vk_editbox_create(int left, int top, int w, int h, float scale_x) {
  (void)left; (void)top; (void)w; (void)h; (void)scale_x;
  for (int i = 0; i < MAX_EDITBOX_SLOTS; i++) {
    if (!g_slots[i].used) {
      memset(&g_slots[i], 0, sizeof(EditBoxSlot));
      g_slots[i].used = 1;
      g_slots[i].max_len = 64;
      g_slots[i].input_mode = 6; /* SINGLE_LINE */
      g_slots[i].input_flag = 1;
      return i + 1;
    }
  }
  LOGW("editbox", "No free EditBox slots");
  return 0;
}

void vk_editbox_remove(int index) {
  EditBoxSlot *s = get_slot(index);
  if (s) {
    memset(s, 0, sizeof(*s));
  }
  if (g_pending_open_id == index) g_pending_open_id = 0;
}

void vk_editbox_set_text(int index, const char *text) {
  EditBoxSlot *s = get_slot(index);
  if (!s) return;
  snprintf(s->text, sizeof(s->text), "%s", text ? text : "");
}

void vk_editbox_set_placeholder(int index, const char *text) {
  EditBoxSlot *s = get_slot(index);
  if (!s) return;
  snprintf(s->placeholder, sizeof(s->placeholder), "%s", text ? text : "");
}

void vk_editbox_set_max_length(int index, int max_len) {
  EditBoxSlot *s = get_slot(index);
  if (!s) return;
  if (max_len <= 0) max_len = 64;
  if (max_len > 500) max_len = 500;
  s->max_len = max_len;
}

void vk_editbox_set_input_mode(int index, int mode) {
  EditBoxSlot *s = get_slot(index);
  if (s) s->input_mode = mode;
}

void vk_editbox_set_input_flag(int index, int flag) {
  EditBoxSlot *s = get_slot(index);
  if (s) s->input_flag = flag;
}

void vk_editbox_set_return_type(int index, int rtype) {
  EditBoxSlot *s = get_slot(index);
  if (s) s->return_type = rtype;
}

void vk_editbox_set_visible(int index, int visible) {
  EditBoxSlot *s = get_slot(index);
  if (s) s->visible = visible ? 1 : 0;
}

void vk_editbox_open_keyboard(int index) {
  if (!get_slot(index)) return;
  g_pending_open_id = index;
}

void vk_editbox_close_keyboard(int index) {
  if (g_pending_open_id == index || index <= 0) {
    g_pending_open_id = 0;
  }
}

int vk_editbox_poll(void) {
  int id = g_pending_open_id;
  if (id <= 0) return 0;
  g_pending_open_id = 0;

  uint64_t now = vk_log_uptime_ms();
  if (now < g_cooldown_until_ms) return 0;

  EditBoxSlot *slot = get_slot(id);
  if (!slot) return 0;

  resolve_callbacks();

  SwkbdConfig kbd;
  Result rc = swkbdCreate(&kbd, 0);
  if (R_FAILED(rc)) {
    LOGE("editbox", "swkbdCreate failed: 0x%x", rc);
    return 0;
  }

  if (slot->input_flag == 0) {
    swkbdConfigMakePresetPassword(&kbd);
  } else {
    swkbdConfigMakePresetDefault(&kbd);
  }

  if (slot->input_mode == 2 || slot->input_mode == 3 || slot->input_mode == 5) {
    swkbdConfigSetType(&kbd, SwkbdType_NumPad);
  } else {
    swkbdConfigSetType(&kbd, SwkbdType_Normal);
  }

  swkbdConfigSetReturnButtonFlag(&kbd, 0);
  swkbdConfigSetInitialCursorPos(&kbd, 1);

  int maxl = (slot->max_len > 0 && slot->max_len < 500) ? slot->max_len : 64;
  swkbdConfigSetStringLenMax(&kbd, (u32)maxl);
  swkbdConfigSetStringLenMin(&kbd, 0);

  if (slot->placeholder[0]) {
    swkbdConfigSetGuideText(&kbd, slot->placeholder);
    swkbdConfigSetHeaderText(&kbd, slot->placeholder);
  }
  if (slot->text[0]) {
    swkbdConfigSetInitialText(&kbd, slot->text);
  }

  if (g_fn_begin) g_fn_begin(fake_env, NULL, id);

  char out[512];
  memset(out, 0, sizeof(out));
  Result show_rc = swkbdShow(&kbd, out, sizeof(out));
  swkbdClose(&kbd);

  if (R_SUCCEEDED(show_rc)) {
    snprintf(slot->text, sizeof(slot->text), "%s", out);
    void *jstr = jni_make_string(slot->text);
    if (g_fn_changed) g_fn_changed(fake_env, NULL, id, jstr);
    if (g_fn_end)     g_fn_end(fake_env, NULL, id, jstr, 3);
    jni_free_temp(jstr);
    LOGI("editbox", "id=%d confirmed (len=%zu, pwd=%d)",
         id, strlen(slot->text), slot->input_flag == 0);
  } else {
    void *jstr = jni_make_string(slot->text);
    if (g_fn_end) g_fn_end(fake_env, NULL, id, jstr, 0);
    jni_free_temp(jstr);
    LOGI("editbox", "id=%d cancelled (rc=0x%x)", id, show_rc);
  }

  g_cooldown_until_ms = vk_log_uptime_ms() + 250;
  return 1;
}
