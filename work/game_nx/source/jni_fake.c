/* jni_fake.c -- Minimal JavaVM + JNIEnv shim for Cocos2d-x 3.x (Vu Kiem Offline). */
#include "jni_fake.h"
#include "config.h"
#include "android_fs.h"
#include "crash_handler.h"
#include "debug_log.h"
#include "editbox_nx.h"
#include "text_bitmap.h"
#include "audio_jni.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <switch.h>

#define JNI_OK 0
#define JNI_VERSION_1_6 0x00010006

typedef uint64_t juint;

enum {
  TAG_OBJECT = 0x4f424a31,
  TAG_STRING = 0x53545231,
  TAG_OBJARR = 0x4f415231,
  TAG_PRIARR = 0x50415231,
  TAG_ID     = 0x4d494431,
  TAG_CLASS  = 0x434c5331,
};

typedef struct { uint32_t tag; char label[64]; } FakeObject;
typedef struct { uint32_t tag; char *utf; uint16_t *u16; int u16_len; } FakeString;
typedef struct { uint32_t tag; int len; void **items; } FakeObjArray;
typedef struct { uint32_t tag; int len; int elem_size; void *data; } FakePriArray;
typedef struct { uint32_t tag; char cls[96]; char name[64]; char sig[160]; uint8_t logged; } FakeID;
typedef struct { uint32_t tag; char name[96]; } FakeClass;

static FakeClass  g_classes[256];
static int        g_class_n = 0;
static FakeID     g_ids[512];
static int        g_id_n = 0;
static FakeObject g_objs[128];
static int        g_obj_n = 0;
static Mutex      g_jni_lock;
static int        g_jni_init = 0;

static void jni_lock(void) {
  if (!g_jni_init) { mutexInit(&g_jni_lock); g_jni_init = 1; }
  mutexLock(&g_jni_lock);
}

static void *intern_class(const char *name) {
  char norm[96];
  snprintf(norm, sizeof(norm), "%s", name ? name : "");
  for (size_t i = 0; norm[i]; i++) {
    if (norm[i] == '.') norm[i] = '/';
  }
  jni_lock();
  for (int i = 0; i < g_class_n; i++) {
    if (!strcmp(g_classes[i].name, norm)) { mutexUnlock(&g_jni_lock); return &g_classes[i]; }
  }
  FakeClass *c = (g_class_n < 256) ? &g_classes[g_class_n++] : &g_classes[0];
  c->tag = TAG_CLASS;
  snprintf(c->name, sizeof(c->name), "%s", norm);
  mutexUnlock(&g_jni_lock);
  return c;
}

static FakeID *get_id(const char *cls, const char *name, const char *sig) {
  jni_lock();
  for (int i = 0; i < g_id_n; i++) {
    if (!strcmp(g_ids[i].cls, cls) && !strcmp(g_ids[i].name, name) && !strcmp(g_ids[i].sig, sig)) {
      mutexUnlock(&g_jni_lock);
      return &g_ids[i];
    }
  }
  FakeID *id = (g_id_n < 512) ? &g_ids[g_id_n++] : &g_ids[0];
  id->tag = TAG_ID;
  id->logged = 0;
  snprintf(id->cls, sizeof(id->cls), "%s", cls ? cls : "");
  snprintf(id->name, sizeof(id->name), "%s", name ? name : "");
  snprintf(id->sig, sizeof(id->sig), "%s", sig ? sig : "");
  mutexUnlock(&g_jni_lock);
  if (g_vk_cfg.trace_jni) LOGI("jni", "id: %s.%s %s", id->cls, id->name, id->sig);
  return id;
}

void *jni_make_object(const char *label) {
  jni_lock();
  const char *l = (label && label[0]) ? label : "obj";
  for (int i = 0; i < g_obj_n; i++) {
    if (!strcmp(g_objs[i].label, l)) { mutexUnlock(&g_jni_lock); return &g_objs[i]; }
  }
  FakeObject *o = (g_obj_n < 128) ? &g_objs[g_obj_n++] : &g_objs[0];
  o->tag = TAG_OBJECT;
  snprintf(o->label, sizeof(o->label), "%s", l);
  mutexUnlock(&g_jni_lock);
  return o;
}

void *jni_make_activity_object(void) { return jni_make_object("AppActivity"); }
void *jni_make_asset_manager_object(void) { return jni_make_object("AssetManager"); }

static const uint16_t k_empty_u16[1] = {0};

static void ensure_u16(FakeString *s) {
  if (!s || s->u16) return;
  const uint8_t *p = (const uint8_t *)(s->utf ? s->utf : "");
  size_t cap = strlen((const char *)p) + 1;
  uint16_t *buf = (uint16_t *)malloc(cap * sizeof(uint16_t));
  if (!buf) return;
  int n = 0;
  while (*p) {
    uint32_t cp = 0xFFFD;
    uint8_t c0 = *p;
    if (c0 < 0x80) {
      cp = c0;
      p += 1;
    } else if ((c0 & 0xE0) == 0xC0 && (p[1] & 0xC0) == 0x80) {
      cp = ((uint32_t)(c0 & 0x1F) << 6) | (uint32_t)(p[1] & 0x3F);
      p += 2;
    } else if ((c0 & 0xF0) == 0xE0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80) {
      cp = ((uint32_t)(c0 & 0x0F) << 12) | ((uint32_t)(p[1] & 0x3F) << 6) | (uint32_t)(p[2] & 0x3F);
      p += 3;
    } else if ((c0 & 0xF8) == 0xF0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80 && (p[3] & 0xC0) == 0x80) {
      cp = ((uint32_t)(c0 & 0x07) << 18) | ((uint32_t)(p[1] & 0x3F) << 12) | ((uint32_t)(p[2] & 0x3F) << 6) | (uint32_t)(p[3] & 0x3F);
      p += 4;
    } else {
      p += 1;
    }
    if (cp <= 0xFFFF) {
      buf[n++] = (uint16_t)cp;
    } else if (cp <= 0x10FFFF) {
      cp -= 0x10000;
      buf[n++] = (uint16_t)(0xD800 + (cp >> 10));
      buf[n++] = (uint16_t)(0xDC00 + (cp & 0x3FF));
    }
  }
  buf[n] = 0;
  s->u16 = buf;
  s->u16_len = n;
}

static char *vk_utf16_to_utf8(const uint16_t *u16, int len) {
  if (!u16 || len <= 0) return strdup("");
  char *out = (char *)malloc((size_t)len * 3 + 1);
  if (!out) return strdup("");
  size_t k = 0;
  for (int i = 0; i < len; i++) {
    uint32_t cp = u16[i];
    if (cp >= 0xD800 && cp <= 0xDBFF && (i + 1) < len) {
      uint32_t lo = u16[i + 1];
      if (lo >= 0xDC00 && lo <= 0xDFFF) {
        cp = 0x10000 + (((cp - 0xD800) << 10) | (lo - 0xDC00));
        i++;
      }
    }
    if (cp < 0x80) {
      out[k++] = (char)cp;
    } else if (cp < 0x800) {
      out[k++] = (char)(0xC0 | (cp >> 6));
      out[k++] = (char)(0x80 | (cp & 0x3F));
    } else if (cp <= 0xFFFF) {
      out[k++] = (char)(0xE0 | (cp >> 12));
      out[k++] = (char)(0x80 | ((cp >> 6) & 0x3F));
      out[k++] = (char)(0x80 | (cp & 0x3F));
    } else {
      out[k++] = (char)(0xF0 | (cp >> 18));
      out[k++] = (char)(0x80 | ((cp >> 12) & 0x3F));
      out[k++] = (char)(0x80 | ((cp >> 6) & 0x3F));
      out[k++] = (char)(0x80 | (cp & 0x3F));
    }
  }
  out[k] = '\0';
  return out;
}

void *jni_make_string(const char *utf) {
  FakeString *s = calloc(1, sizeof(FakeString));
  s->tag = TAG_STRING;
  s->utf = strdup(utf ? utf : "");
  s->u16 = NULL;
  s->u16_len = 0;
  return s;
}

static const char *str_of(void *obj) {
  FakeString *s = (FakeString *)obj;
  return (s && s->tag == TAG_STRING && s->utf) ? s->utf : "";
}

static const char *cls_of(void *cls) {
  FakeClass *c = (FakeClass *)cls;
  return (c && c->tag == TAG_CLASS) ? c->name : "";
}

static void *make_pri_arr(const void *data, int len, int elem_size) {
  FakePriArray *a = calloc(1, sizeof(FakePriArray));
  a->tag = TAG_PRIARR;
  a->len = len;
  a->elem_size = elem_size;
  if (len > 0 && elem_size > 0) {
    a->data = malloc((size_t)len * (size_t)elem_size);
    if (data) memcpy(a->data, data, (size_t)len * (size_t)elem_size);
    else memset(a->data, 0, (size_t)len * (size_t)elem_size);
  }
  return a;
}

void *jni_make_byte_array(const void *data, int len) { return make_pri_arr(data, len, 1); }
void *jni_make_int_array(const int32_t *data, int len) { return make_pri_arr(data, len, 4); }
void *jni_make_float_array(const float *data, int len) { return make_pri_arr(data, len, 4); }

const void *jni_pri_array_data(void *arr, int *out_len) {
  FakePriArray *a = (FakePriArray *)arr;
  if (!a || a->tag != TAG_PRIARR) {
    if (out_len) *out_len = 0;
    return NULL;
  }
  if (out_len) *out_len = a->len;
  return a->data;
}

const char *jni_string_utf8(void *str) { return str_of(str); }

void jni_free_temp(void *obj) {
  if (!obj) return;
  uint32_t tag = *(uint32_t *)obj;
  if (tag == TAG_STRING) {
    FakeString *s = (FakeString *)obj;
    s->tag = 0;
    free(s->utf);
    free(s->u16);
    free(s);
  } else if (tag == TAG_PRIARR) {
    FakePriArray *a = (FakePriArray *)obj;
    a->tag = 0;
    free(a->data);
    free(a);
  }
}

/* ---- JNI Table Entries ---- */
static int   jni_GetVersion(void *e) { (void)e; return JNI_VERSION_1_6; }
static void *jni_FindClass(void *e, const char *name) { (void)e; return intern_class(name); }
static void *jni_GetObjectClass(void *e, void *obj) {
  (void)e;
  if (!obj) return intern_class("java/lang/Object");
  uint32_t tag = *(uint32_t *)obj;
  if (tag == TAG_STRING) return intern_class("java/lang/String");
  if (tag == TAG_CLASS)  return obj;
  if (tag == TAG_OBJECT) return intern_class(((FakeObject *)obj)->label);
  return intern_class("java/lang/Object");
}
static int jni_IsInstanceOf(void *e, void *obj, void *cls) { (void)e; (void)obj; (void)cls; return 1; }
static void *jni_GetMethodID(void *e, void *cls, const char *name, const char *sig) {
  (void)e; return get_id(cls_of(cls), name, sig);
}
static void *jni_GetStaticMethodID(void *e, void *cls, const char *name, const char *sig) {
  (void)e; return get_id(cls_of(cls), name, sig);
}
static void *jni_GetFieldID(void *e, void *cls, const char *name, const char *sig) {
  (void)e; return get_id(cls_of(cls), name, sig);
}
static void *jni_GetStaticFieldID(void *e, void *cls, const char *name, const char *sig) {
  (void)e; return get_id(cls_of(cls), name, sig);
}

static void *jni_NewGlobalRef(void *e, void *o) { (void)e; return o; }
static void  jni_DeleteGlobalRef(void *e, void *o) { (void)e; (void)o; }
static void  jni_DeleteLocalRef(void *e, void *o) { (void)e; (void)o; }
static void *jni_NewLocalRef(void *e, void *o) { (void)e; return o; }
static int   jni_PushLocalFrame(void *e, int cap) { (void)e; (void)cap; return 0; }
static void *jni_PopLocalFrame(void *e, void *res) { (void)e; return res; }
static int   jni_EnsureLocalCapacity(void *e, int cap) { (void)e; (void)cap; return 0; }
static int   jni_IsSameObject(void *e, void *a, void *b) { (void)e; return a == b; }
static int   jni_ExceptionCheck(void *e) { (void)e; return 0; }
static void *jni_ExceptionOccurred(void *e) { (void)e; return NULL; }
static void  jni_ExceptionClear(void *e) { (void)e; }
static void  jni_ExceptionDescribe(void *e) { (void)e; }
static void  jni_FatalError(void *e, const char *msg) {
  (void)e;
  LOGF("jni", "JNI FatalError: %s", msg ? msg : "(null)");
}

static void *jni_AllocObject(void *e, void *cls) {
  (void)e;
  return jni_make_object(cls_of(cls));
}
static void *jni_NewObjectV(void *e, void *cls, void *mid, va_list va) {
  (void)e; (void)mid; (void)va;
  return jni_make_object(cls_of(cls));
}
static void *jni_NewObject(void *e, void *cls, void *mid, ...) {
  (void)e; (void)mid;
  return jni_make_object(cls_of(cls));
}
static void *jni_NewObjectA(void *e, void *cls, void *mid, const void *args) {
  (void)e; (void)mid; (void)args;
  return jni_make_object(cls_of(cls));
}
static int   jni_MonitorEnter(void *e, void *o) { (void)e; (void)o; return 0; }
static int   jni_MonitorExit(void *e, void *o)  { (void)e; (void)o; return 0; }
static void *jni_NewWeakGlobalRef(void *e, void *o) { (void)e; return o; }
static void  jni_DeleteWeakGlobalRef(void *e, void *o) { (void)e; (void)o; }

static void *jni_NewString(void *e, const uint16_t *chars, int len) {
  (void)e;
  FakeString *s = calloc(1, sizeof(FakeString));
  s->tag = TAG_STRING;
  s->utf = vk_utf16_to_utf8(chars, len);
  int n = (chars && len > 0) ? len : 0;
  s->u16 = (uint16_t *)malloc((size_t)(n + 1) * sizeof(uint16_t));
  if (s->u16) {
    if (n > 0) memcpy(s->u16, chars, (size_t)n * sizeof(uint16_t));
    s->u16[n] = 0;
  }
  s->u16_len = n;
  return s;
}
static int jni_GetStringLength(void *e, void *obj) {
  (void)e;
  FakeString *s = (FakeString *)obj;
  if (!s || s->tag != TAG_STRING) return 0;
  ensure_u16(s);
  return s->u16_len;
}
static const uint16_t *jni_GetStringChars(void *e, void *obj, uint8_t *iscopy) {
  (void)e;
  if (iscopy) *iscopy = 0;
  FakeString *s = (FakeString *)obj;
  if (!s || s->tag != TAG_STRING) return k_empty_u16;
  ensure_u16(s);
  return s->u16 ? s->u16 : k_empty_u16;
}
static void jni_ReleaseStringChars(void *e, void *obj, const uint16_t *chars) {
  (void)e; (void)obj; (void)chars;
}
static void jni_GetStringRegion(void *e, void *obj, int start, int len, uint16_t *buf) {
  (void)e;
  FakeString *s = (FakeString *)obj;
  if (!s || s->tag != TAG_STRING || !buf) return;
  ensure_u16(s);
  if (s->u16 && start >= 0 && start <= s->u16_len) {
    int n = (start + len <= s->u16_len) ? len : (s->u16_len - start);
    if (n > 0) memcpy(buf, s->u16 + start, (size_t)n * sizeof(uint16_t));
  }
}

static void *jni_NewStringUTF(void *e, const char *utf) { (void)e; return jni_make_string(utf); }
static const char *jni_GetStringUTFChars(void *e, void *s, uint8_t *iscopy) {
  (void)e; if (iscopy) *iscopy = 0; return str_of(s);
}
static void  jni_ReleaseStringUTFChars(void *e, void *s, const char *c) { (void)e; (void)s; (void)c; }
static int   jni_GetStringUTFLength(void *e, void *s) { (void)e; return (int)strlen(str_of(s)); }
static void  jni_GetStringUTFRegion(void *e, void *s, int start, int len, char *buf) {
  (void)e;
  const char *u = str_of(s);
  int sl = (int)strlen(u);
  if (buf && start >= 0 && start <= sl) {
    int n = (start + len <= sl) ? len : (sl - start);
    if (n > 0) memcpy(buf, u + start, (size_t)n);
    buf[n] = '\0';
  }
}

static int jni_GetArrayLength(void *e, void *arr) {
  (void)e;
  if (!arr) return 0;
  uint32_t tag = *(uint32_t *)arr;
  if (tag == TAG_PRIARR) return ((FakePriArray *)arr)->len;
  if (tag == TAG_OBJARR) return ((FakeObjArray *)arr)->len;
  return 0;
}
static void *jni_NewByteArray(void *e, int len)  { (void)e; return make_pri_arr(NULL, len, 1); }
static void *jni_NewShortArray(void *e, int len) { (void)e; return make_pri_arr(NULL, len, 2); }
static void *jni_NewIntArray(void *e, int len)   { (void)e; return make_pri_arr(NULL, len, 4); }
static void *jni_NewLongArray(void *e, int len)  { (void)e; return make_pri_arr(NULL, len, 8); }
static void *jni_NewFloatArray(void *e, int len) { (void)e; return make_pri_arr(NULL, len, 4); }

static void *jni_GetPriArrayElements(void *e, void *arr, uint8_t *iscopy) {
  (void)e; if (iscopy) *iscopy = 0;
  FakePriArray *a = (FakePriArray *)arr;
  return (a && a->tag == TAG_PRIARR) ? a->data : NULL;
}
static void jni_ReleasePriArrayElements(void *e, void *arr, void *elems, int mode) {
  (void)e; (void)arr; (void)elems; (void)mode;
}
static void jni_GetPriArrayRegion(void *e, void *arr, int start, int len, void *buf) {
  (void)e;
  FakePriArray *a = (FakePriArray *)arr;
  if (a && a->tag == TAG_PRIARR && a->data && buf && start >= 0 && start + len <= a->len)
    memcpy(buf, (uint8_t *)a->data + (size_t)start * (size_t)a->elem_size, (size_t)len * (size_t)a->elem_size);
}
static void jni_SetPriArrayRegion(void *e, void *arr, int start, int len, const void *buf) {
  (void)e;
  FakePriArray *a = (FakePriArray *)arr;
  if (a && a->tag == TAG_PRIARR && a->data && buf && start >= 0 && start + len <= a->len)
    memcpy((uint8_t *)a->data + (size_t)start * (size_t)a->elem_size, buf, (size_t)len * (size_t)a->elem_size);
}

static void *jni_NewObjectArray(void *e, int len, void *cls, void *init) {
  (void)e; (void)cls;
  FakeObjArray *a = calloc(1, sizeof(FakeObjArray));
  a->tag = TAG_OBJARR;
  a->len = len;
  a->items = calloc((size_t)(len > 0 ? len : 1), sizeof(void *));
  for (int i = 0; i < len; i++) a->items[i] = init;
  return a;
}
static void *jni_GetObjectArrayElement(void *e, void *arr, int idx) {
  (void)e;
  FakeObjArray *a = (FakeObjArray *)arr;
  if (a && a->tag == TAG_OBJARR && idx >= 0 && idx < a->len) return a->items[idx];
  return NULL;
}
static void jni_SetObjectArrayElement(void *e, void *arr, int idx, void *val) {
  (void)e;
  FakeObjArray *a = (FakeObjArray *)arr;
  if (a && a->tag == TAG_OBJARR && idx >= 0 && idx < a->len) a->items[idx] = val;
}

/* ---- Cocos2d-x JNI method dispatch ---- */
static void *dispatch_object(FakeID *id, va_list va) {
  if (!id || id->tag != TAG_ID) {
    LOGW("jni", "Invalid/NULL methodID in dispatch_object (%p)", (const void *)id);
    return NULL;
  }
  if (!strcmp(id->name, "getClassLoader")) return jni_make_object("java/lang/ClassLoader");
  if (!strcmp(id->name, "getActivity"))    return jni_make_activity_object();
  if (!strcmp(id->name, "loadClass")) {
    void *s = va_arg(va, void *);
    return intern_class(str_of(s));
  }
  if (!strcmp(id->name, "getCocos2dxWritablePath")) {
    char w[ANDROID_PATH_MAX];
    snprintf(w, sizeof(w), "%s/", android_files_dir());
    return jni_make_string(w);
  }
  if (!strcmp(id->name, "getStoragePath"))
    return jni_make_string(android_files_dir());
  if (!strcmp(id->name, "getUniqueDeviceSeed"))
    return jni_make_string(g_vk_sys.android_id);
  if (!strcmp(id->name, "getCocos2dxPackageName") || !strcmp(id->name, "getPackageName"))
    return jni_make_string(g_vk_sys.package);
  if (!strcmp(id->name, "getCurrentLanguage")) return jni_make_string("vi");
  if (!strcmp(id->name, "getAssetsPath") || !strcmp(id->name, "getApkSourceDir"))
    return jni_make_string(android_apk_path());
  if (!strcmp(id->name, "getAssets")) return jni_make_asset_manager_object();
  if (!strcmp(id->name, "getPackageManager")) return jni_make_object("PackageManager");
  if (!strcmp(id->name, "getPackageInfo")) return jni_make_object("PackageInfo");
  if (!strcmp(id->name, "getApplicationInfo")) return jni_make_object("ApplicationInfo");
  if (!strcmp(id->name, "getDeviceModel")) return jni_make_string(g_vk_sys.device_model);
  if (!strcmp(id->name, "getVersion") || !strcmp(id->name, "getAppVersionName"))
    return jni_make_string(VK_VERSION_NAME);
  if (!strcmp(id->name, "getSystemVersion") || !strcmp(id->name, "getAndroidVersion"))
    return jni_make_string("13");
  if (!strcmp(id->name, "getObbAssetFileDescriptor")) {
    long zeros[3] = {0, 0, 0};
    return make_pri_arr(zeros, 3, 8);
  }
  if (!strcmp(id->name, "getSafeInsets")) {
    int32_t zeros[4] = {0, 0, 0, 0};
    return make_pri_arr(zeros, 4, 4);
  }
  if (!strcmp(id->name, "conversionEncoding")) {
    void *in_arr = va_arg(va, void *);
    void *from_s = va_arg(va, void *);
    void *to_s   = va_arg(va, void *);
    FakePriArray *a = (FakePriArray *)in_arr;
    int len = (a && a->tag == TAG_PRIARR) ? a->len : 0;
    if (g_vk_cfg.trace_jni) {
      LOGI("jni", "conversionEncoding(%s -> %s, len=%d)", str_of(from_s), str_of(to_s), len);
    }
    return (a && a->tag == TAG_PRIARR) ? make_pri_arr(a->data, a->len, 1) : make_pri_arr(NULL, 0, 1);
  }
  if (!strcmp(id->name, "getStringForKey")) {
    (void)va_arg(va, void *);
    void *def = va_arg(va, void *);
    return def ? def : jni_make_string("");
  }
  if (g_vk_cfg.trace_jni || !id->logged) {
    id->logged = 1;
    LOGI("jni", "UNIMPL Obj: %s.%s %s", id->cls, id->name, id->sig);
  }
  return NULL;
}

static juint dispatch_int(FakeID *id, va_list va) {
  if (!id || id->tag != TAG_ID) {
    LOGW("jni", "Invalid/NULL methodID in dispatch_int (%p)", (const void *)id);
    return 0;
  }
  if (!strcmp(id->name, "getDPI")) return 240;
  if (!strcmp(id->name, "getSDKVersion") || !strcmp(id->name, "getAndroidVersion")) return 33;
  if (!strcmp(id->name, "getAppVersionCode")) return VK_VERSION_CODE;
  if (!strcmp(id->name, "getBoolForKey") || !strcmp(id->name, "getIntegerForKey")) {
    (void)va_arg(va, void *);
    return (juint)va_arg(va, int);
  }
  if (!strcmp(id->name, "doesFileExist")) {
    void *s = va_arg(va, void *);
    const char *p = str_of(s);
    if (!p || !p[0]) return 0;
    char buf[ANDROID_PATH_MAX];
    const char *mapped = android_path(p, buf, sizeof(buf));
    struct stat st;
    if (mapped && stat(mapped, &st) == 0) return 1;
    void *a = AAssetManager_open(NULL, p, 0);
    if (a) { AAsset_close(a); return 1; }
    return 0;
  }
  if (!strcmp(id->name, "makeDirectory")) {
    void *s = va_arg(va, void *);
    const char *p = str_of(s);
    if (p && p[0]) {
      char buf[ANDROID_PATH_MAX];
      const char *mapped = android_path(p, buf, sizeof(buf));
      if (mapped) android_mkdir_p(mapped);
    }
    return 1;
  }
  if (!strcmp(id->name, "isCutoutEnabled") || !strcmp(id->name, "isScreenRound") ||
      !strcmp(id->name, "hasSoftKeys") || !strcmp(id->name, "willPlayBackgroundMusic")) {
    return 0;
  }
  if (!strcmp(id->name, "isBackgroundMusicPlaying")) {
    return (juint)vk_audio_is_bgm_playing();
  }
  if (!strcmp(id->name, "playEffect")) {
    void *s = va_arg(va, void *);
    if (!strcmp(id->sig, "(Ljava/lang/String;ZFFF)I")) {
      int loop = va_arg(va, int);
      double pitch = va_arg(va, double);
      double pan   = va_arg(va, double);
      double gain  = va_arg(va, double);
      return (juint)vk_audio_play_effect(str_of(s), loop, (float)pitch, (float)pan, (float)gain);
    }
    if (!strcmp(id->sig, "(Ljava/lang/String;Z)I")) {
      int loop = va_arg(va, int);
      return (juint)vk_audio_play_effect(str_of(s), loop, 1.0f, 0.0f, 1.0f);
    }
    return (juint)vk_audio_play_effect(str_of(s), 0, 1.0f, 0.0f, 1.0f);
  }
  if (!strcmp(id->name, "createEditBox")) {
    int left = va_arg(va, int);
    int top  = va_arg(va, int);
    int w    = va_arg(va, int);
    int h    = va_arg(va, int);
    double scale_x = va_arg(va, double);
    return (juint)vk_editbox_create(left, top, w, h, (float)scale_x);
  }
  if (!strcmp(id->name, "isNetworkAvailable") || !strcmp(id->name, "isWifiConnected")) {
    if (g_vk_cfg.trace_jni) LOGI("jni", "Net check %s -> 0 (offline)", id->name);
    return 0;
  }
  if (!strcmp(id->name, "createBitmapWithStatusBar")) return 0;
  if (!strcmp(id->name, "createTextBitmapShadowStroke")) {
    void *bytes_arr    = va_arg(va, void *);
    void *font_str     = va_arg(va, void *);
    int fontSize       = va_arg(va, int);
    int tintR          = va_arg(va, int);
    int tintG          = va_arg(va, int);
    int tintB          = va_arg(va, int);
    int tintA          = va_arg(va, int);
    int alignment      = va_arg(va, int);
    int width          = va_arg(va, int);
    int height         = va_arg(va, int);
    double extraF      = va_arg(va, double);
    int shadow         = va_arg(va, int);
    double shadowDX    = va_arg(va, double);
    double shadowDY    = va_arg(va, double);
    double shadowBlur  = va_arg(va, double);
    double shadowOp    = va_arg(va, double);
    int stroke         = va_arg(va, int);
    int strokeR        = va_arg(va, int);
    int strokeG        = va_arg(va, int);
    int strokeB        = va_arg(va, int);
    int strokeA        = va_arg(va, int);
    double strokeSize  = va_arg(va, double);
    int enableWrap     = va_arg(va, int);
    int overflow       = va_arg(va, int);
    int len = 0;
    const uint8_t *utf8 = (const uint8_t *)jni_pri_array_data(bytes_arr, &len);
    return (juint)vk_create_text_bitmap_shadow_stroke(
        utf8, len, str_of(font_str), fontSize,
        tintR, tintG, tintB, tintA, alignment, width, height, (float)extraF,
        shadow, (float)shadowDX, (float)shadowDY, (float)shadowBlur, (float)shadowOp,
        stroke, strokeR, strokeG, strokeB, strokeA, (float)strokeSize,
        enableWrap, overflow);
  }
  if (g_vk_cfg.trace_jni || !id->logged) {
    id->logged = 1;
    LOGI("jni", "UNIMPL Int: %s.%s %s", id->cls, id->name, id->sig);
  }
  return 0;
}

static float dispatch_float(FakeID *id, va_list va) {
  if (!id || id->tag != TAG_ID) {
    LOGW("jni", "Invalid/NULL methodID in dispatch_float (%p)", (const void *)id);
    return 0.0f;
  }
  if (!strcmp(id->name, "getFloatForKey")) {
    (void)va_arg(va, void *);
    return (float)va_arg(va, double);
  }
  if (!strcmp(id->name, "getBackgroundMusicVolume")) return vk_audio_get_bgm_volume();
  if (!strcmp(id->name, "getEffectsVolume"))         return vk_audio_get_effects_volume();
  if (!strcmp(id->name, "getBatteryLevel")) {
    u32 pct = 100;
    if (R_SUCCEEDED(psmGetBatteryChargePercentage(&pct))) {
      if (pct > 100) pct = 100;
      return (float)pct;
    }
    return 100.0f;
  }
  if (g_vk_cfg.trace_jni || !id->logged) {
    id->logged = 1;
    LOGI("jni", "UNIMPL Float: %s.%s %s", id->cls, id->name, id->sig);
  }
  return 0.0f;
}

static double dispatch_double(FakeID *id, va_list va) {
  if (!id || id->tag != TAG_ID) {
    LOGW("jni", "Invalid/NULL methodID in dispatch_double (%p)", (const void *)id);
    return 0.0;
  }
  if (!strcmp(id->name, "getDoubleForKey")) {
    (void)va_arg(va, void *);
    return va_arg(va, double);
  }
  if (g_vk_cfg.trace_jni || !id->logged) {
    id->logged = 1;
    LOGI("jni", "UNIMPL Double: %s.%s %s", id->cls, id->name, id->sig);
  }
  return 0.0;
}

static int is_benign_void_method(const char *name) {
  static const char *const k_noop[] = {
    "setKeepScreenOn", "setProcessID", "setFrameSize",
    "onSceneLoaderBegin", "onSceneLoaderEnd", "onShaderLoaderBegin", "onShaderLoaderEnd",
    "setScreenBrightness", "setAccelerometerInterval",
    "setFont", "setFontColor", "setPlaceholderFont", "setPlaceholderFontColor",
    "setEditBoxViewRect", "setTextHorizontalAlignment",
    "setBoolForKey", "setIntegerForKey", "setFloatForKey",
    "setDoubleForKey", "setStringForKey", "deleteValueForKey",
    "setAnimationInterval"
  };
  for (unsigned i = 0; i < sizeof(k_noop) / sizeof(*k_noop); i++) {
    if (!strcmp(name, k_noop[i])) return 1;
  }
  return 0;
}

static int jni_mem_readable(uintptr_t addr, size_t len) {
  if (addr < 0x10000 || (addr & 7) != 0) return 0;
  MemoryInfo mi; u32 pi;
  if (R_FAILED(svcQueryMemory(&mi, &pi, addr))) return 0;
  if (mi.type == MemType_Unmapped || (mi.perm & Perm_R) == 0) return 0;
  return (addr + len <= (uintptr_t)mi.addr + mi.size);
}

static void jni_log_backtrace(const char *tag_fn) {
  LOGW("jni", "Backtrace at %s:", tag_fn);
  uintptr_t fp = (uintptr_t)__builtin_frame_address(0);
  for (int d = 0; d < 12 && fp; d++) {
    if (!jni_mem_readable(fp, 16)) break;
    uintptr_t next = ((uintptr_t *)fp)[0];
    uintptr_t ret  = ((uintptr_t *)fp)[1];
    if (!ret) break;
    char mod[64];
    uintptr_t base = 0;
    if (crash_resolve_module(ret, mod, sizeof(mod), &base)) {
      LOGW("jni", "  #%02d %s + 0x%lx", d, mod, (unsigned long)(ret - base));
    } else {
      LOGW("jni", "  #%02d 0x%lx", d, (unsigned long)ret);
    }
    if (next <= fp) break;
    fp = next;
  }
}

static void dispatch_void(FakeID *id, va_list va) {
  if (!id || id->tag != TAG_ID) {
    LOGW("jni", "Invalid/NULL methodID in dispatch_void (%p)", (const void *)id);
    return;
  }
  /* Audio BGM & SFX */
  if (!strcmp(id->name, "preloadBackgroundMusic"))   { vk_audio_preload_bgm(str_of(va_arg(va, void *))); return; }
  if (!strcmp(id->name, "playBackgroundMusic"))      { void *s = va_arg(va, void *); int loop = va_arg(va, int); vk_audio_play_bgm(str_of(s), loop); return; }
  if (!strcmp(id->name, "stopBackgroundMusic"))      { vk_audio_stop_bgm(); return; }
  if (!strcmp(id->name, "pauseBackgroundMusic"))     { vk_audio_pause_bgm(); return; }
  if (!strcmp(id->name, "resumeBackgroundMusic"))    { vk_audio_resume_bgm(); return; }
  if (!strcmp(id->name, "rewindBackgroundMusic"))    { vk_audio_rewind_bgm(); return; }
  if (!strcmp(id->name, "setBackgroundMusicVolume")) { vk_audio_set_bgm_volume((float)va_arg(va, double)); return; }
  if (!strcmp(id->name, "preloadEffect"))            { vk_audio_preload_effect(str_of(va_arg(va, void *))); return; }
  if (!strcmp(id->name, "stopEffect"))               { vk_audio_stop_effect(va_arg(va, int)); return; }
  if (!strcmp(id->name, "pauseEffect"))              { vk_audio_pause_effect(va_arg(va, int)); return; }
  if (!strcmp(id->name, "resumeEffect"))             { vk_audio_resume_effect(va_arg(va, int)); return; }
  if (!strcmp(id->name, "pauseAllEffects"))          { vk_audio_pause_all_effects(); return; }
  if (!strcmp(id->name, "resumeAllEffects"))         { vk_audio_resume_all_effects(); return; }
  if (!strcmp(id->name, "stopAllEffects"))           { vk_audio_stop_all_effects(); return; }
  if (!strcmp(id->name, "unloadEffect"))             { vk_audio_unload_effect(str_of(va_arg(va, void *))); return; }
  if (!strcmp(id->name, "setEffectsVolume"))         { vk_audio_set_effects_volume((float)va_arg(va, double)); return; }

  /* EditBox */
  if (!strcmp(id->name, "removeEditBox"))      { vk_editbox_remove(va_arg(va, int)); return; }
  if (!strcmp(id->name, "setText"))            { int idx = va_arg(va, int); vk_editbox_set_text(idx, str_of(va_arg(va, void *))); return; }
  if (!strcmp(id->name, "setPlaceHolderText")) { int idx = va_arg(va, int); vk_editbox_set_placeholder(idx, str_of(va_arg(va, void *))); return; }
  if (!strcmp(id->name, "setMaxLength"))       { int idx = va_arg(va, int); vk_editbox_set_max_length(idx, va_arg(va, int)); return; }
  if (!strcmp(id->name, "setInputMode"))       { int idx = va_arg(va, int); vk_editbox_set_input_mode(idx, va_arg(va, int)); return; }
  if (!strcmp(id->name, "setInputFlag"))       { int idx = va_arg(va, int); vk_editbox_set_input_flag(idx, va_arg(va, int)); return; }
  if (!strcmp(id->name, "setReturnType"))      { int idx = va_arg(va, int); vk_editbox_set_return_type(idx, va_arg(va, int)); return; }
  if (!strcmp(id->name, "setVisible"))         { int idx = va_arg(va, int); vk_editbox_set_visible(idx, va_arg(va, int)); return; }
  if (!strcmp(id->name, "openKeyboard"))       { vk_editbox_open_keyboard(va_arg(va, int)); return; }
  if (!strcmp(id->name, "closeKeyboard"))      { vk_editbox_close_keyboard(va_arg(va, int)); return; }
  if (!strcmp(id->name, "ensureServerDataExtracted")) { android_ensure_server_data_ini(); return; }

  if (!strcmp(id->name, "silentTerminateApp") ||
      !strcmp(id->name, "notifyAndExitCheatDetected") ||
      !strcmp(id->name, "notifyAndExitCheatDetectedWithReason") ||
      !strcmp(id->name, "terminateProcess")) {
    jni_log_backtrace(id->name);
  }
  if (is_benign_void_method(id->name)) return;
  if (g_vk_cfg.trace_jni || !id->logged) {
    id->logged = 1;
    LOGI("jni", "UNIMPL Void: %s.%s %s", id->cls, id->name, id->sig);
  }
}

static void *jni_CallObjectMethodV(void *e, void *o, void *mid, va_list va) { (void)e;(void)o; return dispatch_object((FakeID *)mid, va); }
static void *jni_CallObjectMethod(void *e, void *o, void *mid, ...) { va_list va; va_start(va, mid); void *r = jni_CallObjectMethodV(e, o, mid, va); va_end(va); return r; }
static void *jni_CallStaticObjectMethodV(void *e, void *c, void *mid, va_list va) { (void)e;(void)c; return dispatch_object((FakeID *)mid, va); }
static void *jni_CallStaticObjectMethod(void *e, void *c, void *mid, ...) { va_list va; va_start(va, mid); void *r = jni_CallStaticObjectMethodV(e, c, mid, va); va_end(va); return r; }

static juint jni_CallIntMethodV(void *e, void *o, void *mid, va_list va) { (void)e;(void)o; return dispatch_int((FakeID *)mid, va); }
static juint jni_CallIntMethod(void *e, void *o, void *mid, ...) { va_list va; va_start(va, mid); juint r = jni_CallIntMethodV(e, o, mid, va); va_end(va); return r; }
static juint jni_CallStaticIntMethodV(void *e, void *c, void *mid, va_list va) { (void)e;(void)c; return dispatch_int((FakeID *)mid, va); }
static juint jni_CallStaticIntMethod(void *e, void *c, void *mid, ...) { va_list va; va_start(va, mid); juint r = jni_CallStaticIntMethodV(e, c, mid, va); va_end(va); return r; }

static float jni_CallFloatMethodV(void *e, void *o, void *mid, va_list va) { (void)e;(void)o; return dispatch_float((FakeID *)mid, va); }
static float jni_CallFloatMethod(void *e, void *o, void *mid, ...) { va_list va; va_start(va, mid); float r = jni_CallFloatMethodV(e, o, mid, va); va_end(va); return r; }
static float jni_CallStaticFloatMethodV(void *e, void *c, void *mid, va_list va) { (void)e;(void)c; return dispatch_float((FakeID *)mid, va); }
static float jni_CallStaticFloatMethod(void *e, void *c, void *mid, ...) { va_list va; va_start(va, mid); float r = jni_CallStaticFloatMethodV(e, c, mid, va); va_end(va); return r; }

static double jni_CallDoubleMethodV(void *e, void *o, void *mid, va_list va) { (void)e;(void)o; return dispatch_double((FakeID *)mid, va); }
static double jni_CallDoubleMethod(void *e, void *o, void *mid, ...) { va_list va; va_start(va, mid); double r = jni_CallDoubleMethodV(e, o, mid, va); va_end(va); return r; }
static double jni_CallStaticDoubleMethodV(void *e, void *c, void *mid, va_list va) { (void)e;(void)c; return dispatch_double((FakeID *)mid, va); }
static double jni_CallStaticDoubleMethod(void *e, void *c, void *mid, ...) { va_list va; va_start(va, mid); double r = jni_CallStaticDoubleMethodV(e, c, mid, va); va_end(va); return r; }

static void jni_CallVoidMethodV(void *e, void *o, void *mid, va_list va) { (void)e;(void)o; dispatch_void((FakeID *)mid, va); }
static void jni_CallVoidMethod(void *e, void *o, void *mid, ...) { va_list va; va_start(va, mid); jni_CallVoidMethodV(e, o, mid, va); va_end(va); }
static void jni_CallStaticVoidMethodV(void *e, void *c, void *mid, va_list va) { (void)e;(void)c; dispatch_void((FakeID *)mid, va); }
static void jni_CallStaticVoidMethod(void *e, void *c, void *mid, ...) { va_list va; va_start(va, mid); jni_CallStaticVoidMethodV(e, c, mid, va); va_end(va); }

static void *jni_GetObjectField(void *e, void *o, void *fid) {
  (void)e; (void)o;
  FakeID *id = (FakeID *)fid;
  if (id && id->tag == TAG_ID && !strcmp(id->name, "signatures")) {
    return jni_NewObjectArray(e, 0, NULL, NULL);
  }
  return NULL;
}

static int jni_GetStaticIntField(void *e, void *c, void *fid) {
  (void)e; (void)c;
  FakeID *id = (FakeID *)fid;
  if (id && id->tag == TAG_ID && !strcmp(id->name, "SDK_INT")) return 33;
  return 0;
}

static int jni_RegisterNatives(void *e, void *cls, const void *methods, int n) {
  (void)e; (void)methods;
  LOGI("jni", "RegisterNatives(%s, n=%d)", cls_of(cls), n);
  return 0;
}

static int jni_GetJavaVM(void *e, void **vm) { (void)e; if (vm) *vm = fake_vm; return JNI_OK; }

static void *jni_env_table[240];
static void *jni_vm_table[8];
static void *g_env_ptr = jni_env_table;
static void *g_vm_ptr  = jni_vm_table;
void *fake_env = &g_env_ptr;
void *fake_vm  = &g_vm_ptr;

static int vm_GetEnv(void *vm, void **penv, int ver) {
  (void)vm; (void)ver;
  if (penv) *penv = fake_env;
  return JNI_OK;
}
static int vm_AttachCurrentThread(void *vm, void **penv, void *args) {
  (void)vm; (void)args;
  if (penv) *penv = fake_env;
  return JNI_OK;
}
static int vm_DetachCurrentThread(void *vm) { (void)vm; return JNI_OK; }
static int vm_DestroyJavaVM(void *vm) { (void)vm; return JNI_OK; }

#define DEF_UNIMPL(n) \
  static uintptr_t jni_unimpl_##n(void) { \
    static uint8_t logged = 0; \
    if (!logged) { logged = 1; LOGW("jni", "UNIMPL JNIEnv slot %d called!", n); } \
    return 0; \
  }
#define DEF_UNIMPL_10(p) \
  DEF_UNIMPL(p##0) DEF_UNIMPL(p##1) DEF_UNIMPL(p##2) DEF_UNIMPL(p##3) DEF_UNIMPL(p##4) \
  DEF_UNIMPL(p##5) DEF_UNIMPL(p##6) DEF_UNIMPL(p##7) DEF_UNIMPL(p##8) DEF_UNIMPL(p##9)

DEF_UNIMPL(0) DEF_UNIMPL(1) DEF_UNIMPL(2) DEF_UNIMPL(3) DEF_UNIMPL(4)
DEF_UNIMPL(5) DEF_UNIMPL(6) DEF_UNIMPL(7) DEF_UNIMPL(8) DEF_UNIMPL(9)
DEF_UNIMPL_10(1)  DEF_UNIMPL_10(2)  DEF_UNIMPL_10(3)  DEF_UNIMPL_10(4)  DEF_UNIMPL_10(5)
DEF_UNIMPL_10(6)  DEF_UNIMPL_10(7)  DEF_UNIMPL_10(8)  DEF_UNIMPL_10(9)  DEF_UNIMPL_10(10)
DEF_UNIMPL_10(11) DEF_UNIMPL_10(12) DEF_UNIMPL_10(13) DEF_UNIMPL_10(14) DEF_UNIMPL_10(15)
DEF_UNIMPL_10(16) DEF_UNIMPL_10(17) DEF_UNIMPL_10(18) DEF_UNIMPL_10(19) DEF_UNIMPL_10(20)
DEF_UNIMPL_10(21) DEF_UNIMPL_10(22) DEF_UNIMPL_10(23)

#define REG_UNIMPL(n) jni_env_table[n] = (void *)&jni_unimpl_##n;
#define REG_UNIMPL_10(p) \
  REG_UNIMPL(p##0) REG_UNIMPL(p##1) REG_UNIMPL(p##2) REG_UNIMPL(p##3) REG_UNIMPL(p##4) \
  REG_UNIMPL(p##5) REG_UNIMPL(p##6) REG_UNIMPL(p##7) REG_UNIMPL(p##8) REG_UNIMPL(p##9)

void jni_init(void) {
  REG_UNIMPL(0) REG_UNIMPL(1) REG_UNIMPL(2) REG_UNIMPL(3) REG_UNIMPL(4)
  REG_UNIMPL(5) REG_UNIMPL(6) REG_UNIMPL(7) REG_UNIMPL(8) REG_UNIMPL(9)
  REG_UNIMPL_10(1)  REG_UNIMPL_10(2)  REG_UNIMPL_10(3)  REG_UNIMPL_10(4)  REG_UNIMPL_10(5)
  REG_UNIMPL_10(6)  REG_UNIMPL_10(7)  REG_UNIMPL_10(8)  REG_UNIMPL_10(9)  REG_UNIMPL_10(10)
  REG_UNIMPL_10(11) REG_UNIMPL_10(12) REG_UNIMPL_10(13) REG_UNIMPL_10(14) REG_UNIMPL_10(15)
  REG_UNIMPL_10(16) REG_UNIMPL_10(17) REG_UNIMPL_10(18) REG_UNIMPL_10(19) REG_UNIMPL_10(20)
  REG_UNIMPL_10(21) REG_UNIMPL_10(22) REG_UNIMPL_10(23)

  jni_env_table[4]   = (void *)&jni_GetVersion;
  jni_env_table[6]   = (void *)&jni_FindClass;
  jni_env_table[15]  = (void *)&jni_ExceptionOccurred;
  jni_env_table[16]  = (void *)&jni_ExceptionDescribe;
  jni_env_table[17]  = (void *)&jni_ExceptionClear;
  jni_env_table[18]  = (void *)&jni_FatalError;
  jni_env_table[19]  = (void *)&jni_PushLocalFrame;
  jni_env_table[20]  = (void *)&jni_PopLocalFrame;
  jni_env_table[21]  = (void *)&jni_NewGlobalRef;
  jni_env_table[22]  = (void *)&jni_DeleteGlobalRef;
  jni_env_table[23]  = (void *)&jni_DeleteLocalRef;
  jni_env_table[24]  = (void *)&jni_IsSameObject;
  jni_env_table[25]  = (void *)&jni_NewLocalRef;
  jni_env_table[26]  = (void *)&jni_EnsureLocalCapacity;
  jni_env_table[27]  = (void *)&jni_AllocObject;
  jni_env_table[28]  = (void *)&jni_NewObject;
  jni_env_table[29]  = (void *)&jni_NewObjectV;
  jni_env_table[30]  = (void *)&jni_NewObjectA;
  jni_env_table[31]  = (void *)&jni_GetObjectClass;
  jni_env_table[32]  = (void *)&jni_IsInstanceOf;
  jni_env_table[33]  = (void *)&jni_GetMethodID;

  jni_env_table[34]  = (void *)&jni_CallObjectMethod;
  jni_env_table[35]  = (void *)&jni_CallObjectMethodV;
  jni_env_table[37]  = (void *)&jni_CallIntMethod;       /* CallBooleanMethod */
  jni_env_table[38]  = (void *)&jni_CallIntMethodV;
  jni_env_table[49]  = (void *)&jni_CallIntMethod;
  jni_env_table[50]  = (void *)&jni_CallIntMethodV;
  jni_env_table[52]  = (void *)&jni_CallIntMethod;       /* CallLongMethod (juint 64-bit) */
  jni_env_table[53]  = (void *)&jni_CallIntMethodV;
  jni_env_table[55]  = (void *)&jni_CallFloatMethod;
  jni_env_table[56]  = (void *)&jni_CallFloatMethodV;
  jni_env_table[58]  = (void *)&jni_CallDoubleMethod;
  jni_env_table[59]  = (void *)&jni_CallDoubleMethodV;
  jni_env_table[61]  = (void *)&jni_CallVoidMethod;
  jni_env_table[62]  = (void *)&jni_CallVoidMethodV;

  jni_env_table[94]  = (void *)&jni_GetFieldID;
  jni_env_table[95]  = (void *)&jni_GetObjectField;
  jni_env_table[113] = (void *)&jni_GetStaticMethodID;
  jni_env_table[114] = (void *)&jni_CallStaticObjectMethod;
  jni_env_table[115] = (void *)&jni_CallStaticObjectMethodV;
  jni_env_table[117] = (void *)&jni_CallStaticIntMethod; /* CallStaticBooleanMethod */
  jni_env_table[118] = (void *)&jni_CallStaticIntMethodV;
  jni_env_table[129] = (void *)&jni_CallStaticIntMethod;
  jni_env_table[130] = (void *)&jni_CallStaticIntMethodV;
  jni_env_table[132] = (void *)&jni_CallStaticIntMethod; /* CallStaticLongMethod */
  jni_env_table[133] = (void *)&jni_CallStaticIntMethodV;
  jni_env_table[135] = (void *)&jni_CallStaticFloatMethod;
  jni_env_table[136] = (void *)&jni_CallStaticFloatMethodV;
  jni_env_table[138] = (void *)&jni_CallStaticDoubleMethod;
  jni_env_table[139] = (void *)&jni_CallStaticDoubleMethodV;
  jni_env_table[141] = (void *)&jni_CallStaticVoidMethod;
  jni_env_table[142] = (void *)&jni_CallStaticVoidMethodV;
  jni_env_table[144] = (void *)&jni_GetStaticFieldID;
  jni_env_table[145] = (void *)&jni_GetObjectField;
  jni_env_table[150] = (void *)&jni_GetStaticIntField;

  jni_env_table[163] = (void *)&jni_NewString;
  jni_env_table[164] = (void *)&jni_GetStringLength;
  jni_env_table[165] = (void *)&jni_GetStringChars;
  jni_env_table[166] = (void *)&jni_ReleaseStringChars;
  jni_env_table[167] = (void *)&jni_NewStringUTF;
  jni_env_table[168] = (void *)&jni_GetStringUTFLength;
  jni_env_table[169] = (void *)&jni_GetStringUTFChars;
  jni_env_table[170] = (void *)&jni_ReleaseStringUTFChars;
  jni_env_table[171] = (void *)&jni_GetArrayLength;
  jni_env_table[172] = (void *)&jni_NewObjectArray;
  jni_env_table[173] = (void *)&jni_GetObjectArrayElement;
  jni_env_table[174] = (void *)&jni_SetObjectArrayElement;
  jni_env_table[175] = (void *)&jni_NewByteArray;   /* NewBooleanArray */
  jni_env_table[176] = (void *)&jni_NewByteArray;
  jni_env_table[178] = (void *)&jni_NewShortArray;
  jni_env_table[179] = (void *)&jni_NewIntArray;
  jni_env_table[180] = (void *)&jni_NewLongArray;
  jni_env_table[181] = (void *)&jni_NewFloatArray;
  jni_env_table[182] = (void *)&jni_NewLongArray;   /* NewDoubleArray (8B) */
  for (int i = 183; i <= 190; i++) jni_env_table[i] = (void *)&jni_GetPriArrayElements;
  for (int i = 191; i <= 198; i++) jni_env_table[i] = (void *)&jni_ReleasePriArrayElements;
  for (int i = 199; i <= 206; i++) jni_env_table[i] = (void *)&jni_GetPriArrayRegion;
  for (int i = 207; i <= 214; i++) jni_env_table[i] = (void *)&jni_SetPriArrayRegion;
  jni_env_table[215] = (void *)&jni_RegisterNatives;
  jni_env_table[217] = (void *)&jni_MonitorEnter;
  jni_env_table[218] = (void *)&jni_MonitorExit;
  jni_env_table[219] = (void *)&jni_GetJavaVM;
  jni_env_table[220] = (void *)&jni_GetStringRegion;
  jni_env_table[221] = (void *)&jni_GetStringUTFRegion;
  jni_env_table[222] = (void *)&jni_GetPriArrayElements;
  jni_env_table[223] = (void *)&jni_ReleasePriArrayElements;
  jni_env_table[224] = (void *)&jni_GetStringChars;
  jni_env_table[225] = (void *)&jni_ReleaseStringChars;
  jni_env_table[226] = (void *)&jni_NewWeakGlobalRef;
  jni_env_table[227] = (void *)&jni_DeleteWeakGlobalRef;
  jni_env_table[228] = (void *)&jni_ExceptionCheck;

  jni_vm_table[3] = (void *)&vm_DestroyJavaVM;
  jni_vm_table[4] = (void *)&vm_AttachCurrentThread;
  jni_vm_table[5] = (void *)&vm_DetachCurrentThread;
  jni_vm_table[6] = (void *)&vm_GetEnv;
  jni_vm_table[7] = (void *)&vm_AttachCurrentThread;
}
