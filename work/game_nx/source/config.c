/* config.c -- Runtime root detection, debug.cfg, and stable device identity. */
#include "config.h"
#include "debug_log.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <switch.h>

int screen_width  = VK_SCREEN_W;
int screen_height = VK_SCREEN_H;

VkDebugCfg g_vk_cfg = {
  .verbose = 0,
  .nxlink = 0,
  .selftest_only = 0,
  .skip_pause = 0,
  .force_applet_ok = 0,
  .trace_io = 0,
  .trace_jni = 0,
  .trace_net = 0,
  .trace_dl = 0,
  .fps = 60,
};

VkConfig g_vk_sys = {
  .install_root = GAME_HOME,
  .package = VK_PACKAGE,
  .android_id = "9b2a4f8c1d7e3a50",
  .device_model = "Switch",
  .device_brand = "Nintendo",
  .build_host = "nx-offline-host",
};

static int g_root_resolved = 0;

static void trim_ws(char *s) {
  if (!s) return;
  char *p = s;
  while (*p && isspace((unsigned char)*p)) p++;
  if (p != s) memmove(s, p, strlen(p) + 1);
  size_t n = strlen(s);
  while (n > 0 && isspace((unsigned char)s[n - 1])) s[--n] = '\0';
}

static int dir_exists(const char *p) {
  struct stat st;
  return (p && p[0] && stat(p, &st) == 0 && S_ISDIR(st.st_mode));
}

const char *vk_resolve_game_root(int argc, char **argv) {
  if (g_root_resolved) return g_vk_sys.install_root;

  snprintf(g_vk_sys.install_root, sizeof(g_vk_sys.install_root), "%s", GAME_HOME);
  snprintf(g_vk_sys.package, sizeof(g_vk_sys.package), "%s", VK_PACKAGE);

  if (argc > 0 && argv && argv[0] && argv[0][0]) {
    const char *last_slash = strrchr(argv[0], '/');
    if (last_slash && (size_t)(last_slash - argv[0]) < sizeof(g_vk_sys.install_root)) {
      char cand[256];
      size_t len = (size_t)(last_slash - argv[0]);
      memcpy(cand, argv[0], len);
      cand[len] = '\0';
      if (len > 0 && dir_exists(cand)) {
        snprintf(g_vk_sys.install_root, sizeof(g_vk_sys.install_root), "%s", cand);
      }
    }
  }

  mkdir(g_vk_sys.install_root, 0777);
  char sub[320];
  snprintf(sub, sizeof(sub), "%s/logs", g_vk_sys.install_root);
  mkdir(sub, 0777);
  snprintf(sub, sizeof(sub), "%s/saves", g_vk_sys.install_root);
  mkdir(sub, 0777);

  g_root_resolved = 1;
  return g_vk_sys.install_root;
}

const char *vk_game_root(void) {
  return g_vk_sys.install_root;
}

static void write_default_debug_cfg(const char *path) {
  FILE *f = fopen(path, "w");
  if (!f) return;
  fputs(
    "# vukiem_nx debug configuration\n"
    "# Dat canh vukiem_nx.nro trong sdmc:/switch/vukiem_nx/debug.cfg\n"
    "\n"
    "# Boot thang vao game mac dinh (0). Giu phim L hoac (-) luc mo app, hoac dat selftest_only=2 de vao man hinh debug\n"
    "selftest_only=0\n"
    "\n"
    "# Bo qua cho bam phim + trong selftest (0 hoac 1)\n"
    "skip_pause=0\n"
    "\n"
    "# Chi tiet log (0 hoac 1)\n"
    "verbose=0\n"
    "nxlink=0\n"
    "force_applet_ok=0\n"
    "trace_io=0\n"
    "trace_jni=0\n"
    "trace_net=0\n"
    "trace_dl=0\n"
    "fps=60\n",
    f);
  fclose(f);
  fsdevCommitDevice("sdmc");
}

void vk_debug_cfg_load(const char *root) {
  char path[320];
  snprintf(path, sizeof(path), "%s/%s", root ? root : vk_game_root(), CONFIG_NAME);
  FILE *f = fopen(path, "r");
  if (!f) {
    write_default_debug_cfg(path);
    return;
  }
  char line[256];
  while (fgets(line, sizeof(line), f)) {
    char *hash = strchr(line, '#');
    if (hash) *hash = '\0';
    trim_ws(line);
    if (!line[0]) continue;
    char *eq = strchr(line, '=');
    if (!eq) continue;
    *eq = '\0';
    char *k = line, *v = eq + 1;
    trim_ws(k);
    trim_ws(v);
    if (!strcmp(k, "verbose")) g_vk_cfg.verbose = atoi(v) != 0;
    else if (!strcmp(k, "nxlink")) g_vk_cfg.nxlink = atoi(v) != 0;
    else if (!strcmp(k, "selftest_only")) g_vk_cfg.selftest_only = atoi(v);
    else if (!strcmp(k, "skip_pause")) g_vk_cfg.skip_pause = atoi(v) != 0;
    else if (!strcmp(k, "force_applet_ok")) g_vk_cfg.force_applet_ok = atoi(v) != 0;
    else if (!strcmp(k, "trace_io")) g_vk_cfg.trace_io = atoi(v) != 0;
    else if (!strcmp(k, "trace_jni")) g_vk_cfg.trace_jni = atoi(v) != 0;
    else if (!strcmp(k, "trace_net")) g_vk_cfg.trace_net = atoi(v) != 0;
    else if (!strcmp(k, "trace_dl")) g_vk_cfg.trace_dl = atoi(v) != 0;
    else if (!strcmp(k, "fps")) g_vk_cfg.fps = atoi(v) > 0 ? atoi(v) : 60;
  }
  fclose(f);
}

void vk_identity_load(const char *root) {
  char path[320];
  snprintf(path, sizeof(path), "%s/saves/device_id.ini", root ? root : vk_game_root());
  FILE *f = fopen(path, "r");
  if (!f) {
    /* Generate a stable random 16-hex ANDROID_ID once so offline_save.db stays bound consistently */
    u64 rnd = 0;
    randomGet(&rnd, sizeof(rnd));
    if (!rnd) rnd = 0x9b2a4f8c1d7e3a50ULL;
    snprintf(g_vk_sys.android_id, sizeof(g_vk_sys.android_id), "%016llx", (unsigned long long)rnd);
    f = fopen(path, "w");
    if (f) {
      fprintf(f, "android_id=%s\nmodel=%s\nbrand=%s\nhost=%s\n",
              g_vk_sys.android_id, g_vk_sys.device_model,
              g_vk_sys.device_brand, g_vk_sys.build_host);
      fclose(f);
      fsdevCommitDevice("sdmc");
    }
    return;
  }
  char line[160];
  while (fgets(line, sizeof(line), f)) {
    trim_ws(line);
    char *eq = strchr(line, '=');
    if (!eq) continue;
    *eq = '\0';
    char *k = line, *v = eq + 1;
    trim_ws(k);
    trim_ws(v);
    if (!strcmp(k, "android_id") && v[0]) snprintf(g_vk_sys.android_id, sizeof(g_vk_sys.android_id), "%s", v);
    else if (!strcmp(k, "model") && v[0]) snprintf(g_vk_sys.device_model, sizeof(g_vk_sys.device_model), "%s", v);
    else if (!strcmp(k, "brand") && v[0]) snprintf(g_vk_sys.device_brand, sizeof(g_vk_sys.device_brand), "%s", v);
    else if (!strcmp(k, "host") && v[0]) snprintf(g_vk_sys.build_host, sizeof(g_vk_sys.build_host), "%s", v);
  }
  fclose(f);
}
