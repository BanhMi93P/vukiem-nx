/* text_bitmap.c -- System TTF rasterizer (stb_truetype) for Cocos2d-x JNI text bitmaps. */
#include "text_bitmap.h"
#include "jni_fake.h"
#include "config.h"
#include "android_fs.h"
#include "so_util.h"
#include "debug_log.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <switch.h>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#define STB_TRUETYPE_IMPLEMENTATION
#include "third_party/stb_truetype.h"
#pragma GCC diagnostic pop

extern so_module mygame_mod;

#define MAX_FONT_CACHE 8
#define MAX_BMP_DIM    2048

typedef struct {
  int            used;
  char           key[128];
  uint8_t       *ttf_data;
  stbtt_fontinfo info;
} CachedFont;

static CachedFont g_fonts[MAX_FONT_CACHE];
static Mutex      g_font_lock;
static int        g_font_lock_init = 0;

typedef void (*init_bitmap_dc_fn)(void *env, void *cls, int width, int height, void *pixels);
static init_bitmap_dc_fn g_fn_init_dc = NULL;
static int               g_dc_resolved = 0;

static void font_lock(void) {
  if (!g_font_lock_init) { mutexInit(&g_font_lock); g_font_lock_init = 1; }
  mutexLock(&g_font_lock);
}

static uint8_t *read_whole_file(const char *path, size_t *out_sz) {
  FILE *f = fopen(path, "rb");
  if (!f) return NULL;
  if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
  long sz = ftell(f);
  if (sz <= 0 || sz > 32 * 1024 * 1024L) { fclose(f); return NULL; }
  fseek(f, 0, SEEK_SET);
  uint8_t *buf = (uint8_t *)malloc((size_t)sz);
  if (!buf) { fclose(f); return NULL; }
  size_t rd = fread(buf, 1, (size_t)sz, f);
  fclose(f);
  if (rd != (size_t)sz) { free(buf); return NULL; }
  if (out_sz) *out_sz = rd;
  return buf;
}

static int file_is_reg(const char *p) {
  struct stat st;
  return p && p[0] && stat(p, &st) == 0 && S_ISREG(st.st_mode);
}

static const char *resolve_font_path(const char *fontName, char *out, size_t cap) {
  const char *root = vk_game_root();
  if (fontName && fontName[0]) {
    if (file_is_reg(fontName)) { snprintf(out, cap, "%s", fontName); return out; }

    char mapped[ANDROID_PATH_MAX];
    const char *ap = android_path(fontName, mapped, sizeof(mapped));
    if (ap && file_is_reg(ap)) { snprintf(out, cap, "%s", ap); return out; }

    snprintf(out, cap, "%s/assets/%s", root, fontName[0] == '/' ? fontName + 1 : fontName);
    if (file_is_reg(out)) return out;

    const char *slash = strrchr(fontName, '/');
    const char *base = slash ? slash + 1 : fontName;
    snprintf(out, cap, "%s/assets/fonts/%s", root, base);
    if (file_is_reg(out)) return out;

    /* Check for Bold hint */
    if (strstr(fontName, "bold") || strstr(fontName, "Bold")) {
      snprintf(out, cap, "%s/assets/fonts/arial_bold.ttf", root);
      if (file_is_reg(out)) return out;
    }
  }

  static const char *const k_fallbacks[] = {
    "assets/fonts/Arial_Regular.ttf",
    "assets/fonts/Roboto-Regular.ttf",
    "assets/fonts/arial.ttf",
    "assets/fonts/arial_bold.ttf",
  };
  for (unsigned i = 0; i < sizeof(k_fallbacks) / sizeof(*k_fallbacks); i++) {
    snprintf(out, cap, "%s/%s", root, k_fallbacks[i]);
    if (file_is_reg(out)) return out;
  }
  return NULL;
}

static CachedFont *get_or_load_font_locked(const char *fontName) {
  char path[ANDROID_PATH_MAX];
  const char *resolved = resolve_font_path(fontName, path, sizeof(path));
  if (!resolved) return NULL;

  for (int i = 0; i < MAX_FONT_CACHE; i++) {
    if (g_fonts[i].used && !strcmp(g_fonts[i].key, resolved)) {
      return &g_fonts[i];
    }
  }

  int slot = -1;
  for (int i = 0; i < MAX_FONT_CACHE; i++) {
    if (!g_fonts[i].used) { slot = i; break; }
  }
  if (slot < 0) return &g_fonts[0];

  size_t ttf_sz = 0;
  uint8_t *data = read_whole_file(resolved, &ttf_sz);
  if (!data) return NULL;

  stbtt_fontinfo info;
  int off = stbtt_GetFontOffsetForIndex(data, 0);
  if (off < 0 || !stbtt_InitFont(&info, data, off)) {
    free(data);
    LOGW("font", "stbtt_InitFont failed for %s", resolved);
    return NULL;
  }

  g_fonts[slot].used = 1;
  snprintf(g_fonts[slot].key, sizeof(g_fonts[slot].key), "%s", resolved);
  g_fonts[slot].ttf_data = data;
  g_fonts[slot].info = info;
  LOGI("font", "Loaded TTF (%zu KB): %s", ttf_sz >> 10, resolved);
  return &g_fonts[slot];
}

static int vk_decode_utf8(const uint8_t *src, int len, uint32_t **out_cps) {
  if (!src || len <= 0) { *out_cps = NULL; return 0; }
  uint32_t *cps = (uint32_t *)malloc((size_t)(len + 1) * sizeof(uint32_t));
  if (!cps) { *out_cps = NULL; return 0; }
  int n = 0;
  int i = 0;
  while (i < len) {
    uint8_t c0 = src[i];
    if (c0 == 0) break;
    if (c0 == '\r') { i++; continue; }
    if (c0 < 0x80) {
      cps[n++] = c0;
      i += 1;
    } else if ((c0 & 0xE0) == 0xC0 && i + 1 < len && (src[i + 1] & 0xC0) == 0x80) {
      cps[n++] = ((uint32_t)(c0 & 0x1F) << 6) | (uint32_t)(src[i + 1] & 0x3F);
      i += 2;
    } else if ((c0 & 0xF0) == 0xE0 && i + 2 < len && (src[i + 1] & 0xC0) == 0x80 && (src[i + 2] & 0xC0) == 0x80) {
      cps[n++] = ((uint32_t)(c0 & 0x0F) << 12) | ((uint32_t)(src[i + 1] & 0x3F) << 6) | (uint32_t)(src[i + 2] & 0x3F);
      i += 3;
    } else if ((c0 & 0xF8) == 0xF0 && i + 3 < len && (src[i + 1] & 0xC0) == 0x80 &&
               (src[i + 2] & 0xC0) == 0x80 && (src[i + 3] & 0xC0) == 0x80) {
      cps[n++] = ((uint32_t)(c0 & 0x07) << 18) | ((uint32_t)(src[i + 1] & 0x3F) << 12) |
                 ((uint32_t)(src[i + 2] & 0x3F) << 6) | (uint32_t)(src[i + 3] & 0x3F);
      i += 4;
    } else {
      cps[n++] = c0;
      i += 1;
    }
  }
  *out_cps = cps;
  return n;
}

typedef struct {
  int   start;
  int   count;
  float width;
} TextLine;

static int clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

static void blend_premul_pixel(uint8_t *dst, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
  if (a == 0) return;
  uint32_t sr = (uint32_t)r * a / 255u;
  uint32_t sg = (uint32_t)g * a / 255u;
  uint32_t sb = (uint32_t)b * a / 255u;
  uint32_t sa = a;
  uint32_t inv = 255u - sa;
  uint32_t dr = sr + (uint32_t)dst[0] * inv / 255u;
  uint32_t dg = sg + (uint32_t)dst[1] * inv / 255u;
  uint32_t db = sb + (uint32_t)dst[2] * inv / 255u;
  uint32_t da = sa + (uint32_t)dst[3] * inv / 255u;
  dst[0] = (uint8_t)(dr > 255u ? 255u : dr);
  dst[1] = (uint8_t)(dg > 255u ? 255u : dg);
  dst[2] = (uint8_t)(db > 255u ? 255u : db);
  dst[3] = (uint8_t)(da > 255u ? 255u : da);
}

static void submit_bitmap_dc(int w, int h, const uint8_t *rgba) {
  if (!g_dc_resolved) {
    g_dc_resolved = 1;
    g_fn_init_dc = (init_bitmap_dc_fn)so_try_find_addr_rx(&mygame_mod, "Java_org_cocos2dx_lib_Cocos2dxBitmap_nativeInitBitmapDC");
  }
  if (!g_fn_init_dc) return;
  void *arr = jni_make_byte_array(rgba, w * h * 4);
  if (arr) {
    g_fn_init_dc(fake_env, NULL, w, h, arr);
    jni_free_temp(arr);
  }
}

int vk_create_text_bitmap_shadow_stroke(
    const uint8_t *utf8_bytes, int utf8_len,
    const char *fontName,
    int fontSize,
    int tintR, int tintG, int tintB, int tintA,
    int alignment,
    int maxWidth, int maxHeight,
    float extraF,
    int shadow, float shadowDX, float shadowDY, float shadowBlur, float shadowOpacity,
    int stroke, int strokeR, int strokeG, int strokeB, int strokeA, float strokeSize,
    int enableWrap, int overflow) {
  (void)extraF;
  (void)shadowBlur;
  (void)overflow;

  if (fontSize <= 0) fontSize = 24;
  if (fontSize < 8)  fontSize = 8;
  if (fontSize > 128) fontSize = 128;

  tintR = clampi(tintR, 0, 255);
  tintG = clampi(tintG, 0, 255);
  tintB = clampi(tintB, 0, 255);
  tintA = clampi(tintA, 0, 255);
  if (tintA == 0) tintA = 255; /* Guard if Color3B alpha was 0 */

  strokeR = clampi(strokeR, 0, 255);
  strokeG = clampi(strokeG, 0, 255);
  strokeB = clampi(strokeB, 0, 255);
  strokeA = clampi(strokeA, 0, 255);

  uint32_t *cps = NULL;
  int n_cps = vk_decode_utf8(utf8_bytes, utf8_len, &cps);
  if (n_cps <= 0 || !cps) {
    free(cps);
    uint8_t blank[4] = {0, 0, 0, 0};
    submit_bitmap_dc(1, 1, blank);
    return 1;
  }

  font_lock();
  CachedFont *cf = get_or_load_font_locked(fontName);
  if (!cf) {
    mutexUnlock(&g_font_lock);
    free(cps);
    return 0;
  }

  float scale = stbtt_ScaleForPixelHeight(&cf->info, (float)fontSize);
  int ascent = 0, descent = 0, lineGap = 0;
  stbtt_GetFontVMetrics(&cf->info, &ascent, &descent, &lineGap);
  int asc_px = (int)ceilf((float)ascent * scale);
  int line_h = (int)ceilf((float)(ascent - descent + lineGap) * scale);
  if (line_h < fontSize) line_h = fontSize;

  /* Compute codepoint advances */
  float *adv = (float *)malloc((size_t)n_cps * sizeof(float));
  if (!adv) {
    mutexUnlock(&g_font_lock);
    free(cps);
    return 0;
  }
  for (int i = 0; i < n_cps; i++) {
    int aw = 0, lsb = 0;
    if (cps[i] == '\n') { adv[i] = 0.0f; continue; }
    stbtt_GetCodepointHMetrics(&cf->info, (int)cps[i], &aw, &lsb);
    float a = (float)aw * scale;
    if (i + 1 < n_cps && cps[i + 1] != '\n') {
      int kern = stbtt_GetCodepointKernAdvance(&cf->info, (int)cps[i], (int)cps[i + 1]);
      a += (float)kern * scale;
    }
    adv[i] = a;
  }

  /* Break text into lines */
  int max_lines = n_cps + 1;
  TextLine *lines = (TextLine *)calloc((size_t)max_lines, sizeof(TextLine));
  if (!lines) {
    mutexUnlock(&g_font_lock);
    free(adv); free(cps);
    return 0;
  }
  int num_lines = 0;
  float wrap_lim = (maxWidth > 0 && enableWrap) ? (float)maxWidth : 1e9f;

  int i = 0;
  while (i < n_cps) {
    if (cps[i] == '\n') {
      lines[num_lines].start = i;
      lines[num_lines].count = 0;
      lines[num_lines].width = 0.0f;
      num_lines++;
      i++;
      continue;
    }
    int line_start = i;
    int last_space = -1;
    float w = 0.0f;
    float w_at_space = 0.0f;
    int line_end = i;

    while (i < n_cps && cps[i] != '\n') {
      float next_w = w + adv[i];
      if (maxWidth > 0 && enableWrap && next_w > wrap_lim && i > line_start) {
        if (last_space > line_start) {
          line_end = last_space;
          w = w_at_space;
          i = last_space + 1;
        } else {
          line_end = i;
        }
        goto emit_line;
      }
      w = next_w;
      if (cps[i] == ' ' || cps[i] == '\t') {
        last_space = i;
        w_at_space = w;
      }
      i++;
      line_end = i;
    }
    if (i < n_cps && cps[i] == '\n') i++;

  emit_line:
    lines[num_lines].start = line_start;
    lines[num_lines].count = line_end - line_start;
    lines[num_lines].width = w;
    num_lines++;
  }
  if (num_lines == 0) {
    lines[0].start = 0; lines[0].count = 0; lines[0].width = 0.0f; num_lines = 1;
  }

  float max_line_w = 0.0f;
  for (int li = 0; li < num_lines; li++) {
    if (lines[li].width > max_line_w) max_line_w = lines[li].width;
  }

  int pad = (stroke && strokeSize > 0.0f) ? (int)ceilf(strokeSize) : 0;
  if (pad > 6) pad = 6;
  int sh_dx = shadow ? (int)roundf(shadowDX) : 0;
  int sh_dy = shadow ? (int)roundf(shadowDY) : 0;
  int sh_ax = abs(sh_dx); if (sh_ax > 8) { sh_ax = 8; sh_dx = (sh_dx < 0) ? -8 : 8; }
  int sh_ay = abs(sh_dy); if (sh_ay > 8) { sh_ay = 8; sh_dy = (sh_dy < 0) ? -8 : 8; }

  int content_w = (int)ceilf(max_line_w) + pad * 2 + sh_ax + 2;
  int content_h = num_lines * line_h + pad * 2 + sh_ay + 2;

  int bmp_w = (maxWidth > 0) ? maxWidth : content_w;
  int bmp_h = (maxHeight > 0) ? maxHeight : content_h;
  bmp_w = clampi(bmp_w, 1, MAX_BMP_DIM);
  bmp_h = clampi(bmp_h, 1, MAX_BMP_DIM);

  uint8_t *alpha_mask = (uint8_t *)calloc((size_t)bmp_w * (size_t)bmp_h, 1);
  uint8_t *rgba = (uint8_t *)calloc((size_t)bmp_w * (size_t)bmp_h * 4u, 1);
  if (!alpha_mask || !rgba) {
    mutexUnlock(&g_font_lock);
    free(alpha_mask); free(rgba); free(lines); free(adv); free(cps);
    return 0;
  }

  int hAlign = alignment & 0x0f;
  int vAlign = (alignment >> 4) & 0x0f;

  int y0 = pad;
  if (vAlign == 2)      y0 = bmp_h - content_h + pad;
  else if (vAlign == 3) y0 = (bmp_h - content_h) / 2 + pad;

  int scratch_cap = (fontSize * 3 + 32) * (fontSize * 3 + 32);
  uint8_t *scratch = (uint8_t *)malloc((size_t)scratch_cap);

  for (int li = 0; li < num_lines; li++) {
    int line_w_px = (int)ceilf(lines[li].width);
    int x0 = pad;
    if (hAlign == 2)      x0 = bmp_w - pad - line_w_px;
    else if (hAlign == 3) x0 = (bmp_w - line_w_px) / 2;

    float pen_x = (float)x0;
    int baseline = y0 + li * line_h + asc_px;

    for (int k = 0; k < lines[li].count; k++) {
      int idx = lines[li].start + k;
      uint32_t cp = cps[idx];
      int ix0 = 0, iy0 = 0, ix1 = 0, iy1 = 0;
      float sub_x = pen_x - floorf(pen_x);
      stbtt_GetCodepointBitmapBoxSubpixel(&cf->info, (int)cp, scale, scale, sub_x, 0.0f, &ix0, &iy0, &ix1, &iy1);
      int gw = ix1 - ix0;
      int gh = iy1 - iy0;
      if (gw > 0 && gh > 0 && scratch && gw * gh <= scratch_cap) {
        stbtt_MakeCodepointBitmapSubpixel(&cf->info, scratch, gw, gh, gw, scale, scale, sub_x, 0.0f, (int)cp);
        int gx = (int)floorf(pen_x) + ix0;
        int gy = baseline + iy0;
        for (int py = 0; py < gh; py++) {
          int dy = gy + py;
          if (dy < 0 || dy >= bmp_h) continue;
          const uint8_t *srow = scratch + py * gw;
          uint8_t *drow = alpha_mask + dy * bmp_w;
          for (int px = 0; px < gw; px++) {
            int dx = gx + px;
            if (dx < 0 || dx >= bmp_w) continue;
            uint8_t a = srow[px];
            if (a > drow[dx]) drow[dx] = a;
          }
        }
      }
      pen_x += adv[idx];
    }
  }
  free(scratch);
  mutexUnlock(&g_font_lock);

  /* Composite Shadow */
  if (shadow && shadowOpacity > 0.01f) {
    float sop = shadowOpacity > 1.0f ? 1.0f : shadowOpacity;
    for (int y = 0; y < bmp_h; y++) {
      int sy = y - sh_dy;
      if (sy < 0 || sy >= bmp_h) continue;
      for (int x = 0; x < bmp_w; x++) {
        int sx = x - sh_dx;
        if (sx < 0 || sx >= bmp_w) continue;
        uint8_t a = alpha_mask[sy * bmp_w + sx];
        if (a) {
          uint8_t sa = (uint8_t)((float)a * sop);
          blend_premul_pixel(&rgba[(y * bmp_w + x) * 4], 0, 0, 0, sa);
        }
      }
    }
  }

  /* Composite Stroke (circular dilation of radius pad) */
  if (stroke && pad > 0 && strokeA > 0) {
    int r2 = pad * pad;
    for (int y = 0; y < bmp_h; y++) {
      for (int x = 0; x < bmp_w; x++) {
        uint8_t best = 0;
        for (int oy = -pad; oy <= pad; oy++) {
          int sy = y + oy;
          if (sy < 0 || sy >= bmp_h) continue;
          for (int ox = -pad; ox <= pad; ox++) {
            if (ox * ox + oy * oy > r2) continue;
            int sx = x + ox;
            if (sx < 0 || sx >= bmp_w) continue;
            uint8_t a = alpha_mask[sy * bmp_w + sx];
            if (a > best) best = a;
          }
        }
        if (best) {
          uint8_t sa = (uint8_t)((uint32_t)best * (uint32_t)strokeA / 255u);
          blend_premul_pixel(&rgba[(y * bmp_w + x) * 4], (uint8_t)strokeR, (uint8_t)strokeG, (uint8_t)strokeB, sa);
        }
      }
    }
  }

  /* Composite Foreground Fill */
  for (int y = 0; y < bmp_h; y++) {
    for (int x = 0; x < bmp_w; x++) {
      uint8_t a = alpha_mask[y * bmp_w + x];
      if (a) {
        uint8_t fa = (uint8_t)((uint32_t)a * (uint32_t)tintA / 255u);
        blend_premul_pixel(&rgba[(y * bmp_w + x) * 4], (uint8_t)tintR, (uint8_t)tintG, (uint8_t)tintB, fa);
      }
    }
  }

  submit_bitmap_dc(bmp_w, bmp_h, rgba);

  static int s_tip_logs = 0;
  if (s_tip_logs < 8 && utf8_bytes && utf8_len > 0) {
    char dbg[96];
    int ncp = utf8_len < (int)sizeof(dbg) - 1 ? utf8_len : (int)sizeof(dbg) - 1;
    memcpy(dbg, utf8_bytes, (size_t)ncp);
    dbg[ncp] = '\0';
    if (strstr(dbg, "Khinh") || strstr(dbg, "tay kh") || strstr(dbg, "lông") || strstr(dbg, "Nắm")) {
      LOGI("font", "tip#%d font='%s' sz=%d stroke=%d bmp=%dx%d txt='%s'",
           s_tip_logs++, fontName ? fontName : "", fontSize, stroke, bmp_w, bmp_h, dbg);
    }
  }

  free(alpha_mask);
  free(rgba);
  free(lines);
  free(adv);
  free(cps);
  return 1;
}
