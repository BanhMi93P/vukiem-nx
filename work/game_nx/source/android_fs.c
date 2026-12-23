/* android_fs.c -- Android path remapping + loose-file AAssetManager (<game_root>/assets/) */
#include "android_fs.h"
#include "config.h"
#include "debug_log.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <switch.h>

static char s_apk[ANDROID_PATH_MAX], s_lib[ANDROID_PATH_MAX], s_files[ANDROID_PATH_MAX],
            s_cache[ANDROID_PATH_MAX], s_ext[ANDROID_PATH_MAX], s_obb[ANDROID_PATH_MAX],
            s_data[ANDROID_PATH_MAX];
static int  s_ready = 0;
static int  g_has_srv_script = 0;
static int  g_has_srv_settings = 0;

static int str_contains_icase(const char *hay, const char *needle) {
  if (!hay || !needle || !needle[0]) return 0;
  size_t nlen = strlen(needle);
  for (const char *p = hay; *p; p++) {
    size_t k = 0;
    while (k < nlen && p[k] && tolower((unsigned char)p[k]) == tolower((unsigned char)needle[k])) k++;
    if (k == nlen) return 1;
  }
  return 0;
}

static int str_eq_icase(const char *a, const char *b) {
  if (!a || !b) return 0;
  while (*a && *b) {
    if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
    a++; b++;
  }
  return (*a == '\0' && *b == '\0');
}

/* Fully transparent RGBA PNGs matching yaoganx.png (66x66) & yaoganz.png (134x134)
 * so the on-screen virtual movement joystick is invisible while HRocker remains active
 * for Left Joy-Con analog stick input. */
volatile int g_vk_rocker_active = 0;
volatile int g_vk_world_painted = 0;

static const uint8_t k_png_yaoganx[] = {
  0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52,
  0x00, 0x00, 0x00, 0x42, 0x00, 0x00, 0x00, 0x42, 0x08, 0x06, 0x00, 0x00, 0x00, 0xe3, 0x54, 0x00,
  0xe8, 0x00, 0x00, 0x00, 0x27, 0x49, 0x44, 0x41, 0x54, 0x78, 0xda, 0xed, 0xc1, 0x01, 0x0d, 0x00,
  0x00, 0x00, 0xc2, 0xa0, 0xf7, 0x4f, 0x6d, 0x0f, 0x07, 0x14, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xf0, 0x63, 0x44, 0x52, 0x00, 0x01,
  0x01, 0x42, 0x5f, 0x10, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82
};

static const uint8_t k_png_yaoganz[] = {
  0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52,
  0x00, 0x00, 0x00, 0x86, 0x00, 0x00, 0x00, 0x86, 0x08, 0x06, 0x00, 0x00, 0x00, 0x18, 0x79, 0xf2,
  0x91, 0x00, 0x00, 0x00, 0x5c, 0x49, 0x44, 0x41, 0x54, 0x78, 0xda, 0xed, 0xc1, 0x01, 0x01, 0x00,
  0x00, 0x00, 0x82, 0x20, 0xff, 0xaf, 0x6e, 0x48, 0x40, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xc0, 0x8b,
  0x01, 0x19, 0x25, 0x00, 0x01, 0xc2, 0x18, 0xcb, 0x0c, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e,
  0x44, 0xae, 0x42, 0x60, 0x82
};

const uint8_t *android_virtual_transparent_png(const char *path, size_t *out_len) {
  if (!path || !path[0]) return NULL;
  const char *base = path;
  for (const char *p = path; *p; p++) {
    if (*p == '/' || *p == '\\') base = p + 1;
  }
  if (str_eq_icase(base, "yaoganx.png")) {
    if (!g_vk_rocker_active) {
      g_vk_rocker_active = 1;
      LOGI("input", "Virtual joystick hidden (yaoganx/yaoganz -> transparent); Left Joy-Con stick active");
    }
    if (out_len) *out_len = sizeof(k_png_yaoganx);
    return k_png_yaoganx;
  }
  if (str_eq_icase(base, "yaoganz.png")) {
    if (!g_vk_rocker_active) {
      g_vk_rocker_active = 1;
      LOGI("input", "Virtual joystick hidden (yaoganx/yaoganz -> transparent); Left Joy-Con stick active");
    }
    if (out_len) *out_len = sizeof(k_png_yaoganz);
    return k_png_yaoganz;
  }
  return NULL;
}

int android_is_virtual_symlink(const char *orig_path, const char *mapped_path) {
  if (!orig_path || !mapped_path) return 0;
  /* A virtual symlink exists when the game requests server_data/pak/<file> or
   * server_data/gl_shader_cache.bin and android_path() redirected it into /data/. */
  if (strstr(mapped_path, "/data/") == NULL || strstr(mapped_path, "/server_data/") != NULL)
    return 0;
  char norm[ANDROID_PATH_MAX];
  const char *s = orig_path;
  if (strchr(orig_path, '\\') != NULL) {
    size_t i = 0;
    for (; orig_path[i] && i + 1 < sizeof(norm); i++)
      norm[i] = (orig_path[i] == '\\') ? '/' : orig_path[i];
    norm[i] = '\0';
    s = norm;
  }
  if (strstr(s, "server_data/pak/") != NULL) return 1;
  if (strstr(s, "server_data/gl_shader_cache.bin") != NULL) return 1;
  return 0;
}

int android_virtual_symlink_target(const char *orig_path, const char *mapped_path, char *out, size_t cap) {
  if (!out || cap == 0 || !android_is_virtual_symlink(orig_path, mapped_path)) return 0;
  char norm[ANDROID_PATH_MAX];
  const char *s = orig_path;
  if (strchr(orig_path, '\\') != NULL) {
    size_t i = 0;
    for (; orig_path[i] && i + 1 < sizeof(norm); i++)
      norm[i] = (orig_path[i] == '\\') ? '/' : orig_path[i];
    norm[i] = '\0';
    s = norm;
  }
  if (strstr(s, "server_data/gl_shader_cache.bin") != NULL) {
    snprintf(out, cap, "../data/gl_shader_cache.bin");
    return 1;
  }
  const char *pk = strstr(s, "server_data/pak/");
  if (pk && pk[16]) {
    snprintf(out, cap, "../../data/%s", pk + 16);
    return 1;
  }
  return 0;
}

int android_fast_missing_read(const char *mapped) {
  if (!mapped) return 0;
  if (!g_has_srv_script && str_contains_icase(mapped, "/server_data/script/")) return 1;
  if (!g_has_srv_settings && str_contains_icase(mapped, "/server_data/settings/")) return 1;
  return 0;
}

void android_note_server_dir_write(const char *mapped) {
  if (!mapped) return;
  if (!g_has_srv_script && str_contains_icase(mapped, "/server_data/script/")) g_has_srv_script = 1;
  if (!g_has_srv_settings && str_contains_icase(mapped, "/server_data/settings/")) g_has_srv_settings = 1;
}

static void build_paths(void) {
  if (s_ready) return;
  const char *pkg = g_vk_sys.package;
  snprintf(s_apk,   sizeof(s_apk),   "/data/app/%s/base.apk", pkg);
  snprintf(s_lib,   sizeof(s_lib),   "/data/app/%s/lib/arm64", pkg);
  snprintf(s_data,  sizeof(s_data),  "/data/user/0/%s", pkg);
  snprintf(s_files, sizeof(s_files), "/data/user/0/%s/files", pkg);
  snprintf(s_cache, sizeof(s_cache), "/data/user/0/%s/cache", pkg);
  snprintf(s_ext,   sizeof(s_ext),   "/storage/emulated/0/Android/data/%s/files", pkg);
  snprintf(s_obb,   sizeof(s_obb),   "/storage/emulated/0/Android/obb/%s", pkg);
  s_ready = 1;
}

const char *android_apk_path(void)      { build_paths(); return s_apk; }
const char *android_lib_dir(void)       { build_paths(); return s_lib; }
const char *android_files_dir(void)     { build_paths(); return s_files; }
const char *android_cache_dir(void)     { build_paths(); return s_cache; }
const char *android_ext_files_dir(void) { build_paths(); return s_ext; }
const char *android_obb_dir(void)       { build_paths(); return s_obb; }
const char *android_data_dir(void)      { build_paths(); return s_data; }

void android_mkdir_p(const char *path) {
  if (!path || !path[0]) return;
  char tmp[ANDROID_PATH_MAX];
  snprintf(tmp, sizeof(tmp), "%s", path);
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

void android_ensure_server_data_ini(void) {
  const char *root = vk_game_root();
  char dir[ANDROID_PATH_MAX], path[ANDROID_PATH_MAX];
  snprintf(dir, sizeof(dir), "%s/server_data/pak", root);
  android_mkdir_p(dir);
  snprintf(path, sizeof(path), "%s/server_data/package.ini", root);
  struct stat st;
  if (stat(path, &st) == 0 && st.st_size > 0) return;

  FILE *f = fopen(path, "w");
  if (!f) {
    LOGW("fs", "Failed to write %s", path);
    return;
  }
  fputs(
    "[Package]\n"
    "Path=\\pak\n"
    "0=maps01.pak\n"
    "1=maps.pak\n"
    "2=qianchonglou.mps\n"
    "3=jingjichang.mps\n"
    "4=yanwuchang.mps\n"
    "5=server_data.pak\n",
    f);
  fclose(f);
  fsdevCommitDevice("sdmc");
  LOGI("fs", "Wrote %s", path);
}

void android_fs_init(void) {
  s_ready = 0;
  build_paths();
  const char *root = vk_game_root();
  char p[ANDROID_PATH_MAX];
  const char *subs[] = { "saves", "saves/jx50ai", "saves/cache", "logs", "data", "server_data/pak" };
  for (unsigned i = 0; i < sizeof(subs) / sizeof(*subs); i++) {
    snprintf(p, sizeof(p), "%s/%s", root, subs[i]);
    android_mkdir_p(p);
  }
  android_ensure_server_data_ini();
  struct stat dst;
  snprintf(p, sizeof(p), "%s/server_data/script", root);
  g_has_srv_script = (stat(p, &dst) == 0 && S_ISDIR(dst.st_mode)) ? 1 : 0;
  snprintf(p, sizeof(p), "%s/server_data/settings", root);
  g_has_srv_settings = (stat(p, &dst) == 0 && S_ISDIR(dst.st_mode)) ? 1 : 0;
}

static const char *strip_dir(const char *in, const char *prefix) {
  size_t n = strlen(prefix);
  if (strncmp(in, prefix, n) != 0) return NULL;
  if (in[n] == '\0') return in + n;
  if (in[n] == '/') {
    while (in[n] == '/') n++;
    return in + n;
  }
  return NULL;
}

static int path_exists_stat(const char *p) {
  struct stat st;
  return (p && p[0] && stat(p, &st) == 0);
}

static const char *map_virtual_subpath(const char *rest, const char *root, char *buf, size_t cap) {
  while (rest && *rest == '/') rest++;
  if (!rest || !rest[0]) {
    snprintf(buf, cap, "%s/saves", root);
    return buf;
  }
  if (!strncmp(rest, "server_data/../data/", 20)) {
    snprintf(buf, cap, "%s/data/%s", root, rest + 20);
    return buf;
  }
  if (!strncmp(rest, "data/", 5) || !strcmp(rest, "data")) {
    snprintf(buf, cap, "%s/%s", root, rest);
    return buf;
  }
  if (!strcmp(rest, "server_data/settings.db") || !strncmp(rest, "server_data/settings.db-", 24)) {
    snprintf(buf, cap, "%s/saves/%s", root, rest + strlen("server_data/"));
    return buf;
  }
  if (!strncmp(rest, "server_data/pak/", 16)) {
    snprintf(buf, cap, "%s/%s", root, rest);
    if (!path_exists_stat(buf)) {
      char alt[ANDROID_PATH_MAX];
      snprintf(alt, sizeof(alt), "%s/data/%s", root, rest + 16);
      if (path_exists_stat(alt)) {
        snprintf(buf, cap, "%s", alt);
      }
    }
    return buf;
  }
  if (!strcmp(rest, "server_data/gl_shader_cache.bin")) {
    snprintf(buf, cap, "%s/%s", root, rest);
    if (!path_exists_stat(buf)) {
      char alt[ANDROID_PATH_MAX];
      snprintf(alt, sizeof(alt), "%s/data/gl_shader_cache.bin", root);
      if (path_exists_stat(alt)) {
        snprintf(buf, cap, "%s", alt);
      }
    }
    return buf;
  }
  if (!strncmp(rest, "server_data/", 12) || !strcmp(rest, "server_data")) {
    snprintf(buf, cap, "%s/%s", root, rest);
    return buf;
  }
  if (!strncmp(rest, "assets/", 7) || !strcmp(rest, "assets")) {
    snprintf(buf, cap, "%s/%s", root, rest);
    return buf;
  }
  {
    static const char *const k_asset_dirs[] = {
      "sound/", "ui/", "ui_vn/", "maps/", "fonts/", "Shaders/",
      "avatar/", "attack/", "TextureAtlas/", "update10/"
    };
    for (unsigned i = 0; i < sizeof(k_asset_dirs) / sizeof(*k_asset_dirs); i++) {
      size_t n = strlen(k_asset_dirs[i]);
      if (!strncmp(rest, k_asset_dirs[i], n) ||
          (strlen(rest) == n - 1 && !strncmp(rest, k_asset_dirs[i], n - 1))) {
        snprintf(buf, cap, "%s/assets/%s", root, rest);
        return buf;
      }
    }
  }
  snprintf(buf, cap, "%s/saves/%s", root, rest);
  return buf;
}

const char *android_path(const char *in, char *buf, size_t cap) {
  if (!in) return in;
  const char *orig_in = in;
  char norm[ANDROID_PATH_MAX];
  int normalized = 0;
  if (strchr(in, '\\') != NULL) {
    size_t i = 0;
    for (; in[i] && i + 1 < sizeof(norm); i++) {
      norm[i] = (in[i] == '\\') ? '/' : in[i];
    }
    norm[i] = '\0';
    in = norm;
    normalized = 1;
  }
  build_paths();
  const char *root = vk_game_root();

  /* Relative paths */
  if (in[0] != '/') {
    if (!strncmp(in, "sdmc:/", 6)) {
      if (normalized && buf && cap) { snprintf(buf, cap, "%s", in); return buf; }
      return orig_in;
    }
    if (!strncmp(in, "offline_save.db", 15) || !strncmp(in, "settings.db", 11)) {
      snprintf(buf, cap, "%s/saves/%s", root, in);
      return buf;
    }
    if (!strcmp(in, "server_data/settings.db") || !strncmp(in, "server_data/settings.db-", 24)) {
      snprintf(buf, cap, "%s/saves/%s", root, in + strlen("server_data/"));
      return buf;
    }
    if (!strncmp(in, "server_data/../data/", 20)) {
      snprintf(buf, cap, "%s/data/%s", root, in + 20);
      return buf;
    }
    if (!strncmp(in, "server_data/pak/", 16)) {
      snprintf(buf, cap, "%s/%s", root, in);
      if (!path_exists_stat(buf)) {
        char alt[ANDROID_PATH_MAX];
        snprintf(alt, sizeof(alt), "%s/data/%s", root, in + 16);
        if (path_exists_stat(alt)) {
          snprintf(buf, cap, "%s", alt);
        }
      }
      return buf;
    }
    if (!strcmp(in, "server_data/gl_shader_cache.bin")) {
      snprintf(buf, cap, "%s/%s", root, in);
      if (!path_exists_stat(buf)) {
        char alt[ANDROID_PATH_MAX];
        snprintf(alt, sizeof(alt), "%s/data/gl_shader_cache.bin", root);
        if (path_exists_stat(alt)) {
          snprintf(buf, cap, "%s", alt);
        }
      }
      return buf;
    }
    if (!strncmp(in, "jx50ai/", 7) || !strcmp(in, "jx50ai")) {
      snprintf(buf, cap, "%s/saves/%s", root, in);
      return buf;
    }
    if (!strncmp(in, "../../data/", 11)) {
      snprintf(buf, cap, "%s/data/%s", root, in + 11);
      return buf;
    }
    if (!strncmp(in, "../data/", 8)) {
      snprintf(buf, cap, "%s/data/%s", root, in + 8);
      return buf;
    }
    if (normalized && buf && cap) { snprintf(buf, cap, "%s", in); return buf; }
    return orig_in; /* resolves relative to cwd (= vk_game_root()) */
  }

  /* If already pointing inside game_root without sdmc: prefix */
  const char *colon = strchr(root, ':');
  const char *root_noprefix = colon ? colon + 1 : root;
  if (!strncmp(in, root_noprefix, strlen(root_noprefix))) {
    snprintf(buf, cap, "sdmc:%s", in);
    return buf;
  }

  const char *rest;
  if ((rest = strip_dir(in, "/assets"))) {
    snprintf(buf, cap, "%s/assets%s%s", root, rest[0] ? "/" : "", rest);
    return buf;
  }
  if (!strcmp(in, s_apk) || ((rest = strip_dir(in, "/data/app")) != NULL && strstr(rest, "base.apk") != NULL)) {
    snprintf(buf, cap, "%s/base.apk", root);
    return buf;
  }
  if ((rest = strip_dir(in, s_lib))) {
    snprintf(buf, cap, "%s/%s", root, rest);
    return buf;
  }
  if ((rest = strip_dir(in, s_files))) {
    return map_virtual_subpath(rest, root, buf, cap);
  }
  if ((rest = strip_dir(in, s_cache))) {
    snprintf(buf, cap, "%s/saves/cache/%s", root, rest);
    return buf;
  }
  if ((rest = strip_dir(in, s_data))) {
    if (!strncmp(rest, "files/", 6)) return map_virtual_subpath(rest + 6, root, buf, cap);
    return map_virtual_subpath(rest, root, buf, cap);
  }
  {
    char alt[ANDROID_PATH_MAX];
    snprintf(alt, sizeof(alt), "/data/data/%s/files", g_vk_sys.package);
    if ((rest = strip_dir(in, alt))) return map_virtual_subpath(rest, root, buf, cap);
    snprintf(alt, sizeof(alt), "/data/data/%s", g_vk_sys.package);
    if ((rest = strip_dir(in, alt))) return map_virtual_subpath(rest, root, buf, cap);
  }
  if ((rest = strip_dir(in, s_ext))) return map_virtual_subpath(rest, root, buf, cap);
  if ((rest = strip_dir(in, "/storage/emulated/0")) ||
      (rest = strip_dir(in, "/sdcard")) ||
      (rest = strip_dir(in, "/storage/self/primary"))) {
    return map_virtual_subpath(rest, root, buf, cap);
  }

  /* Virtual Android parent directories queried by stat/access */
  if (!strcmp(in, "/data") || !strcmp(in, "/data/user") || !strcmp(in, "/data/user/0") ||
      !strcmp(in, "/data/data") || !strcmp(in, "/data/app") ||
      !strcmp(in, "/storage") || !strcmp(in, "/storage/emulated") ||
      !strcmp(in, "/storage/emulated/0")) {
    snprintf(buf, cap, "%s/saves", root);
    return buf;
  }

  /* Non-existent Android system paths */
  if (!strncmp(in, "/system/", 8) || !strncmp(in, "/vendor/", 8) ||
      !strncmp(in, "/sbin/", 6) || !strncmp(in, "/apex/", 6) ||
      !strncmp(in, "/odm/", 5) || !strncmp(in, "/product/", 9) ||
      !strncmp(in, "/mnt/", 5) || !strncmp(in, "/data/app/", 10)) {
    return NULL;
  }

  if (normalized && buf && cap) { snprintf(buf, cap, "%s", in); return buf; }
  return orig_in;
}

/* ---- Loose-file AAssetManager (<game_root>/assets/) ---- */

typedef struct {
  FILE          *fp;
  const uint8_t *mem;
  size_t         mem_pos;
  off_t          length;
  char           path[ANDROID_PATH_MAX];
} LooseAsset;

typedef struct {
  DIR   *dir;
  char   cur_name[256];
} LooseAssetDir;

static int g_asset_mgr_sentinel = 0x4153544D;

void *AAssetManager_fromJava(void *env, void *assetManager) {
  (void)env; (void)assetManager;
  return &g_asset_mgr_sentinel;
}

static void build_asset_path(const char *rel, char *out, size_t cap) {
  if (!rel) rel = "";
  while (*rel == '/') rel++;
  if (!strncmp(rel, "assets/", 7)) rel += 7;
  snprintf(out, cap, "%s/assets/%s", vk_game_root(), rel);
}

void *AAssetManager_open(void *mgr, const char *filename, int mode) {
  (void)mgr; (void)mode;
  if (!filename || !filename[0]) return NULL;
  size_t vlen = 0;
  const uint8_t *vdata = android_virtual_transparent_png(filename, &vlen);
  if (vdata) {
    LooseAsset *a = calloc(1, sizeof(LooseAsset));
    if (!a) return NULL;
    a->mem = vdata;
    a->mem_pos = 0;
    a->length = (off_t)vlen;
    snprintf(a->path, sizeof(a->path), "%s", filename);
    return a;
  }
  char full[ANDROID_PATH_MAX];
  build_asset_path(filename, full, sizeof(full));
  FILE *f = fopen(full, "rb");
  if (!f) {
    if (g_vk_cfg.trace_io) LOGI("aasset", "open(%s) -> MISSING (%s)", filename, full);
    return NULL;
  }
  fseeko(f, 0, SEEK_END);
  off_t len = ftello(f);
  fseeko(f, 0, SEEK_SET);
  LooseAsset *a = calloc(1, sizeof(LooseAsset));
  if (!a) { fclose(f); return NULL; }
  a->fp = f;
  a->length = len;
  snprintf(a->path, sizeof(a->path), "%s", full);
  if (g_vk_cfg.trace_io) LOGI("aasset", "open(%s) -> %lld B", filename, (long long)len);
  return a;
}

int AAsset_read(void *asset, void *buf, size_t count) {
  LooseAsset *a = (LooseAsset *)asset;
  if (!a || !buf) return -1;
  if (a->mem) {
    size_t avail = (a->mem_pos < (size_t)a->length) ? ((size_t)a->length - a->mem_pos) : 0;
    size_t n = (count < avail) ? count : avail;
    if (n > 0) {
      memcpy(buf, a->mem + a->mem_pos, n);
      a->mem_pos += n;
    }
    return (int)n;
  }
  if (!a->fp) return -1;
  size_t r = fread(buf, 1, count, a->fp);
  return (int)r;
}

off_t AAsset_getLength(void *asset) {
  LooseAsset *a = (LooseAsset *)asset;
  return a ? a->length : 0;
}

void AAsset_close(void *asset) {
  LooseAsset *a = (LooseAsset *)asset;
  if (!a) return;
  if (a->fp) fclose(a->fp);
  free(a);
}

int AAsset_openFileDescriptor(void *asset, off_t *outStart, off_t *outLength) {
  LooseAsset *a = (LooseAsset *)asset;
  if (!a) return -1;
  int fd = open(a->path, O_RDONLY);
  if (fd < 0) return -1;
  if (outStart) *outStart = 0;
  if (outLength) *outLength = a->length;
  return fd;
}

void *AAssetManager_openDir(void *mgr, const char *dirName) {
  (void)mgr;
  char full[ANDROID_PATH_MAX];
  build_asset_path(dirName ? dirName : "", full, sizeof(full));
  size_t n = strlen(full);
  while (n > 1 && full[n - 1] == '/') full[--n] = '\0';
  DIR *d = opendir(full);
  if (!d) return NULL;
  LooseAssetDir *ad = calloc(1, sizeof(LooseAssetDir));
  if (!ad) { closedir(d); return NULL; }
  ad->dir = d;
  return ad;
}

const char *AAssetDir_getNextFileName(void *assetDir) {
  LooseAssetDir *ad = (LooseAssetDir *)assetDir;
  if (!ad || !ad->dir) return NULL;
  struct dirent *de;
  while ((de = readdir(ad->dir)) != NULL) {
    if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
    snprintf(ad->cur_name, sizeof(ad->cur_name), "%s", de->d_name);
    return ad->cur_name;
  }
  return NULL;
}

void AAssetDir_close(void *assetDir) {
  LooseAssetDir *ad = (LooseAssetDir *)assetDir;
  if (!ad) return;
  if (ad->dir) closedir(ad->dir);
  free(ad);
}
