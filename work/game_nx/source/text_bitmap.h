/* text_bitmap.h -- System font rasterizer for Cocos2dxBitmap.createTextBitmapShadowStroke. */
#ifndef VK_TEXT_BITMAP_H
#define VK_TEXT_BITMAP_H

#include <stdint.h>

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
    int enableWrap, int overflow);

#endif /* VK_TEXT_BITMAP_H */
