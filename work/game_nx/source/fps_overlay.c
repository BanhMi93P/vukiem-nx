/* fps_overlay.c -- State-preserving GLES2 top-left FPS pill overlay. */
#include "fps_overlay.h"

#include <GLES2/gl2.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define BOX_W 128
#define BOX_H 32

/* Compact 5x7 bitmap font (5 columns, LSB=top row, MSB=bit6 bottom row) */
typedef struct { char ch; uint8_t cols[5]; } Glyph5x7;
static const Glyph5x7 k_font[] = {
  {'0', {0x3E, 0x51, 0x49, 0x45, 0x3E}},
  {'1', {0x00, 0x42, 0x7F, 0x40, 0x00}},
  {'2', {0x42, 0x61, 0x51, 0x49, 0x46}},
  {'3', {0x21, 0x41, 0x45, 0x4B, 0x31}},
  {'4', {0x18, 0x14, 0x12, 0x7F, 0x10}},
  {'5', {0x27, 0x45, 0x45, 0x45, 0x39}},
  {'6', {0x3C, 0x4A, 0x49, 0x49, 0x30}},
  {'7', {0x01, 0x71, 0x09, 0x05, 0x03}},
  {'8', {0x36, 0x49, 0x49, 0x49, 0x36}},
  {'9', {0x06, 0x49, 0x49, 0x29, 0x1E}},
  {'F', {0x7F, 0x09, 0x09, 0x09, 0x01}},
  {'P', {0x7F, 0x09, 0x09, 0x09, 0x06}},
  {'S', {0x46, 0x49, 0x49, 0x49, 0x31}},
  {':', {0x00, 0x36, 0x36, 0x00, 0x00}},
  {'.', {0x00, 0x60, 0x60, 0x00, 0x00}},
  {'-', {0x08, 0x08, 0x08, 0x08, 0x08}},
  {' ', {0x00, 0x00, 0x00, 0x00, 0x00}},
};

static const uint8_t *find_glyph(char ch) {
  for (unsigned i = 0; i < sizeof(k_font) / sizeof(*k_font); i++) {
    if (k_font[i].ch == ch) return k_font[i].cols;
  }
  return k_font[sizeof(k_font) / sizeof(*k_font) - 1].cols;
}

static GLuint g_prog = 0;
static GLuint g_tex  = 0;
static GLuint g_vbo  = 0;
static GLint  g_u_tex = -1;
static int    g_gl_ready = 0;
static int    g_gl_failed = 0;

static uint64_t g_win_start_ns = 0;
static int      g_win_frames = 0;
static int      g_disp_fps = 0;
static int      g_last_tex_fps = -1;
static uint8_t  g_rgba[BOX_W * BOX_H * 4];

static uint64_t mono_ns(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static GLuint compile_shader(GLenum type, const char *src) {
  GLuint s = glCreateShader(type);
  if (!s) return 0;
  glShaderSource(s, 1, &src, NULL);
  glCompileShader(s);
  GLint ok = 0;
  glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
  if (!ok) { glDeleteShader(s); return 0; }
  return s;
}

static int init_gl_resources(void) {
  if (g_gl_ready) return 1;
  if (g_gl_failed) return 0;

  static const char *k_vs =
    "attribute vec2 a_pos;\n"
    "attribute vec2 a_uv;\n"
    "varying vec2 v_uv;\n"
    "void main() {\n"
    "  gl_Position = vec4(a_pos, 0.0, 1.0);\n"
    "  v_uv = a_uv;\n"
    "}\n";
  static const char *k_fs =
    "precision mediump float;\n"
    "varying vec2 v_uv;\n"
    "uniform sampler2D u_tex;\n"
    "void main() {\n"
    "  gl_FragColor = texture2D(u_tex, v_uv);\n"
    "}\n";

  GLuint vs = compile_shader(GL_VERTEX_SHADER, k_vs);
  GLuint fs = compile_shader(GL_FRAGMENT_SHADER, k_fs);
  if (!vs || !fs) {
    if (vs) glDeleteShader(vs);
    if (fs) glDeleteShader(fs);
    g_gl_failed = 1;
    return 0;
  }

  g_prog = glCreateProgram();
  glAttachShader(g_prog, vs);
  glAttachShader(g_prog, fs);
  glBindAttribLocation(g_prog, 0, "a_pos");
  glBindAttribLocation(g_prog, 1, "a_uv");
  glLinkProgram(g_prog);
  glDeleteShader(vs);
  glDeleteShader(fs);

  GLint linked = 0;
  glGetProgramiv(g_prog, GL_LINK_STATUS, &linked);
  if (!linked) {
    glDeleteProgram(g_prog);
    g_prog = 0;
    g_gl_failed = 1;
    return 0;
  }
  g_u_tex = glGetUniformLocation(g_prog, "u_tex");

  glGenTextures(1, &g_tex);
  glBindTexture(GL_TEXTURE_2D, g_tex);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, BOX_W, BOX_H, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);

  glGenBuffers(1, &g_vbo);
  g_gl_ready = 1;
  return 1;
}

static void put_px(int x, int y, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
  if (x < 0 || x >= BOX_W || y < 0 || y >= BOX_H) return;
  uint8_t *d = &g_rgba[(y * BOX_W + x) * 4];
  d[0] = r; d[1] = g; d[2] = b; d[3] = a;
}

static void rebuild_fps_texture(int fps) {
  for (int y = 0; y < BOX_H; y++) {
    for (int x = 0; x < BOX_W; x++) {
      int border = (x == 0 || x == BOX_W - 1 || y == 0 || y == BOX_H - 1);
      if (border) put_px(x, y, 70, 75, 85, 200);
      else        put_px(x, y, 10, 12, 16, 170);
    }
  }

  uint8_t cr = 80, cg = 240, cb = 100;
  if (fps < 30)      { cr = 255; cg = 75;  cb = 75;  }
  else if (fps < 50) { cr = 255; cg = 215; cb = 65;  }

  char text[24];
  snprintf(text, sizeof(text), "FPS: %d", fps);

  int scale = 2;
  int pen_x = 10;
  int pen_y = 9;
  for (int i = 0; text[i]; i++) {
    const uint8_t *cols = find_glyph(text[i]);
    for (int c = 0; c < 5; c++) {
      uint8_t bits = cols[c];
      for (int r = 0; r < 7; r++) {
        if (bits & (1u << r)) {
          for (int sy = 0; sy < scale; sy++) {
            for (int sx = 0; sx < scale; sx++) {
              int px = pen_x + c * scale + sx;
              int py = pen_y + r * scale + sy;
              put_px(px + 1, py + 1, 0, 0, 0, 230);
            }
          }
        }
      }
    }
    for (int c = 0; c < 5; c++) {
      uint8_t bits = cols[c];
      for (int r = 0; r < 7; r++) {
        if (bits & (1u << r)) {
          for (int sy = 0; sy < scale; sy++) {
            for (int sx = 0; sx < scale; sx++) {
              int px = pen_x + c * scale + sx;
              int py = pen_y + r * scale + sy;
              put_px(px, py, cr, cg, cb, 255);
            }
          }
        }
      }
    }
    pen_x += 6 * scale;
  }

  glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, BOX_W, BOX_H, GL_RGBA, GL_UNSIGNED_BYTE, g_rgba);
  g_last_tex_fps = fps;
}

typedef struct {
  GLint   enabled;
  GLint   size;
  GLint   type;
  GLint   normalized;
  GLint   stride;
  GLint   buf_binding;
  GLvoid *pointer;
} SavedAttrib;

static void save_attrib(GLuint idx, SavedAttrib *out) {
  glGetVertexAttribiv(idx, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &out->enabled);
  glGetVertexAttribiv(idx, GL_VERTEX_ATTRIB_ARRAY_SIZE, &out->size);
  glGetVertexAttribiv(idx, GL_VERTEX_ATTRIB_ARRAY_TYPE, &out->type);
  glGetVertexAttribiv(idx, GL_VERTEX_ATTRIB_ARRAY_NORMALIZED, &out->normalized);
  glGetVertexAttribiv(idx, GL_VERTEX_ATTRIB_ARRAY_STRIDE, &out->stride);
  glGetVertexAttribiv(idx, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &out->buf_binding);
  glGetVertexAttribPointerv(idx, GL_VERTEX_ATTRIB_ARRAY_POINTER, &out->pointer);
}

static void restore_attrib(GLuint idx, const SavedAttrib *in) {
  glBindBuffer(GL_ARRAY_BUFFER, (GLuint)in->buf_binding);
  if (in->size >= 1 && in->size <= 4) {
    glVertexAttribPointer(idx, in->size, (GLenum)in->type, (GLboolean)in->normalized, in->stride, in->pointer);
  }
  if (in->enabled) glEnableVertexAttribArray(idx);
  else             glDisableVertexAttribArray(idx);
}

void vk_fps_overlay_render(int screen_w, int screen_h) {
  if (screen_w <= 0 || screen_h <= 0) return;

  uint64_t now = mono_ns();
  if (!g_win_start_ns) g_win_start_ns = now;
  g_win_frames++;
  uint64_t dt = now - g_win_start_ns;
  if (dt >= 250000000ULL) {
    g_disp_fps = (int)((uint64_t)g_win_frames * 1000000000ULL / dt);
    if (g_disp_fps > 999) g_disp_fps = 999;
    g_win_frames = 0;
    g_win_start_ns = now;
  }

  if (!g_gl_ready && !g_gl_failed) {
    /* Save minimal bindings before creating shaders/textures */
    GLint prev_tex = 0, prev_act = 0;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_act);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex);
    init_gl_resources();
    glBindTexture(GL_TEXTURE_2D, (GLuint)prev_tex);
    glActiveTexture((GLenum)prev_act);
  }
  if (!g_gl_ready) return;

  /* Save full GLES2 state touched by this pass */
  GLint prev_prog = 0, prev_vbo = 0, prev_ebo = 0, prev_act = 0, prev_tex0 = 0;
  GLint prev_vp[4] = {0, 0, screen_w, screen_h};
  GLint prev_bsrc_rgb = 0, prev_bdst_rgb = 0, prev_bsrc_a = 0, prev_bdst_a = 0;
  GLboolean prev_mask[4] = {GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE};

  glGetIntegerv(GL_CURRENT_PROGRAM, &prev_prog);
  glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prev_vbo);
  glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &prev_ebo);
  glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_act);
  glGetIntegerv(GL_VIEWPORT, prev_vp);
  glGetBooleanv(GL_COLOR_WRITEMASK, prev_mask);

  GLboolean prev_blend   = glIsEnabled(GL_BLEND);
  GLboolean prev_depth   = glIsEnabled(GL_DEPTH_TEST);
  GLboolean prev_cull    = glIsEnabled(GL_CULL_FACE);
  GLboolean prev_scissor = glIsEnabled(GL_SCISSOR_TEST);
  GLboolean prev_stencil = glIsEnabled(GL_STENCIL_TEST);

  glGetIntegerv(GL_BLEND_SRC_RGB, &prev_bsrc_rgb);
  glGetIntegerv(GL_BLEND_DST_RGB, &prev_bdst_rgb);
  glGetIntegerv(GL_BLEND_SRC_ALPHA, &prev_bsrc_a);
  glGetIntegerv(GL_BLEND_DST_ALPHA, &prev_bdst_a);

  SavedAttrib attr0, attr1;
  save_attrib(0, &attr0);
  save_attrib(1, &attr1);

  glActiveTexture(GL_TEXTURE0);
  glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex0);

  /* Render FPS quad at top-left */
  glViewport(0, 0, screen_w, screen_h);
  glDisable(GL_DEPTH_TEST);
  glDisable(GL_CULL_FACE);
  glDisable(GL_SCISSOR_TEST);
  glDisable(GL_STENCIL_TEST);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glEnable(GL_BLEND);
  glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

  glBindTexture(GL_TEXTURE_2D, g_tex);
  if (g_disp_fps != g_last_tex_fps) {
    rebuild_fps_texture(g_disp_fps);
  }

  float scale_f = (screen_h >= 1000) ? 1.5f : 1.0f;
  float x0_px = 12.0f;
  float y0_px = 10.0f;
  float w_px  = (float)BOX_W * scale_f;
  float h_px  = (float)BOX_H * scale_f;

  float x0 = (2.0f * x0_px / (float)screen_w) - 1.0f;
  float x1 = (2.0f * (x0_px + w_px) / (float)screen_w) - 1.0f;
  float y0 = 1.0f - (2.0f * y0_px / (float)screen_h);
  float y1 = 1.0f - (2.0f * (y0_px + h_px) / (float)screen_h);

  const float verts[16] = {
    x0, y0, 0.0f, 0.0f,
    x1, y0, 1.0f, 0.0f,
    x0, y1, 0.0f, 1.0f,
    x1, y1, 1.0f, 1.0f,
  };

  glUseProgram(g_prog);
  if (g_u_tex >= 0) glUniform1i(g_u_tex, 0);

  glBindBuffer(GL_ARRAY_BUFFER, g_vbo);
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
  glBufferData(GL_ARRAY_BUFFER, sizeof(verts), verts, GL_STREAM_DRAW);

  glEnableVertexAttribArray(0);
  glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), (const void *)0);
  glEnableVertexAttribArray(1);
  glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), (const void *)(2 * sizeof(float)));

  glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

  /* Restore full GLES2 state */
  restore_attrib(0, &attr0);
  restore_attrib(1, &attr1);

  glBindTexture(GL_TEXTURE_2D, (GLuint)prev_tex0);
  glActiveTexture((GLenum)prev_act);
  glBindBuffer(GL_ARRAY_BUFFER, (GLuint)prev_vbo);
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, (GLuint)prev_ebo);
  glUseProgram((GLuint)prev_prog);

  glViewport(prev_vp[0], prev_vp[1], prev_vp[2], prev_vp[3]);
  glColorMask(prev_mask[0], prev_mask[1], prev_mask[2], prev_mask[3]);
  glBlendFuncSeparate((GLenum)prev_bsrc_rgb, (GLenum)prev_bdst_rgb,
                      (GLenum)prev_bsrc_a,   (GLenum)prev_bdst_a);

  if (prev_blend)   glEnable(GL_BLEND);        else glDisable(GL_BLEND);
  if (prev_depth)   glEnable(GL_DEPTH_TEST);   else glDisable(GL_DEPTH_TEST);
  if (prev_cull)    glEnable(GL_CULL_FACE);    else glDisable(GL_CULL_FACE);
  if (prev_scissor) glEnable(GL_SCISSOR_TEST); else glDisable(GL_SCISSOR_TEST);
  if (prev_stencil) glEnable(GL_STENCIL_TEST); else glDisable(GL_STENCIL_TEST);
}

void vk_fps_overlay_shutdown(void) {
  if (g_vbo)  { glDeleteBuffers(1, &g_vbo);  g_vbo = 0; }
  if (g_tex)  { glDeleteTextures(1, &g_tex); g_tex = 0; }
  if (g_prog) { glDeleteProgram(g_prog);     g_prog = 0; }
  g_gl_ready = 0;
}
