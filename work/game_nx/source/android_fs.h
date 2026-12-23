#ifndef VK_ANDROID_FS_H
#define VK_ANDROID_FS_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define ANDROID_PATH_MAX 512

const char *android_apk_path(void);
const char *android_lib_dir(void);
const char *android_files_dir(void);
const char *android_cache_dir(void);
const char *android_ext_files_dir(void);
const char *android_obb_dir(void);
const char *android_data_dir(void);

void android_mkdir_p(const char *path);
void android_ensure_server_data_ini(void);
void android_fs_init(void);
int  android_fast_missing_read(const char *mapped);
void android_note_server_dir_write(const char *mapped);
const char *android_path(const char *in, char *buf, size_t cap);
int  android_is_virtual_symlink(const char *orig_path, const char *mapped_path);
int  android_virtual_symlink_target(const char *orig_path, const char *mapped_path, char *out, size_t cap);
const uint8_t *android_virtual_transparent_png(const char *path, size_t *out_len);
extern volatile int g_vk_rocker_active;
extern volatile int g_vk_world_painted;

/* Loose-file AAssetManager NDK implementation (<game_root>/assets/) */
void *AAssetManager_fromJava(void *env, void *assetManager);
void *AAssetManager_open(void *mgr, const char *filename, int mode);
int   AAsset_read(void *asset, void *buf, size_t count);
off_t AAsset_getLength(void *asset);
void  AAsset_close(void *asset);
int   AAsset_openFileDescriptor(void *asset, off_t *outStart, off_t *outLength);
void *AAssetManager_openDir(void *mgr, const char *dirName);
const char *AAssetDir_getNextFileName(void *assetDir);
void  AAssetDir_close(void *assetDir);

#endif /* VK_ANDROID_FS_H */
