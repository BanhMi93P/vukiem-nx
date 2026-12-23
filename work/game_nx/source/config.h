/* config.h -- vukiem_nx Nintendo Switch loader configuration. */
#ifndef VK_CONFIG_H
#define VK_CONFIG_H

#include <stddef.h>
#include <stdint.h>

#define VK_PACKAGE      "com.dbgame.vukiemoff"
#define VK_VERSION_NAME "1.36"
#define VK_VERSION_CODE 136

#define GAME_HOME       "sdmc:/switch/vukiem_nx"
#define CONFIG_NAME     "debug.cfg"

#define SO_ZONE_BYTES   (64u * 1024u * 1024u)
#define GFX_RESERVE_MB  128u
#define MEMORY_MB       512u

/* Audio settings consumed by opensles.c */
#define CP_AUDIO_DEVICE_RATE     44100
#define CP_AUDIO_CALLBACK_FRAMES 1024

#define VK_SCREEN_W     1280
#define VK_SCREEN_H     720
#define VK_DOCKED_W     1920
#define VK_DOCKED_H     1080

#define BIONIC_TLS_SIZE      0x400
#define BIONIC_TLS_TP_OFFSET 0x200

extern int screen_width;
extern int screen_height;

typedef struct {
  int verbose;
  int nxlink;
  int selftest_only;
  int skip_pause;
  int force_applet_ok;
  int trace_io;
  int trace_jni;
  int trace_net;
  int trace_dl;
  int fps;
} VkDebugCfg;

extern VkDebugCfg g_vk_cfg;

typedef struct {
  char install_root[256];
  char package[128];
  char android_id[64];
  char device_model[64];
  char device_brand[64];
  char build_host[64];
} VkConfig;

extern VkConfig g_vk_sys;

const char *vk_resolve_game_root(int argc, char **argv);
const char *vk_game_root(void);
void vk_debug_cfg_load(const char *root);
void vk_identity_load(const char *root);

#endif /* VK_CONFIG_H */
