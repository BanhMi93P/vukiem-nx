/* audio_jni.c -- SDL2 Audio BGM streamer + multi-voice SFX mixer (MP3/OGG/WAV). */
#include "audio_jni.h"
#include "opensles.h"
#include "config.h"
#include "android_fs.h"
#include "debug_log.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wsign-compare"
#define DR_MP3_IMPLEMENTATION
#include "third_party/dr_mp3.h"
#define DR_WAV_IMPLEMENTATION
#include "third_party/dr_wav.h"
#define STB_VORBIS_NO_PUSHDATA_API
#include "third_party/stb_vorbis.c"
#undef L
#undef R
#undef C
#pragma GCC diagnostic pop

#define AUDIO_OUT_RATE    44100
#define AUDIO_OUT_CH      2
#define AUDIO_CB_SAMPLES  2048
#define BGM_CHUNK_FRAMES  1024
#define MAX_SFX_CACHE     32
#define MAX_SFX_VOICES    16
#define MAX_SFX_PCM_BYTES (4u * 1024u * 1024u)

typedef enum {
  FMT_NONE = 0,
  FMT_MP3,
  FMT_OGG,
  FMT_WAV
} AudioFmt;

typedef struct {
  AudioFmt    fmt;
  drmp3       mp3;
  stb_vorbis *ogg;
  drwav       wav;
  int         src_rate;
  int         src_ch;
  int         playing;
  int         paused;
  int         loop;
  char        key[512];
  char        disk_path[512];
  int16_t     buf[(BGM_CHUNK_FRAMES + 4) * 2]; /* stereo S16 */
  int         buf_frames;
  double      frac_pos;
  int16_t     last_l, last_r;
} BgmState;

typedef struct {
  int      used;
  char     key[512];
  int16_t *pcm;     /* stereo 44100 Hz S16 */
  size_t   frames;
  uint64_t last_use;
} SfxClip;

typedef struct {
  int     active;
  int     paused;
  int     sound_id;
  int     clip_idx;
  double  pos;
  double  step;
  int     loop;
  float   l_gain;
  float   r_gain;
} SfxVoice;

static float             g_bgm_vol = 0.8f;
static float             g_sfx_vol = 0.8f;
static BgmState          g_bgm;
static SfxClip           g_clips[MAX_SFX_CACHE];
static SfxVoice          g_voices[MAX_SFX_VOICES];
static int               g_next_sound_id = 1;
static uint64_t          g_sfx_clock = 0;

static AudioFmt detect_fmt(const char *path) {
  if (!path) return FMT_NONE;
  const char *dot = strrchr(path, '.');
  if (!dot) return FMT_NONE;
  if (!strcasecmp(dot, ".mp3")) return FMT_MP3;
  if (!strcasecmp(dot, ".ogg")) return FMT_OGG;
  if (!strcasecmp(dot, ".wav")) return FMT_WAV;
  return FMT_NONE;
}

static int file_ok(const char *p) {
  struct stat st;
  return p && p[0] && stat(p, &st) == 0 && S_ISREG(st.st_mode);
}

static int resolve_audio_path(const char *raw, char *out, size_t cap) {
  if (!raw || !raw[0]) return 0;
  char mapped[ANDROID_PATH_MAX];
  const char *ap = android_path(raw, mapped, sizeof(mapped));
  if (ap && file_ok(ap)) { snprintf(out, cap, "%s", ap); return 1; }

  const char *root = vk_game_root();
  const char *rel = (raw[0] == '/') ? raw + 1 : raw;
  if (!strncmp(rel, "assets/", 7)) rel += 7;

  snprintf(out, cap, "%s/assets/%s", root, rel);
  if (file_ok(out)) return 1;

  snprintf(out, cap, "%s/saves/%s", root, rel);
  if (file_ok(out)) return 1;

  const char *slash = strrchr(raw, '/');
  const char *base = slash ? slash + 1 : raw;
  snprintf(out, cap, "%s/saves/Music/%s", root, base);
  if (file_ok(out)) return 1;

  snprintf(out, cap, "%s/assets/sound/%s", root, base);
  if (file_ok(out)) return 1;

  snprintf(out, cap, "%s/data/%s", root, rel);
  if (file_ok(out)) return 1;

  return 0;
}

static void bgm_close_decoder(void) {
  if (g_bgm.fmt == FMT_MP3) {
    drmp3_uninit(&g_bgm.mp3);
  } else if (g_bgm.fmt == FMT_OGG && g_bgm.ogg) {
    stb_vorbis_close(g_bgm.ogg);
    g_bgm.ogg = NULL;
  } else if (g_bgm.fmt == FMT_WAV) {
    drwav_uninit(&g_bgm.wav);
  }
  g_bgm.fmt = FMT_NONE;
  g_bgm.playing = 0;
  g_bgm.paused = 0;
  g_bgm.buf_frames = 0;
  g_bgm.frac_pos = 0.0;
  g_bgm.last_l = 0;
  g_bgm.last_r = 0;
}

static int bgm_open_decoder(const char *disk_path) {
  bgm_close_decoder();
  AudioFmt fmt = detect_fmt(disk_path);
  if (fmt == FMT_MP3) {
    if (!drmp3_init_file(&g_bgm.mp3, disk_path, NULL)) {
      LOGW("audio", "drmp3_init_file failed: %s", disk_path);
      return 0;
    }
    g_bgm.fmt = FMT_MP3;
    g_bgm.src_rate = (int)g_bgm.mp3.sampleRate;
    g_bgm.src_ch   = (int)g_bgm.mp3.channels;
  } else if (fmt == FMT_OGG) {
    int err = 0;
    g_bgm.ogg = stb_vorbis_open_filename(disk_path, &err, NULL);
    if (!g_bgm.ogg) {
      LOGW("audio", "stb_vorbis_open failed (%d): %s", err, disk_path);
      return 0;
    }
    stb_vorbis_info vi = stb_vorbis_get_info(g_bgm.ogg);
    g_bgm.fmt = FMT_OGG;
    g_bgm.src_rate = (int)vi.sample_rate;
    g_bgm.src_ch   = vi.channels;
  } else if (fmt == FMT_WAV) {
    if (!drwav_init_file(&g_bgm.wav, disk_path, NULL)) {
      LOGW("audio", "drwav_init_file failed: %s", disk_path);
      return 0;
    }
    g_bgm.fmt = FMT_WAV;
    g_bgm.src_rate = (int)g_bgm.wav.sampleRate;
    g_bgm.src_ch   = (int)g_bgm.wav.channels;
  } else {
    LOGW("audio", "Unsupported audio format: %s", disk_path);
    return 0;
  }
  if (g_bgm.src_rate <= 0) g_bgm.src_rate = AUDIO_OUT_RATE;
  if (g_bgm.src_ch <= 0)   g_bgm.src_ch = 2;
  snprintf(g_bgm.disk_path, sizeof(g_bgm.disk_path), "%s", disk_path);
  return 1;
}

static int bgm_decode_raw(int16_t *dst_stereo, int max_frames) {
  int ch = g_bgm.src_ch;
  if (ch < 1) ch = 1;
  int got = 0;

  if (g_bgm.fmt == FMT_MP3) {
    int16_t tmp[BGM_CHUNK_FRAMES * 2];
    if (ch <= 2) {
      got = (int)drmp3_read_pcm_frames_s16(&g_bgm.mp3, (drmp3_uint64)max_frames, tmp);
      if (ch == 1) {
        for (int i = 0; i < got; i++) {
          dst_stereo[i * 2] = dst_stereo[i * 2 + 1] = tmp[i];
        }
      } else {
        memcpy(dst_stereo, tmp, (size_t)got * 2u * sizeof(int16_t));
      }
    }
  } else if (g_bgm.fmt == FMT_OGG && g_bgm.ogg) {
    got = stb_vorbis_get_samples_short_interleaved(g_bgm.ogg, 2, dst_stereo, max_frames * 2);
  } else if (g_bgm.fmt == FMT_WAV) {
    int16_t tmp[BGM_CHUNK_FRAMES * 2];
    if (ch <= 2) {
      got = (int)drwav_read_pcm_frames_s16(&g_bgm.wav, (drwav_uint64)max_frames, tmp);
      if (ch == 1) {
        for (int i = 0; i < got; i++) {
          dst_stereo[i * 2] = dst_stereo[i * 2 + 1] = tmp[i];
        }
      } else {
        memcpy(dst_stereo, tmp, (size_t)got * 2u * sizeof(int16_t));
      }
    }
  }
  return got;
}

static void bgm_seek_start(void) {
  if (g_bgm.fmt == FMT_MP3)      drmp3_seek_to_pcm_frame(&g_bgm.mp3, 0);
  else if (g_bgm.fmt == FMT_OGG && g_bgm.ogg) stb_vorbis_seek_start(g_bgm.ogg);
  else if (g_bgm.fmt == FMT_WAV) drwav_seek_to_pcm_frame(&g_bgm.wav, 0);
  g_bgm.buf_frames = 0;
  g_bgm.frac_pos = 0.0;
}

static int bgm_refill(void) {
  /* Keep final frame at slot 0 so linear interpolation stays continuous */
  int have_prev = (g_bgm.buf_frames > 0) ? 1 : 0;
  if (have_prev) {
    g_bgm.buf[0] = g_bgm.last_l;
    g_bgm.buf[1] = g_bgm.last_r;
  }
  int got = bgm_decode_raw(g_bgm.buf + (have_prev ? 2 : 0), BGM_CHUNK_FRAMES);
  if (got <= 0) {
    if (g_bgm.loop) {
      bgm_seek_start();
      got = bgm_decode_raw(g_bgm.buf, BGM_CHUNK_FRAMES);
      if (got <= 0) return 0;
      g_bgm.buf_frames = got;
      g_bgm.frac_pos = 0.0;
    } else {
      g_bgm.playing = 0;
      return 0;
    }
  } else {
    if (have_prev) {
      g_bgm.buf_frames = got + 1;
      g_bgm.frac_pos -= (double)( (int)g_bgm.frac_pos ); /* stay in [0..1) relative to carry frame */
      if (g_bgm.frac_pos < 0.0) g_bgm.frac_pos = 0.0;
    } else {
      g_bgm.buf_frames = got;
      g_bgm.frac_pos = 0.0;
    }
  }
  if (g_bgm.buf_frames > 0) {
    g_bgm.last_l = g_bgm.buf[(g_bgm.buf_frames - 1) * 2];
    g_bgm.last_r = g_bgm.buf[(g_bgm.buf_frames - 1) * 2 + 1];
  }
  return 1;
}

static void mix_bgm(int32_t *acc, int frames, int out_rate, float vol) {
  if (!g_bgm.playing || g_bgm.paused || vol <= 0.001f || g_bgm.fmt == FMT_NONE) return;
  double step = (double)g_bgm.src_rate / (double)out_rate;

  for (int i = 0; i < frames; i++) {
    int idx = (int)g_bgm.frac_pos;
    if (idx + 1 >= g_bgm.buf_frames) {
      if (!bgm_refill()) break;
      idx = (int)g_bgm.frac_pos;
      if (idx + 1 >= g_bgm.buf_frames) idx = 0;
    }
    double frac = g_bgm.frac_pos - (double)idx;
    int16_t l0 = g_bgm.buf[idx * 2];
    int16_t r0 = g_bgm.buf[idx * 2 + 1];
    int16_t l1 = (idx + 1 < g_bgm.buf_frames) ? g_bgm.buf[(idx + 1) * 2] : l0;
    int16_t r1 = (idx + 1 < g_bgm.buf_frames) ? g_bgm.buf[(idx + 1) * 2 + 1] : r0;
    double sl = (double)l0 + ((double)l1 - (double)l0) * frac;
    double sr = (double)r0 + ((double)r1 - (double)r0) * frac;
    acc[i * 2]     += (int32_t)(sl * vol);
    acc[i * 2 + 1] += (int32_t)(sr * vol);
    g_bgm.frac_pos += step;
  }
}

static void mix_sfx(int32_t *acc, int frames, int out_rate, float master_vol) {
  if (master_vol <= 0.001f) return;
  double rate_scale = (double)AUDIO_OUT_RATE / (double)out_rate;
  for (int v = 0; v < MAX_SFX_VOICES; v++) {
    SfxVoice *vo = &g_voices[v];
    if (!vo->active || vo->paused) continue;
    SfxClip *cl = &g_clips[vo->clip_idx];
    if (!cl->used || !cl->pcm || cl->frames == 0) { vo->active = 0; continue; }

    float lg = vo->l_gain * master_vol;
    float rg = vo->r_gain * master_vol;
    double step = vo->step * rate_scale;
    for (int i = 0; i < frames; i++) {
      size_t idx = (size_t)vo->pos;
      if (idx >= cl->frames) {
        if (vo->loop) {
          vo->pos = fmod(vo->pos, (double)cl->frames);
          idx = (size_t)vo->pos;
        } else {
          vo->active = 0;
          break;
        }
      }
      size_t nxt = (idx + 1 < cl->frames) ? (idx + 1) : (vo->loop ? 0 : idx);
      double frac = vo->pos - (double)idx;
      int16_t l0 = cl->pcm[idx * 2], r0 = cl->pcm[idx * 2 + 1];
      int16_t l1 = cl->pcm[nxt * 2], r1 = cl->pcm[nxt * 2 + 1];
      double sl = (double)l0 + ((double)l1 - (double)l0) * frac;
      double sr = (double)r0 + ((double)r1 - (double)r0) * frac;
      acc[i * 2]     += (int32_t)(sl * lg);
      acc[i * 2 + 1] += (int32_t)(sr * rg);
      vo->pos += step;
    }
  }
}

void vk_audio_mix_into(int32_t *acc, int frames, int out_rate) {
  if (!acc || frames <= 0) return;
  if (out_rate <= 0) out_rate = AUDIO_OUT_RATE;
  mix_bgm(acc, frames, out_rate, g_bgm_vol);
  mix_sfx(acc, frames, out_rate, g_sfx_vol);
}

static int ensure_audio_init(void) {
  return opensles_ensure_device();
}

/* ---- BGM Public API ---- */
void vk_audio_preload_bgm(const char *path) {
  if (!path || !path[0]) return;
  char resolved[512];
  if (!resolve_audio_path(path, resolved, sizeof(resolved))) {
    LOGW("audio", "preloadBGM not found: %s", path);
  }
}

static uint64_t g_last_bgm_switch_ms = 0;
static uint64_t g_bgm_soft_stopped_ms = 0;
static int      g_bgm_soft_paused = 0;
static int      g_bgm_soft_was_loop = 0;

static int is_music_track_path(const char *p) {
  return p && strstr(p, "/Music/Music") != NULL;
}

void vk_audio_play_bgm(const char *path, int loop) {
  if (!path || !path[0]) return;
  if (!ensure_audio_init()) return;

  char resolved[512];
  if (!resolve_audio_path(path, resolved, sizeof(resolved))) {
    LOGW("audio", "playBGM not found: %s", path);
    return;
  }

  /* All MusicNNN.mp3 tracks in data/musiclist.txt are BGM (not SFX); forcing loop=1
   * avoids silence when Music220/221/230/240/241 are triggered with loop=0. */
  int is_mus = is_music_track_path(resolved);
  int req_loop = loop ? 1 : 0;
  int want_loop = (req_loop || is_mus) ? 1 : 0;

  uint64_t now_ms = vk_log_uptime_ms();
  opensles_lock_audio();

  /* Same track already playing or just soft-stopped (< 1500ms ago): keep/resume smoothly! */
  if (g_bgm.fmt != FMT_NONE && !strcmp(g_bgm.disk_path, resolved) &&
      (g_bgm.playing || (g_bgm_soft_paused && now_ms - g_bgm_soft_stopped_ms < 1500ULL))) {
    g_bgm.loop = want_loop;
    g_bgm.playing = 1;
    g_bgm.paused = 0;
    g_bgm_soft_paused = 0;
    opensles_unlock_audio();
    return;
  }

  /* Pressing Attack (A) in town/city triggers stopBGM() + playBGM(Music2xx, loop=0)
   * within ~15-30ms, then stopBGM() + playBGM(town_bgm, loop=1) ~100-300ms later.
   * Keep the looping town/city BGM uninterrupted instead of cutting/switching. */
  if (!req_loop && is_mus && g_bgm.fmt != FMT_NONE && is_music_track_path(g_bgm.disk_path)) {
    int had_loop_bgm = (g_bgm.playing && !g_bgm.paused && g_bgm.loop) ||
                       (g_bgm_soft_paused && g_bgm_soft_was_loop && now_ms - g_bgm_soft_stopped_ms < 800ULL);
    if (had_loop_bgm) {
      g_bgm.playing = 1;
      g_bgm.paused = 0;
      g_bgm_soft_paused = 0;
      opensles_unlock_audio();
      return;
    }
  }

  /* Also ignore rapid < 400ms BGM churn between two MusicNNN tracks. */
  if (g_bgm.fmt != FMT_NONE && is_mus && is_music_track_path(g_bgm.disk_path) &&
      g_last_bgm_switch_ms > 0 && now_ms - g_last_bgm_switch_ms < 400ULL && !req_loop) {
    g_bgm.playing = 1;
    g_bgm.paused = 0;
    g_bgm_soft_paused = 0;
    opensles_unlock_audio();
    return;
  }

  if (bgm_open_decoder(resolved)) {
    snprintf(g_bgm.key, sizeof(g_bgm.key), "%s", path);
    g_bgm.loop = want_loop;
    g_bgm.playing = 1;
    g_bgm.paused = 0;
    g_bgm_soft_paused = 0;
    g_bgm_soft_was_loop = req_loop;
    g_last_bgm_switch_ms = now_ms;
    LOGI("audio", "Playing BGM: %s (loop=%d->%d, rate=%d, ch=%d)",
         resolved, req_loop, g_bgm.loop, g_bgm.src_rate, g_bgm.src_ch);
  }
  opensles_unlock_audio();
}

void vk_audio_stop_bgm(void) {
  opensles_lock_audio();
  if (g_bgm.fmt != FMT_NONE && is_music_track_path(g_bgm.disk_path)) {
    /* Soft-pause instead of closing immediately so stop+play flip-flops triggered
     * by Attack (A) in town/city do not cut the BGM or restart it at 0:00. */
    g_bgm_soft_paused = 1;
    g_bgm_soft_stopped_ms = vk_log_uptime_ms();
    g_bgm_soft_was_loop = g_bgm.loop;
    g_bgm.paused = 1;
    opensles_unlock_audio();
    return;
  }
  LOGI("audio", "stopBGM (was=%s)", g_bgm.disk_path);
  g_bgm_soft_paused = 0;
  bgm_close_decoder();
  opensles_unlock_audio();
}

void vk_audio_pause_bgm(void) {
  opensles_lock_audio();
  g_bgm.paused = 1;
  opensles_unlock_audio();
}

void vk_audio_resume_bgm(void) {
  opensles_lock_audio();
  if (g_bgm.fmt != FMT_NONE) {
    g_bgm.paused = 0;
    g_bgm.playing = 1;
  }
  opensles_unlock_audio();
}

void vk_audio_rewind_bgm(void) {
  opensles_lock_audio();
  if (g_bgm.fmt != FMT_NONE) {
    bgm_seek_start();
    g_bgm.playing = 1;
    g_bgm.paused = 0;
  }
  opensles_unlock_audio();
}

int vk_audio_is_bgm_playing(void) {
  return (g_bgm.playing && !g_bgm.paused) ? 1 : 0;
}

void vk_audio_set_bgm_volume(float vol) {
  if (vol < 0.0f) vol = 0.0f;
  if (vol > 1.0f) vol = 1.0f;
  g_bgm_vol = vol;
}

float vk_audio_get_bgm_volume(void) {
  return g_bgm_vol;
}

/* ---- SFX Decoding & Cache ---- */
static int16_t *resample_to_44100_stereo(const int16_t *src, size_t src_frames, int src_ch, int src_rate, size_t *out_frames) {
  if (!src || src_frames == 0 || src_rate <= 0) return NULL;
  double ratio = (double)AUDIO_OUT_RATE / (double)src_rate;
  size_t dst_frames = (size_t)ceil((double)src_frames * ratio);
  if (dst_frames == 0) return NULL;
  size_t max_frames = MAX_SFX_PCM_BYTES / (2u * sizeof(int16_t));
  if (dst_frames > max_frames) dst_frames = max_frames;

  int16_t *dst = (int16_t *)malloc(dst_frames * 2u * sizeof(int16_t));
  if (!dst) return NULL;

  double step = (double)src_rate / (double)AUDIO_OUT_RATE;
  for (size_t i = 0; i < dst_frames; i++) {
    double p = (double)i * step;
    size_t idx = (size_t)p;
    if (idx >= src_frames) idx = src_frames - 1;
    size_t nxt = (idx + 1 < src_frames) ? (idx + 1) : idx;
    double frac = p - (double)idx;

    int16_t l0 = (src_ch == 1) ? src[idx] : src[idx * (size_t)src_ch];
    int16_t r0 = (src_ch == 1) ? l0       : src[idx * (size_t)src_ch + 1];
    int16_t l1 = (src_ch == 1) ? src[nxt] : src[nxt * (size_t)src_ch];
    int16_t r1 = (src_ch == 1) ? l1       : src[nxt * (size_t)src_ch + 1];

    dst[i * 2]     = (int16_t)((double)l0 + ((double)l1 - (double)l0) * frac);
    dst[i * 2 + 1] = (int16_t)((double)r0 + ((double)r1 - (double)r0) * frac);
  }
  *out_frames = dst_frames;
  return dst;
}

static int decode_sfx_file(const char *disk_path, int16_t **out_pcm, size_t *out_frames) {
  AudioFmt fmt = detect_fmt(disk_path);
  int16_t *raw = NULL;
  size_t raw_frames = 0;
  int ch = 2, rate = AUDIO_OUT_RATE;

  if (fmt == FMT_OGG) {
    int err = 0;
    stb_vorbis *v = stb_vorbis_open_filename(disk_path, &err, NULL);
    if (!v) return 0;
    stb_vorbis_info vi = stb_vorbis_get_info(v);
    ch = vi.channels > 0 ? vi.channels : 2;
    rate = vi.sample_rate > 0 ? (int)vi.sample_rate : AUDIO_OUT_RATE;
    uint32_t total = stb_vorbis_stream_length_in_samples(v);
    size_t max_raw = (MAX_SFX_PCM_BYTES * 2u) / ((size_t)ch * sizeof(int16_t));
    if (total > max_raw) total = (uint32_t)max_raw;
    if (total > 0) {
      raw = (int16_t *)malloc((size_t)total * (size_t)ch * sizeof(int16_t));
      if (raw) {
        raw_frames = (size_t)stb_vorbis_get_samples_short_interleaved(v, ch, raw, (int)(total * (uint32_t)ch));
      }
    }
    stb_vorbis_close(v);
  } else if (fmt == FMT_WAV) {
    drwav_uint64 total_frames = 0;
    unsigned int uch = 0, urate = 0;
    raw = drwav_open_file_and_read_pcm_frames_s16(disk_path, &uch, &urate, &total_frames, NULL);
    ch = (int)uch; rate = (int)urate;
    raw_frames = (size_t)total_frames;
    if (raw && raw_frames * (size_t)ch * sizeof(int16_t) > MAX_SFX_PCM_BYTES * 2u) {
      raw_frames = (MAX_SFX_PCM_BYTES * 2u) / ((size_t)(ch > 0 ? ch : 1) * sizeof(int16_t));
    }
  } else if (fmt == FMT_MP3) {
    drmp3_config cfg;
    drmp3_uint64 total_frames = 0;
    raw = drmp3_open_file_and_read_pcm_frames_s16(disk_path, &cfg, &total_frames, NULL);
    ch = (int)cfg.channels; rate = (int)cfg.sampleRate;
    raw_frames = (size_t)total_frames;
  } else {
    return 0;
  }

  if (!raw || raw_frames == 0) {
    if (fmt == FMT_WAV && raw) drwav_free(raw, NULL);
    else if (fmt == FMT_MP3 && raw) drmp3_free(raw, NULL);
    else free(raw);
    return 0;
  }

  int16_t *res = NULL;
  size_t res_frames = 0;
  if (ch == 2 && rate == AUDIO_OUT_RATE && raw_frames * 4u <= MAX_SFX_PCM_BYTES) {
    if (fmt == FMT_OGG) {
      res = raw;
      res_frames = raw_frames;
      raw = NULL;
    } else {
      res = (int16_t *)malloc(raw_frames * 4u);
      if (res) {
        memcpy(res, raw, raw_frames * 4u);
        res_frames = raw_frames;
      }
    }
  } else {
    res = resample_to_44100_stereo(raw, raw_frames, ch, rate, &res_frames);
  }

  if (raw) {
    if (fmt == FMT_WAV) drwav_free(raw, NULL);
    else if (fmt == FMT_MP3) drmp3_free(raw, NULL);
    else free(raw);
  }

  if (!res || res_frames == 0) { free(res); return 0; }
  *out_pcm = res;
  *out_frames = res_frames;
  return 1;
}

static int find_or_load_clip(const char *path) {
  if (!path || !path[0]) return -1;
  for (int i = 0; i < MAX_SFX_CACHE; i++) {
    if (g_clips[i].used && !strcmp(g_clips[i].key, path)) {
      g_clips[i].last_use = ++g_sfx_clock;
      return i;
    }
  }

  char resolved[512];
  if (!resolve_audio_path(path, resolved, sizeof(resolved))) {
    return -1;
  }

  int16_t *pcm = NULL;
  size_t frames = 0;
  if (!decode_sfx_file(resolved, &pcm, &frames)) {
    return -1;
  }

  int slot = -1;
  for (int i = 0; i < MAX_SFX_CACHE; i++) {
    if (!g_clips[i].used) { slot = i; break; }
  }
  if (slot < 0) {
    uint64_t best = UINT64_MAX;
    for (int i = 0; i < MAX_SFX_CACHE; i++) {
      int in_use = 0;
      for (int v = 0; v < MAX_SFX_VOICES; v++) {
        if (g_voices[v].active && g_voices[v].clip_idx == i) { in_use = 1; break; }
      }
      if (!in_use && g_clips[i].last_use < best) { best = g_clips[i].last_use; slot = i; }
    }
    if (slot < 0) { free(pcm); return -1; }
    free(g_clips[slot].pcm);
    memset(&g_clips[slot], 0, sizeof(SfxClip));
  }

  g_clips[slot].used = 1;
  snprintf(g_clips[slot].key, sizeof(g_clips[slot].key), "%s", path);
  g_clips[slot].pcm = pcm;
  g_clips[slot].frames = frames;
  g_clips[slot].last_use = ++g_sfx_clock;
  return slot;
}

void vk_audio_preload_effect(const char *path) {
  if (!ensure_audio_init()) return;
  opensles_lock_audio();
  (void)find_or_load_clip(path);
  opensles_unlock_audio();
}

int vk_audio_play_effect(const char *path, int loop, float pitch, float pan, float gain) {
  if (!path || !path[0]) return 0;
  if (!ensure_audio_init()) return 0;

  if (pitch <= 0.1f || pitch > 4.0f) pitch = 1.0f;
  if (pan < -1.0f) pan = -1.0f;
  if (pan >  1.0f) pan =  1.0f;
  if (gain < 0.0f) gain = 0.0f;
  if (gain > 1.0f) gain = 1.0f;

  opensles_lock_audio();
  int ci = find_or_load_clip(path);
  if (ci < 0) {
    opensles_unlock_audio();
    return 0;
  }

  int vs = -1;
  for (int i = 0; i < MAX_SFX_VOICES; i++) {
    if (!g_voices[i].active) { vs = i; break; }
  }
  if (vs < 0) vs = 0;

  int sid = g_next_sound_id++;
  if (g_next_sound_id <= 0) g_next_sound_id = 1;

  g_voices[vs].active   = 1;
  g_voices[vs].paused   = 0;
  g_voices[vs].sound_id = sid;
  g_voices[vs].clip_idx = ci;
  g_voices[vs].pos      = 0.0;
  g_voices[vs].step     = (double)pitch;
  g_voices[vs].loop     = loop ? 1 : 0;
  g_voices[vs].l_gain   = gain * (pan <= 0.0f ? 1.0f : (1.0f - pan));
  g_voices[vs].r_gain   = gain * (pan >= 0.0f ? 1.0f : (1.0f + pan));

  opensles_unlock_audio();
  return sid;
}

void vk_audio_stop_effect(int sound_id) {
  opensles_lock_audio();
  for (int i = 0; i < MAX_SFX_VOICES; i++) {
    if (g_voices[i].active && g_voices[i].sound_id == sound_id) g_voices[i].active = 0;
  }
  opensles_unlock_audio();
}

void vk_audio_pause_effect(int sound_id) {
  opensles_lock_audio();
  for (int i = 0; i < MAX_SFX_VOICES; i++) {
    if (g_voices[i].active && g_voices[i].sound_id == sound_id) g_voices[i].paused = 1;
  }
  opensles_unlock_audio();
}

void vk_audio_resume_effect(int sound_id) {
  opensles_lock_audio();
  for (int i = 0; i < MAX_SFX_VOICES; i++) {
    if (g_voices[i].active && g_voices[i].sound_id == sound_id) g_voices[i].paused = 0;
  }
  opensles_unlock_audio();
}

void vk_audio_pause_all_effects(void) {
  opensles_lock_audio();
  for (int i = 0; i < MAX_SFX_VOICES; i++) {
    if (g_voices[i].active) g_voices[i].paused = 1;
  }
  opensles_unlock_audio();
}

void vk_audio_resume_all_effects(void) {
  opensles_lock_audio();
  for (int i = 0; i < MAX_SFX_VOICES; i++) {
    if (g_voices[i].active) g_voices[i].paused = 0;
  }
  opensles_unlock_audio();
}

void vk_audio_stop_all_effects(void) {
  opensles_lock_audio();
  for (int i = 0; i < MAX_SFX_VOICES; i++) g_voices[i].active = 0;
  opensles_unlock_audio();
}

void vk_audio_unload_effect(const char *path) {
  if (!path || !path[0]) return;
  opensles_lock_audio();
  for (int i = 0; i < MAX_SFX_CACHE; i++) {
    if (g_clips[i].used && !strcmp(g_clips[i].key, path)) {
      for (int v = 0; v < MAX_SFX_VOICES; v++) {
        if (g_voices[v].active && g_voices[v].clip_idx == i) g_voices[v].active = 0;
      }
      free(g_clips[i].pcm);
      memset(&g_clips[i], 0, sizeof(SfxClip));
    }
  }
  opensles_unlock_audio();
}

void vk_audio_set_effects_volume(float vol) {
  if (vol < 0.0f) vol = 0.0f;
  if (vol > 1.0f) vol = 1.0f;
  g_sfx_vol = vol;
}

float vk_audio_get_effects_volume(void) {
  return g_sfx_vol;
}

void vk_audio_shutdown(void) {
  opensles_lock_audio();
  bgm_close_decoder();
  for (int i = 0; i < MAX_SFX_VOICES; i++) g_voices[i].active = 0;
  for (int i = 0; i < MAX_SFX_CACHE; i++) {
    free(g_clips[i].pcm);
    memset(&g_clips[i], 0, sizeof(SfxClip));
  }
  opensles_unlock_audio();
}
