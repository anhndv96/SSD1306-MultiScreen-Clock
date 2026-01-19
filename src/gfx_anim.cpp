#include "gfx_anim.h"
#include <string.h>
#include <math.h>

// ================= EASING =================
float ease_apple(float p)
{
    if (p < 0.5f)
        return 4.0f * p * p * p;
    else {
        float f = -2.0f * p + 2.0f;
        return 1.0f - (f * f * f) * 0.5f;
    }
}
float ease_linear(float p)
{
    return p;
}

// ================= SLIDE EFFECT =================
void render_slide_frame(
    const uint8_t *from,
    const uint8_t *to,
    uint8_t *dst,
    float p
)
{
    p = ease_apple(p);

    int shift = (int)(OLED_W * p);

    memset(dst, 0, OLED_FB_SIZE);

    for (int page = 0; page < 8; page++) {
        int row = page * OLED_W;

        for (int x = 0; x < OLED_W; x++) {
            int src_x = x + shift;

            if (src_x < OLED_W) {
                dst[row + x] = from[row + src_x];
            } else {
                dst[row + x] = to[row + src_x - OLED_W];
            }
        }
    }
}