/* audio_jni.h -- Cocos2d-x SimpleAudioEngine / Cocos2dxHelper audio via SDL2 Audio. */
#ifndef VK_AUDIO_JNI_H
#define VK_AUDIO_JNI_H

#include <stdint.h>

void  vk_audio_preload_bgm(const char *path);
void  vk_audio_play_bgm(const char *path, int loop);
void  vk_audio_stop_bgm(void);
void  vk_audio_pause_bgm(void);
void  vk_audio_resume_bgm(void);
void  vk_audio_rewind_bgm(void);
int   vk_audio_is_bgm_playing(void);
void  vk_audio_set_bgm_volume(float vol);
float vk_audio_get_bgm_volume(void);

void  vk_audio_preload_effect(const char *path);
int   vk_audio_play_effect(const char *path, int loop, float pitch, float pan, float gain);
void  vk_audio_stop_effect(int sound_id);
void  vk_audio_pause_effect(int sound_id);
void  vk_audio_resume_effect(int sound_id);
void  vk_audio_pause_all_effects(void);
void  vk_audio_resume_all_effects(void);
void  vk_audio_stop_all_effects(void);
void  vk_audio_unload_effect(const char *path);
void  vk_audio_set_effects_volume(float vol);
float vk_audio_get_effects_volume(void);

void  vk_audio_shutdown(void);
void  vk_audio_mix_into(int32_t *acc, int frames, int out_rate);

#endif /* VK_AUDIO_JNI_H */
