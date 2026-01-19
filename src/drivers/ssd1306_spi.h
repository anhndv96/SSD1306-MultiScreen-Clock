#pragma once

#include <cstdint>
#include <cstddef>

#include "driver/spi_master.h"
#include "driver/gpio.h"
#include "esp_err.h"

class SSD1306 {
public:
    static constexpr uint16_t WIDTH  = 128;
    static constexpr uint16_t HEIGHT = 64;
    static constexpr size_t   BUF_SIZE = WIDTH * HEIGHT / 8;

    SSD1306();

    esp_err_t init(spi_device_handle_t spi,
                   gpio_num_t dc_pin,
                   gpio_num_t cs_pin);

    void clear();
    void display();

    uint8_t* buffer();

    /* Brightness: 0–100 (%) */
    void setBrightness(uint8_t percent);

private:
    spi_device_handle_t spi_;
    gpio_num_t dc_pin_;
    gpio_num_t cs_pin_;

    uint8_t buffer_[BUF_SIZE];

    /* low-level helpers */
    void sendByte(uint8_t v, bool data);
    void sendData(const uint8_t* buf, size_t len);
    void setArea();
};
