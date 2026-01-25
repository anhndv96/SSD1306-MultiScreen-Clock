#include "ssd1306_64x32_i2c.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>

/* ---------------- Low level I2C ---------------- */
static constexpr uint8_t CMD_SET_PRECHARGE          = 0xD9;
static constexpr uint8_t CMD_SET_VCOM               = 0xDB;
static constexpr uint8_t CMD_SET_CONTRAST           = 0x81;

static inline void oled_cmd(ssd1306_t *dev, uint8_t cmd)
{
    uint8_t buf[2] = {0x00, cmd}; // Co=0, D/C#=0
    i2c_master_write_to_device(
        dev->i2c_port,
        dev->i2c_addr,
        buf,
        sizeof(buf),
        pdMS_TO_TICKS(20)
    );
}

static inline void oled_data(ssd1306_t *dev, const uint8_t *data, size_t len)
{
    uint8_t buf[17]; // 1 control + 16 data
    buf[0] = 0x40;   // Co=0, D/C#=1

    while (len) {
        size_t chunk = (len > 16) ? 16 : len;
        memcpy(&buf[1], data, chunk);

        i2c_master_write_to_device(
            dev->i2c_port,
            dev->i2c_addr,
            buf,
            chunk + 1,
            pdMS_TO_TICKS(20)
        );

        data += chunk;
        len  -= chunk;
    }
}

/* ---------------- Public API ---------------- */

void ssd1306_init(ssd1306_t *dev)
{
    /* SSD1306 64x32 – Horizontal Addressing Mode */
    static const uint8_t init_seq[] = {
        0xAE,           // Display OFF

        0xD5, 0x80,     // Clock divide
        0xA8, 0x1F,     // MUX ratio = 32
        0xD3, 0x00,     // Display offset
        0x40,           // Start line

        0x8D, 0x14,     // Enable charge pump

        0x20, 0x00,     // *** Horizontal addressing mode ***

        0xA0,           // Segment remap
        0xC0,           // COM scan dec
        0xDA, 0x12,     // COM pins for 64x32

        0x81, 0x7F,     // Contrast
        0xA4,           // Resume RAM display
        0xA6,           // Normal display

        0xAF            // Display ON
    };

    for (uint32_t i = 0; i < sizeof(init_seq); i++) {
        oled_cmd(dev, init_seq[i]);
    }

    vTaskDelay(pdMS_TO_TICKS(10));
    ssd1306_clear(dev);
}

void ssd1306_clear(ssd1306_t *dev)
{
    static uint8_t empty[256];
    memset(empty, 0x00, sizeof(empty));
    ssd1306_send_frame(dev, empty);
}

/* ---------------- Framebuffer ---------------- */

void ssd1306_send_frame(ssd1306_t *dev, const uint8_t *fb)
{
    /* Column range: 0–63 */
    oled_cmd(dev, 0x21);
    oled_cmd(dev, 0x20);
    oled_cmd(dev, 0x5F);

    /* Page range: 0–3 */
    oled_cmd(dev, 0x22);
    oled_cmd(dev, 0x00);
    oled_cmd(dev, 0x03);

    /* Send full framebuffer (256 bytes) */
    oled_data(dev, fb, 256);
}

void oledI2CsetBrightness(ssd1306_t *dev, uint8_t level)
{
    if (level > 100) level = 100;

    /* ================= CONTRAST (0x81) ================= */
    // 0–100 → 1–255
    uint8_t contrast = 1 + (level * 254) / 100;

    /* ================= PRE-CHARGE (0xD9) ================= */
    // Map 0–100 → 1–15
    uint8_t pre = 1 + (level * 14) / 100;

    // Phase2 | Phase1 (symmetrical)
    uint8_t precharge = (pre << 4) | 0x1;

    /* ================= VCOMH (0xDB) ================= */
    // SSD1306 supports only these values:
    // 0x00 → ~0.65*VCC (darkest)
    // 0x20 → ~0.77*VCC
    // 0x30 → ~0.83*VCC (brightest)

    uint8_t vcomh;
    if (level < 20)      vcomh = 0x00;
    else if (level < 60) vcomh = 0x20;
    else                 vcomh = 0x30;

    /* ================= SEND COMMANDS ================= */
    oled_cmd(dev, CMD_SET_CONTRAST);
    oled_cmd(dev, contrast);

    oled_cmd(dev, CMD_SET_PRECHARGE);
    oled_cmd(dev, precharge);

    oled_cmd(dev, CMD_SET_VCOM);
    oled_cmd(dev, vcomh);

}