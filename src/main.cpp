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
#define COMPOSITOR_IDLE_TIMEOUT_TICKS 50
#define MAX_SCREENS 6
#define MAX_LAYERS 6

// Global instance of the driver
#define OLED_HOUR_1 0
#define OLED_HOUR_2 1
#define OLED_MINUTE_1 2
#define OLED_MINUTE_2 3
#define OLED_SECOND_1 4
#define OLED_SECOND_2 5

#define BLEND_MODE_BLEND 0
#define BLEND_MODE_OVERWRITE 1
#define BLEND_MODE_INVERT 2

#define BUFFER_TYPE_FULL 1
#define BUFFER_TYPE_AREA 2

// Global instance of the driver
SSD1306 OLED_SCREENS[MAX_SCREENS];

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


typedef struct {
    uint8_t buf[2][1024];
    uint8_t *front;
    uint8_t *back;
    portMUX_TYPE mux;

    void swapBuffer()
    {
        taskENTER_CRITICAL(&mux);
        uint8_t *tmp = front;
        front = back;
        back  = tmp;
        taskEXIT_CRITICAL(&mux);
    }
}dbuf_t;

typedef struct {
    dbuf_t *buffer;
    uint8_t bufferType;
    uint8_t pageStart;
    uint8_t pageEnd;
    uint8_t xStart;
    uint8_t xEnd;
    uint16_t size;
}render_buffer;

typedef struct {
    bool visible;
    uint8_t blendMode;
    render_buffer framebuffer;   // buffer render app cho screen này
} app_slot_t;

typedef struct {
    app_slot_t apps[MAX_LAYERS];
} screen_state_t;

dbuf_t main_clock_render_buffers[MAX_SCREENS];
uint8_t back_buffer[MAX_SCREENS][1024];
TaskHandle_t compositor_task_handle[6];
TaskHandle_t spi_dma_task_handle;
static screen_state_t blend_pool[MAX_SCREENS];

bool app_register_display(int screen, uint8_t z_index, uint8_t blend_mode, render_buffer fb)
{
    if (z_index < 0 || z_index >= MAX_LAYERS)
        return false;
    screen_state_t *pool = &blend_pool[screen];
    if (pool->apps[z_index].visible)
        return false;

    pool->apps[z_index].framebuffer = fb;
    pool->apps[z_index].blendMode = blend_mode;
    pool->apps[z_index].visible = true;
    return true;
}
bool app_deregister_display(int screen, uint8_t z_index)
{
    if (z_index >= MAX_LAYERS)
        return false;
    screen_state_t *pool = &blend_pool[screen];
    if (pool->apps[z_index].visible)
        return false;

    pool->apps[z_index].visible = false;
    return true;
}


void clock_digit_anim_render_task(void *arg) {
    int myScreen = *(int *)arg;
    render_buffer buf;
    buf.buffer = &main_clock_render_buffers[myScreen];
    buf.bufferType = BUFFER_TYPE_FULL;
    app_register_display(myScreen,0,BLEND_MODE_OVERWRITE,buf);
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    int preDigit = -1;
    int currentDigit;
    TickType_t xLastDigitTime = xTaskGetTickCount();
    while (1) {
        
        currentDigit = esp_random() % 10;

        if(preDigit != -1)
        {
            TickType_t xLastFrameTime = xTaskGetTickCount();
            for (int i = 0; i < TOTAL_FRAMES; i++)
            {
                
                float t = (float)i / (TOTAL_FRAMES - 1);

                //xSemaphoreTake(frame_mutex, portMAX_DELAY);
                render_slide_frame(shared_main_digits_frame[preDigit], shared_main_digits_frame[currentDigit], main_clock_render_buffers[myScreen].back, t);
                //xSemaphoreGive(frame_mutex);
                main_clock_render_buffers[myScreen].swapBuffer();
                xTaskNotify(compositor_task_handle[myScreen], 1, eNoAction);
                vTaskDelayUntil(&xLastFrameTime, pdMS_TO_TICKS(FRAME_PERIOD_MS));
            }
        }
        else
        {
            //xSemaphoreTake(frame_mutex, portMAX_DELAY);
            memcpy(main_clock_render_buffers[myScreen].back, shared_main_digits_frame[currentDigit], 1024);
            //xSemaphoreGive(frame_mutex);
            main_clock_render_buffers[myScreen].swapBuffer();
            xTaskNotify(compositor_task_handle[myScreen], 1, eNoAction);
        }
        preDigit = currentDigit;
        vTaskDelayUntil(&xLastDigitTime, pdMS_TO_TICKS(1000));
    }
    vTaskDelete(NULL);
}

void blend_buffer(int screen)
{
    int layer = 0;
    app_slot_t *apps = blend_pool[screen].apps;

    //blend other layers
    while(layer < MAX_LAYERS)
    {
        while (layer < MAX_LAYERS && apps[layer].visible == false){
            layer++;
        }
        if (apps[layer].framebuffer.bufferType == BUFFER_TYPE_FULL)
        {
            
            if(apps[layer].blendMode == BLEND_MODE_OVERWRITE)
            {
                memcpy(back_buffer[screen],apps[layer].framebuffer.buffer->front, 1024);
            }
            else if (apps[layer].blendMode == BLEND_MODE_BLEND)
            {
                uint32_t *d = (uint32_t *)back_buffer[screen];
                uint32_t *s = (uint32_t *)apps[layer].framebuffer.buffer->front;

                for (int i = 0; i < 1024/4; i++)
                    d[i] |= s[i];
            }
            else //mode invert
            {
                uint32_t *d = (uint32_t *)back_buffer[screen];
                uint32_t *s = (uint32_t *)apps[layer].framebuffer.buffer->front;

                for (int i = 0; i < 1024/4; i++)
                    d[i] ^= s[i];
            }
        }
        else  //BUFFER AREA
        {
            uint8_t *dst = back_buffer[screen];

            int w = apps[layer].framebuffer.xEnd - apps[layer].framebuffer.xStart;

            for (int p = apps[layer].framebuffer.pageStart; p < apps[layer].framebuffer.pageEnd; p++) {
                uint8_t *d = dst + p * 128 + apps[layer].framebuffer.xStart;
                const uint8_t *s = apps[layer].framebuffer.buffer->front + (p - apps[layer].framebuffer.pageStart) * w;
                if(apps[layer].blendMode == BLEND_MODE_OVERWRITE)
                {
                    memcpy(d,s, w);
                }
                else if (apps[layer].blendMode == BLEND_MODE_BLEND)
                {
                    for (int i = 0; i < w; i++) {
                        d[i] |= s[i];
                    }
                }
                else //mode invert
                {
                    for (int i = 0; i < w; i++) {
                        d[i] ^= s[i];
                    }
                }
                
            }

        }
        
        layer++; 
    }
    //main_clock_render_buffers
}

void compositor_main_task(void *arg)
{
    int myScreen = *(int *)arg;
    
    TickType_t last_activity = 0;
    TickType_t last_wake     = 0;
    bool running = false;
    while(1)
    {
        uint32_t notify;
        BaseType_t got_notify;

        if (!running) {
            // IDLE: ngủ cho tới khi có notify
            xTaskNotifyWait(0, UINT32_MAX, &notify, portMAX_DELAY);
            running = true;
            last_activity = xTaskGetTickCount();
            last_wake = last_activity;
        }
        // RUNNING
        got_notify = xTaskNotifyWait(
            0,
            UINT32_MAX,
            &notify,
            0   // không block
        );

        if (got_notify) {
            last_activity = xTaskGetTickCount();
        }

        // blend đúng 120fps
        blend_buffer(myScreen);

        xTaskNotify(spi_dma_task_handle, (1 << myScreen), eSetBits);

        vTaskDelayUntil(&last_wake, FRAME_PERIOD_MS);

        // kiểm tra idle
        if ((xTaskGetTickCount() - last_activity) > COMPOSITOR_IDLE_TIMEOUT_TICKS) {
            running = false;
        }
 
    }
    vTaskDelete(NULL); 
}

void spi_send_dma_task(void *arg)
{
    int targetScreen = 0;
    uint32_t notify_bits;
    uint32_t pending_mask = 0;
    while (1)
    {
        xTaskNotifyWait(0, 0xFFFFFFFF, &notify_bits, portMAX_DELAY);

        pending_mask |= notify_bits;

        while (pending_mask != 0)
        {
            if (pending_mask & (1 << targetScreen))
            {
                pending_mask &= ~(1 << targetScreen); // clear the bits
                memcpy(OLED_SCREENS[targetScreen].buffer(), back_buffer[targetScreen],1024);

                OLED_SCREENS[targetScreen].display();
            }
            targetScreen = (targetScreen + 1) % MAX_SCREENS;
        }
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
        .clock_speed_hz = 40000000, // 10 MHz clock speed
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
    OLED_SCREENS[OLED_HOUR_1].init(spi_handle,(gpio_num_t)OLED_DC_PIN,(gpio_num_t)OLED_CS_PIN_HOUR_1);
    OLED_SCREENS[OLED_HOUR_2].init(spi_handle,(gpio_num_t)OLED_DC_PIN,(gpio_num_t)OLED_CS_PIN_HOUR_2);
    OLED_SCREENS[OLED_MINUTE_1].init(spi_handle,(gpio_num_t)OLED_DC_PIN,(gpio_num_t)OLED_CS_PIN_MINUTE_1);
    OLED_SCREENS[OLED_MINUTE_2].init(spi_handle,(gpio_num_t)OLED_DC_PIN,(gpio_num_t)OLED_CS_PIN_MINUTE_2);
    OLED_SCREENS[OLED_SECOND_1].init(spi_handle,(gpio_num_t)OLED_DC_PIN,(gpio_num_t)OLED_CS_PIN_SECOND_1);
    OLED_SCREENS[OLED_SECOND_2].init(spi_handle,(gpio_num_t)OLED_DC_PIN,(gpio_num_t)OLED_CS_PIN_SECOND_2);

    /*INIT SPIFFS*/
    init_spiffs();
    //const char *video_file_path = "/spiffs/buffer2.bin";

    ESP_LOGI(TAG, "OLED Initialization complete.");

    // ---------------------------------------------------------------------
    // PART 2: Video Playback Execution
    // ---------------------------------------------------------------------

    OLED_SCREENS[OLED_HOUR_1].setBrightness(0);
    OLED_SCREENS[OLED_HOUR_2].setBrightness(0);
    OLED_SCREENS[OLED_MINUTE_1].setBrightness(0);
    OLED_SCREENS[OLED_MINUTE_2].setBrightness(0);
    OLED_SCREENS[OLED_SECOND_1].setBrightness(0);
    OLED_SCREENS[OLED_SECOND_2].setBrightness(0);

    // Play the video stream without loading the whole file into RAM
    spi_mutex = xSemaphoreCreateMutex();

    static int screen_ids[6] = {
        OLED_HOUR_1,
        OLED_HOUR_2,
        OLED_MINUTE_1,
        OLED_MINUTE_2,
        OLED_SECOND_1,
        OLED_SECOND_2
    };

    for (int i = 0; i < MAX_SCREENS; i++) {
        main_clock_render_buffers[i].front = main_clock_render_buffers[i].buf[0];
        main_clock_render_buffers[i].back  = main_clock_render_buffers[i].buf[1];
        main_clock_render_buffers[i].mux   = portMUX_INITIALIZER_UNLOCKED;
    }

    xTaskCreate(spi_send_dma_task, "spisenddma1", 4096, NULL, 6, &spi_dma_task_handle);

    xTaskCreate(compositor_main_task, "compositor1", 4096, &screen_ids[OLED_HOUR_1], 5, &compositor_task_handle[0]);
    xTaskCreate(compositor_main_task, "compositor2", 4096, &screen_ids[OLED_HOUR_2], 5, &compositor_task_handle[1]);
    xTaskCreate(compositor_main_task, "compositor3", 4096, &screen_ids[OLED_MINUTE_1], 5, &compositor_task_handle[2]);
    xTaskCreate(compositor_main_task, "compositor4", 4096, &screen_ids[OLED_MINUTE_2], 5, &compositor_task_handle[3]);
    xTaskCreate(compositor_main_task, "compositor5", 4096, &screen_ids[OLED_SECOND_1], 5, &compositor_task_handle[4]);
    xTaskCreate(compositor_main_task, "compositor6", 4096, &screen_ids[OLED_SECOND_2], 5, &compositor_task_handle[5]);

    xTaskCreate(clock_digit_anim_render_task, "disp1", 4096, &screen_ids[OLED_HOUR_1], 4, &display_task_handles[0]);
    xTaskCreate(clock_digit_anim_render_task, "disp2", 4096, &screen_ids[OLED_HOUR_2], 4, &display_task_handles[1]);
    xTaskCreate(clock_digit_anim_render_task, "disp3", 4096, &screen_ids[OLED_MINUTE_1], 4, &display_task_handles[2]);
    xTaskCreate(clock_digit_anim_render_task, "disp4", 4096, &screen_ids[OLED_MINUTE_2], 4, &display_task_handles[3]);
    xTaskCreate(clock_digit_anim_render_task, "disp5", 4096, &screen_ids[OLED_SECOND_1], 4, &display_task_handles[4]);
    xTaskCreate(clock_digit_anim_render_task, "disp6", 4096, &screen_ids[OLED_SECOND_2], 4, &display_task_handles[5]);
    // ...

    xTaskCreate(load_theme, "theme", 8192, NULL, 3, NULL);

    
}