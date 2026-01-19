#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OLED_W 128
#define OLED_H 64
#define OLED_FB_SIZE 1024

void render_slide_frame(
    const uint8_t *from,
    const uint8_t *to,
    uint8_t *dst,
    float progress
);

float ease_apple(float p);

#ifdef __cplusplus
}
#endif