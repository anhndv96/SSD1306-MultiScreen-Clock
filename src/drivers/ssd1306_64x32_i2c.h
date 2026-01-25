#pragma once
#include <stdint.h>
#include "driver/i2c.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    i2c_port_t i2c_port;
    uint8_t    i2c_addr;
} ssd1306_t;

void ssd1306_init(ssd1306_t *dev);
void ssd1306_clear(ssd1306_t *dev);
void ssd1306_draw_colon_big(ssd1306_t *dev);
void oledI2CsetBrightness(ssd1306_t *dev, uint8_t level);
void ssd1306_send_frame(ssd1306_t *dev, const uint8_t *fb);

#ifdef __cplusplus
}
#endif
