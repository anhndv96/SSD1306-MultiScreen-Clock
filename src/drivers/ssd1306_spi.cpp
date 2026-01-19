#include "ssd1306_spi.h"

#include "rom/ets_sys.h"
#include "esp_log.h"
#include <cstring>

/* ================== TAG ================== */
static const char *TAG = "SSD1306_SPI";

/* ================== SSD1306 COMMANDS ================== */
static constexpr uint8_t CMD_DISPLAY_OFF            = 0xAE;
static constexpr uint8_t CMD_DISPLAY_ON             = 0xAF;
static constexpr uint8_t CMD_ENTIRE_DISPLAY_ON      = 0xA4;
static constexpr uint8_t CMD_NORMAL_DISPLAY         = 0xA6;
static constexpr uint8_t CMD_SET_MULTIPLEX_RATIO    = 0xA8;
static constexpr uint8_t CMD_SET_COL                = 0x21;
static constexpr uint8_t CMD_SET_PAGE               = 0x22;
static constexpr uint8_t CMD_MEMORYMODE             = 0x20;
static constexpr uint8_t CMD_CHARGEPUMP             = 0x8D;
static constexpr uint8_t CMD_SET_PRECHARGE          = 0xD9;
static constexpr uint8_t CMD_SET_VCOM               = 0xDB;
static constexpr uint8_t CMD_SET_CONTRAST           = 0x81;

/* ================== CTOR ================== */
SSD1306::SSD1306()
    : spi_(nullptr),
      dc_pin_(GPIO_NUM_NC),
      cs_pin_(GPIO_NUM_NC)
{
    std::memset(buffer_, 0x00, sizeof(buffer_));
}

/* ================== PRIVATE ================== */
void SSD1306::sendByte(uint8_t v, bool data)
{
    spi_transaction_t t{};
    t.length = 8;
    t.tx_buffer = &v;

    gpio_set_level(dc_pin_, data);
    gpio_set_level(cs_pin_, 0);
    spi_device_transmit(spi_, &t);
    gpio_set_level(cs_pin_, 1);
}

void SSD1306::sendData(const uint8_t* buf, size_t len)
{
    if (!len) return;

    spi_transaction_t t{};
    t.length = len * 8;
    t.tx_buffer = buf;

    gpio_set_level(dc_pin_, 1);
    gpio_set_level(cs_pin_, 0);
    spi_device_transmit(spi_, &t);
    gpio_set_level(cs_pin_, 1);
}

void SSD1306::setArea()
{
    sendByte(CMD_SET_COL, 0);
    sendByte(0x00, 0);
    sendByte(0x7F, 0);

    sendByte(CMD_SET_PAGE, 0);
    sendByte(0x00, 0);
    sendByte(0x07, 0);
}

/* ================== PUBLIC API ================== */
esp_err_t SSD1306::init(spi_device_handle_t spi,
                        gpio_num_t dc_pin,
                        gpio_num_t cs_pin)
{
    spi_      = spi;
    dc_pin_   = dc_pin;
    cs_pin_   = cs_pin;

    /* INIT SEQUENCE */
    sendByte(CMD_DISPLAY_OFF, 0);
    sendByte(0xCF, 0);                                   
    sendByte(CMD_ENTIRE_DISPLAY_ON, 0);              
    sendByte(CMD_NORMAL_DISPLAY, 0);                 
    sendByte(CMD_SET_MULTIPLEX_RATIO, 0);            
    sendByte(0x3F, 0);                                   
    sendByte(0x00, 0);
    sendByte(CMD_MEMORYMODE, 0);
    sendByte(0x00, 0);
    sendByte(0xC8, 0);
    sendByte(0xA1, 0);
    sendByte(CMD_CHARGEPUMP, 0);
    sendByte(0x14, 0); // ON
    //sendByte(0x10, 0);  // OFF

    sendByte(CMD_SET_PRECHARGE, 0);
    sendByte(0x11, 0);   // LOW pre-charge

    sendByte(CMD_SET_VCOM, 0);
    sendByte(0x00, 0);   // LOW VCOM

    sendByte(0xDA, 0);
    sendByte(0x12, 0);

    /* DEFAULT 50% BRIGHTNESS */
    //setBrightness(5);

    clear();
    display();

    sendByte(CMD_DISPLAY_ON, 0);

    ESP_LOGI(TAG, "SSD1306 init done");
    return ESP_OK;
}

void SSD1306::clear()
{
    std::memset(buffer_, 0x00, BUF_SIZE);
}

void SSD1306::display()
{
    setArea();
    sendData(buffer_, BUF_SIZE);
}

void SSD1306::setBrightness(uint8_t level)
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
    sendByte(CMD_SET_CONTRAST, 0);
    sendByte(contrast, 0);

    sendByte(CMD_SET_PRECHARGE, 0);
    sendByte(precharge, 0);

    sendByte(CMD_SET_VCOM, 0);
    sendByte(vcomh, 0);
}

uint8_t* SSD1306::buffer()
{
    return buffer_;
}
