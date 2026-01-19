#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_random.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h> 
#include <sys/unistd.h> 
#include <sys/stat.h>   
#include "driver/spi_master.h"
#include "esp_spiffs.h" 
#include "rom/ets_sys.h" 

#include "ssd1306_spi.h"
#include "gfx_anim.h"

// --- TAG for ESP_LOG ---
static const char *TAG = "MY_CLOCK_MAIN";

// --- PIN DEFINITIONS for ESP32-S2 Mini ---
// Assuming standard VSPI bus mapping, adjust if your board uses different pins
#define SPI_HOST_ID  SPI2_HOST // ESP32-S2 has SPI2 (HSPI) and SPI3 (VSPI)
#define OLED_SCK_PIN 37 // Serial Clock (CLK) - Default VSPI CLK
#define OLED_MOSI_PIN 35 // Master Out Slave In (DATA) - Default VSPI MOSI
// These control pins are managed via GPIO driver
#define OLED_RST_PIN 33  // Reset
#define OLED_DC_PIN  18  // Data/Command

#define OLED_CS_PIN_HOUR_1  17  // Chip Select (Will be managed manually here)
#define OLED_CS_PIN_HOUR_2  21  // Chip Select (Will be managed manually here)
#define OLED_CS_PIN_MINUTE_1  34  // Chip Select (Will be managed manually here)
#define OLED_CS_PIN_MINUTE_2  36  // Chip Select (Will be managed manually here)
#define OLED_CS_PIN_SECOND_1  38  // Chip Select (Will be managed manually here)
#define OLED_CS_PIN_SECOND_2  15  // Chip Select (Will be managed manually here)



// --- DISPLAY CONSTANTS ---
#define TARGET_FPS      120
#define FLIP_TIME   0.5f
#define FRAME_PERIOD_MS (1000 / TARGET_FPS) // Approx. 16 milliseconds for 60 FPS
#define TOTAL_FRAMES ((int)(TARGET_FPS * FLIP_TIME))

// Global instance of the driver
SSD1306 OLED_HOUR1;
SSD1306 OLED_HOUR2;
SSD1306 OLED_MINUTE1;
SSD1306 OLED_MINUTE2;
SSD1306 OLED_SECOND1;
SSD1306 OLED_SECOND2;

// --- SPIFFS Initialization Function ---
void init_spiffs() {
    ESP_LOGI(TAG, "Initializing SPIFFS");

    esp_vfs_spiffs_conf_t conf = {
      .base_path = "/spiffs",
      .partition_label = NULL,
      .max_files = 5,   
      .format_if_mount_failed = true 
    };

    esp_err_t ret = esp_vfs_spiffs_register(&conf);
    // ... (Error handling omitted for brevity)
    if (ret != ESP_OK) { ESP_LOGE(TAG, "Failed to initialize SPIFFS (%s)", esp_err_to_name(ret)); }
}


bool readRawFrame(FILE *f, uint8_t *buf, size_t len)
{
    size_t n = fread(buf, 1, len, f);
    if (n < len) {
        // EOF hoặc file lỗi
        return false;
    }
    return true;
}


TaskHandle_t display_task_handles[6];
static uint8_t shared_main_digits_frame[10][1024];
static SemaphoreHandle_t spi_mutex;

void load_theme(void *arg) {
    FILE *f = fopen("/spiffs/main_digits.bin", "rb");
    uint8_t tmp[1024];

    for (int i = 0;i < 10;i++) {

        if (!readRawFrame(f, tmp, 1024)) {
            fseek(f, 0, SEEK_SET);
            readRawFrame(f, tmp, 1024);
        }

        //xSemaphoreTake(frame_mutex, portMAX_DELAY);
        memcpy(shared_main_digits_frame[i], tmp, 1024);
        //xSemaphoreGive(frame_mutex);

    }
    /* Notify tất cả display tasks */
    for (int i = 0; i < 6; i++) {
        if (display_task_handles[i]) {
            xTaskNotifyGive(display_task_handles[i]);
        }
    }
    vTaskDelete(NULL);
}

void oled_display_task(void *arg) {
    SSD1306 *oled = (SSD1306 *)arg;
    /* ⏸ Chờ frame mới */
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    int preDigit = -1;
    int currentDigit;

    while (1) {
        TickType_t xLastDigitTime = xTaskGetTickCount();
        currentDigit = esp_random() % 10;

        if(preDigit != -1)
        {
            for (int i = 0; i < TOTAL_FRAMES; i++)
            {
                TickType_t xLastFrameTime = xTaskGetTickCount();
                float t = (float)i / (TOTAL_FRAMES - 1);

                //xSemaphoreTake(frame_mutex, portMAX_DELAY);
                render_slide_frame(shared_main_digits_frame[preDigit], shared_main_digits_frame[currentDigit], oled->buffer(), t);
                //xSemaphoreGive(frame_mutex);

                xSemaphoreTake(spi_mutex, portMAX_DELAY);
                oled->display();
                xSemaphoreGive(spi_mutex);

                vTaskDelayUntil(&xLastFrameTime, pdMS_TO_TICKS(FRAME_PERIOD_MS));
            }
        }
        else
        {
            //xSemaphoreTake(frame_mutex, portMAX_DELAY);
            memcpy(oled->buffer(), shared_main_digits_frame[currentDigit], 1024);
            //xSemaphoreGive(frame_mutex);

            xSemaphoreTake(spi_mutex, portMAX_DELAY);
            oled->display();
            xSemaphoreGive(spi_mutex);
        }
        preDigit = currentDigit;
        

        vTaskDelayUntil(&xLastDigitTime, pdMS_TO_TICKS(1000));
    }
    vTaskDelete(NULL);
}
// Application entry point for ESP-IDF
extern "C" void app_main(void) {
    // ---------------------------------------------------------------------
    // PART 1: Hardware Setup
    // ---------------------------------------------------------------------
    
    vTaskDelay(pdMS_TO_TICKS(500)); //for debug only

    ESP_LOGI(TAG, "Starting INIT");

    /* SPI BUS INIT*/
    spi_bus_config_t buscfg = {
        .mosi_io_num = OLED_MOSI_PIN,
        .miso_io_num = -1, 
        .sclk_io_num = OLED_SCK_PIN,
        .max_transfer_sz = 0,
    };
    
    esp_err_t ret = spi_bus_initialize(SPI_HOST_ID, &buscfg, SPI_DMA_CH_AUTO);
    if (ret != ESP_OK) { ESP_LOGE(TAG, "Failed to initialize SPI bus."); return; }

    spi_device_interface_config_t devcfg = {
        .command_bits = 0,
        .address_bits = 0,
        .dummy_bits = 0,
        .mode = 0, 
        .clock_speed_hz = 10000000, // 10 MHz clock speed
        .spics_io_num = -1, 
        .queue_size = 7, 
    };

    spi_device_handle_t spi_handle;
    ret = spi_bus_add_device(SPI_HOST_ID, &devcfg, &spi_handle);
    if (ret != ESP_OK) { ESP_LOGE(TAG, "Failed to add SPI device."); return; }

    /*GPIO INIT FOR SPI SCREENS*/
    gpio_set_direction((gpio_num_t)OLED_DC_PIN, GPIO_MODE_OUTPUT);
    gpio_set_direction((gpio_num_t)OLED_RST_PIN, GPIO_MODE_OUTPUT);

    gpio_set_direction((gpio_num_t)OLED_CS_PIN_HOUR_1, GPIO_MODE_OUTPUT);
    gpio_set_direction((gpio_num_t)OLED_CS_PIN_HOUR_2, GPIO_MODE_OUTPUT);
    gpio_set_direction((gpio_num_t)OLED_CS_PIN_MINUTE_1, GPIO_MODE_OUTPUT);
    gpio_set_direction((gpio_num_t)OLED_CS_PIN_MINUTE_2, GPIO_MODE_OUTPUT);
    gpio_set_direction((gpio_num_t)OLED_CS_PIN_SECOND_1, GPIO_MODE_OUTPUT);
    gpio_set_direction((gpio_num_t)OLED_CS_PIN_SECOND_2, GPIO_MODE_OUTPUT);

    /*DISABLE CS PIN FOR 6 SCREENS*/
    gpio_set_level((gpio_num_t)OLED_CS_PIN_HOUR_1, 1);
    gpio_set_level((gpio_num_t)OLED_CS_PIN_HOUR_2, 1);
    gpio_set_level((gpio_num_t)OLED_CS_PIN_MINUTE_1, 1);
    gpio_set_level((gpio_num_t)OLED_CS_PIN_MINUTE_2, 1);
    gpio_set_level((gpio_num_t)OLED_CS_PIN_SECOND_1, 1);
    gpio_set_level((gpio_num_t)OLED_CS_PIN_SECOND_2, 1);

    /* RESET THE 6 SCREENS*/
    gpio_set_level((gpio_num_t)OLED_RST_PIN, 1);
    ets_delay_us(1000);
    gpio_set_level((gpio_num_t)OLED_RST_PIN, 0);
    ets_delay_us(10000);
    gpio_set_level((gpio_num_t)OLED_RST_PIN, 1);

    /*INIT THE 6 SCREENS*/
    OLED_HOUR1.init(spi_handle,(gpio_num_t)OLED_DC_PIN,(gpio_num_t)OLED_CS_PIN_HOUR_1);
    OLED_HOUR2.init(spi_handle,(gpio_num_t)OLED_DC_PIN,(gpio_num_t)OLED_CS_PIN_HOUR_2);
    OLED_MINUTE1.init(spi_handle,(gpio_num_t)OLED_DC_PIN,(gpio_num_t)OLED_CS_PIN_MINUTE_1);
    OLED_MINUTE2.init(spi_handle,(gpio_num_t)OLED_DC_PIN,(gpio_num_t)OLED_CS_PIN_MINUTE_2);
    OLED_SECOND1.init(spi_handle,(gpio_num_t)OLED_DC_PIN,(gpio_num_t)OLED_CS_PIN_SECOND_1);
    OLED_SECOND2.init(spi_handle,(gpio_num_t)OLED_DC_PIN,(gpio_num_t)OLED_CS_PIN_SECOND_2);

    /*INIT SPIFFS*/
    init_spiffs();
    //const char *video_file_path = "/spiffs/buffer2.bin";

    ESP_LOGI(TAG, "OLED Initialization complete.");

    // ---------------------------------------------------------------------
    // PART 2: Video Playback Execution
    // ---------------------------------------------------------------------

    OLED_HOUR1.setBrightness(20);
    OLED_HOUR2.setBrightness(20);
    OLED_MINUTE1.setBrightness(20);
    OLED_MINUTE2.setBrightness(20);
    OLED_SECOND1.setBrightness(20);
    OLED_SECOND2.setBrightness(20);

    // Play the video stream without loading the whole file into RAM
    spi_mutex = xSemaphoreCreateMutex();

    xTaskCreate(oled_display_task, "disp1", 4096, &OLED_HOUR1, 5, &display_task_handles[0]);
    xTaskCreate(oled_display_task, "disp2", 4096, &OLED_HOUR2, 5, &display_task_handles[1]);
    xTaskCreate(oled_display_task, "disp3", 4096, &OLED_MINUTE1, 5, &display_task_handles[2]);
    xTaskCreate(oled_display_task, "disp4", 4096, &OLED_MINUTE2, 5, &display_task_handles[3]);
    xTaskCreate(oled_display_task, "disp5", 4096, &OLED_SECOND1, 5, &display_task_handles[4]);
    xTaskCreate(oled_display_task, "disp6", 4096, &OLED_SECOND2, 5, &display_task_handles[5]);
    // ...

    xTaskCreate(load_theme, "theme", 8192, NULL, 6, NULL);

    
}