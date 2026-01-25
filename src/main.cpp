#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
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
#include "driver/i2c.h"

#include "ssd1306_spi.h"
#include "ssd1306_64x32_i2c.h"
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

//I2C channel 1
#define I2C_1_PORT        I2C_NUM_0
#define I2C_1_SDA         GPIO_NUM_14
#define I2C_1_SCL         GPIO_NUM_13
#define I2C_1_FREQ        400000

//I2C channel 1
#define I2C_2_PORT        I2C_NUM_1
#define I2C_2_SDA         GPIO_NUM_8
#define I2C_2_SCL         GPIO_NUM_10
#define I2C_2_FREQ        400000


// --- DISPLAY CONSTANTS ---
#define TARGET_FPS      120
#define FLIP_TIME   0.5f
#define FRAME_PERIOD_MS (1000 / TARGET_FPS) // Approx. 16 milliseconds for 60 FPS
#define TOTAL_FRAMES ((int)(TARGET_FPS * FLIP_TIME))
#define COMPOSITOR_IDLE_TIMEOUT_TICKS 50
#define MAX_SCREENS 6
#define MAX_LAYERS 6

//DS3231 RTC MODULE
#define DS3231_ADDR     0x68
#define SQW_PIN         GPIO_NUM_1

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

static TaskHandle_t clock_main_task_handle;
TaskHandle_t display_task_handles[6];
TaskHandle_t snow_task_handles[6];
static uint8_t shared_main_digits_frame[10][1024];
static SemaphoreHandle_t spi_mutex;
static QueueHandle_t sqw_evt_queue;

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
    if (z_index >= MAX_LAYERS)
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

/*TEST ONLY*/
#define SNOW_COUNT 48
typedef struct {
    int fall;    // vị trí rơi (0..127)
    int side;    // ngang (0..63)
    int speed;   // tốc độ rơi
} snow_t;

dbuf_t snow_render_buffers[MAX_SCREENS];

static inline void set_pixel_rot90(uint8_t *buf, int fall, int side)
{
    if (fall < 0 || fall >= 128 || side < 0 || side >= 64) return;

    int x = 127 - fall;   // đảo hướng rơi
    int y = 63 - side;

    int page = y >> 3;
    buf[page * 128 + x] |= (1 << (y & 7));
}

void snow_render_task(void *arg)
{
    int myScreen = *(int *)arg;
    dbuf_t *db = &snow_render_buffers[myScreen];

    render_buffer rb = {
        .buffer = db,
        .bufferType = BUFFER_TYPE_FULL
    };

    app_register_display(myScreen, 3, BLEND_MODE_INVERT, rb);

    snow_t snow[SNOW_COUNT];
    for (int i = 0; i < SNOW_COUNT; i++) {
        snow[i].fall  = esp_random() % 128;
        snow[i].side  = esp_random() % 64;
        snow[i].speed = 1 + (esp_random() % 3);
    }

    TickType_t last = xTaskGetTickCount();

    while (1) {
        memset(db->back, 0, 1024);

        for (int i = 0; i < SNOW_COUNT; i++) {
            snow[i].fall += snow[i].speed;

            if (snow[i].fall >= 128) {
                snow[i].fall = 0;
                snow[i].side = esp_random() % 64;
                snow[i].speed = 1 + (esp_random() % 3);
            }

            set_pixel_rot90(db->back, snow[i].fall, snow[i].side);
        }

        db->swapBuffer();
        xTaskNotify(compositor_task_handle[myScreen], 1, eNoAction);

        vTaskDelayUntil(&last, pdMS_TO_TICKS(FRAME_PERIOD_MS)); // ~60 FPS
    }
    vTaskDelete(NULL);
}


/*TEST ONLY*/

void clock_digit_anim_render_task(void *arg) {
    int myScreen = *(int *)arg;
    render_buffer buf;
    buf.buffer = &main_clock_render_buffers[myScreen];
    buf.bufferType = BUFFER_TYPE_FULL;
    app_register_display(myScreen,0,BLEND_MODE_OVERWRITE,buf);
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    uint32_t  preDigit = -1;
    uint32_t  currentDigit;
    while (1) {
        
        if (xTaskNotifyWait(0, UINT32_MAX, &currentDigit, portMAX_DELAY)) {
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
        }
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
        if (layer == MAX_LAYERS)
            return;
        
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

// ---------------------------------------------------------------------
//DS3231 REGION
//This is functions for DS3231 and Clock main app
// ---------------------------------------------------------------------

static uint8_t bcd2dec(uint8_t v) {
    return (v >> 4) * 10 + (v & 0x0F);
}


static void ds3231_read_time(uint8_t *h, uint8_t *m, uint8_t *s)
{
    uint8_t reg = 0x00;
    uint8_t data[3];

    i2c_master_write_read_device(
        I2C_1_PORT,
        DS3231_ADDR,
        &reg, 1,
        data, 3,
        pdMS_TO_TICKS(50)
    );

    *s = bcd2dec(data[0] & 0x7F);
    *m = bcd2dec(data[1]);
    *h = bcd2dec(data[2] & 0x3F);
}

static void add_one_second(uint8_t *h, uint8_t *m, uint8_t *s)
{
    (*s)++;
    if (*s < 60) return;

    *s = 0;
    (*m)++;
    if (*m < 60) return;

    *m = 0;
    (*h)++;
    if (*h < 24) return;

    *h = 0;
}

static void ds3231_enable_sqw_1hz(void)
{
    uint8_t data[2];
    data[0] = 0x0E;   // Control register
    data[1] = 0x00;   // SQW enabled, 1Hz

    i2c_master_write_to_device(
        I2C_1_PORT,
        DS3231_ADDR,
        data,
        2,
        pdMS_TO_TICKS(50)
    );
}

static void IRAM_ATTR sqw_isr(void *arg)
{
    BaseType_t hp_task_woken = pdFALSE;

    xTaskNotifyFromISR(
        clock_main_task_handle,
        0,                          // giá trị không quan trọng
        eNoAction,
        &hp_task_woken
    );

    if (hp_task_woken) {
        portYIELD_FROM_ISR();
    }
}

static void clock_main_task(void *arg)
{
    uint32_t notify;
    uint8_t h, m, s;
    uint8_t currentTime[6];
    memset(currentTime, 0xFF, sizeof(currentTime));
    while (1) {
        xTaskNotifyWait(
            0,
            UINT32_MAX,
            &notify,
            portMAX_DELAY
        );
        
        // Đang ở ~500ms sau sườn lên → sắp sang giây mới
        ds3231_read_time(&h, &m, &s);
        add_one_second(&h, &m, &s);
        ESP_LOGE(TAG, "time: %d:%d:%d",h,m,s);

        uint8_t nextTime[6] = {
            (uint8_t)(h / 10), (uint8_t)(h % 10),
            (uint8_t)(m / 10), (uint8_t)(m % 10),
            (uint8_t)(s / 10), (uint8_t)(s % 10)
        };

        for (int i = 0; i < 6; i++) {
            if (currentTime[i] != nextTime[i])
            {
                xTaskNotify(
                    display_task_handles[i],
                    nextTime[i],
                    eSetValueWithOverwrite
                );
            }
        }
        memcpy(currentTime,nextTime,6);
    }
}

// ---------------------------------------------------------------------
//This is for small screen to display dots
// ---------------------------------------------------------------------
#define W 64
#define H 32
#define PAGE_HEIGHT 8
#define PAGES (H / PAGE_HEIGHT)
static inline void set_pixel(uint8_t *buf, int x, int y)
{
    if (x < 0 || x >= W || y < 0 || y >= H) return;
    int page = y >> 3;
    int bit  = y & 7;
    buf[page * W + x] |= (1 << bit);
}

void make_colon_16px_rot90(uint8_t buf[256])
{
    memset(buf, 0, 256);

    const int r = 8;              // bán kính 8px → đường kính 16px
    const int cy = H / 2;         // giữa theo chiều dọc
    const int cx1 = 20;           // tâm chấm trái
    const int cx2 = 44;           // tâm chấm phải

    for (int dy = -r; dy <= r; dy++) {
        for (int dx = -r; dx <= r; dx++) {
            if (dx*dx + dy*dy <= r*r) {
                set_pixel(buf, cx1 + dx, cy + dy);
                set_pixel(buf, cx2 + dx, cy + dy);
            }
        }
    }
}
static void colon_display_task()
{
    ssd1306_t oled_dot_left = {
        .i2c_port = I2C_NUM_0,
        .i2c_addr = 0x3C
    };

    ssd1306_t oled_dot_right = {
        .i2c_port = I2C_NUM_1,
        .i2c_addr = 0x3C
    };

    ssd1306_init(&oled_dot_left);
    ssd1306_init(&oled_dot_right);

    oledI2CsetBrightness(&oled_dot_left,  10);
    oledI2CsetBrightness(&oled_dot_right, 10);

    uint8_t buf[256];
    make_colon_16px_rot90(buf);
    //memset(buf,0xFF,256);

    ssd1306_send_frame(&oled_dot_left, buf);
    ssd1306_send_frame(&oled_dot_right, buf);
}




// ---------------------------------------------------------------------
//Main region
// ---------------------------------------------------------------------
extern "C" void app_main(void) {
    // ---------------------------------------------------------------------
    // PART 1: Hardware Setup
    // ---------------------------------------------------------------------
    
    vTaskDelay(pdMS_TO_TICKS(200)); //for debug only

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

    /* I2C BUS INIT*/
    // channel 1
    i2c_config_t i2c_1_cfg;
    memset(&i2c_1_cfg, 0, sizeof(i2c_1_cfg));

    i2c_1_cfg.mode = I2C_MODE_MASTER;
    i2c_1_cfg.sda_io_num = I2C_1_SDA;
    i2c_1_cfg.scl_io_num = I2C_1_SCL;
    i2c_1_cfg.sda_pullup_en = GPIO_PULLUP_ENABLE;
    i2c_1_cfg.scl_pullup_en = GPIO_PULLUP_ENABLE;
    i2c_1_cfg.master.clk_speed = I2C_1_FREQ;

    i2c_param_config(I2C_1_PORT, &i2c_1_cfg);
    i2c_driver_install(I2C_1_PORT, I2C_MODE_MASTER, 0, 0, 0);

    //channel 2
    i2c_config_t i2c_2_cfg;
    memset(&i2c_2_cfg, 0, sizeof(i2c_2_cfg));

    i2c_2_cfg.mode = I2C_MODE_MASTER;
    i2c_2_cfg.sda_io_num = I2C_2_SDA;
    i2c_2_cfg.scl_io_num = I2C_2_SCL;
    i2c_2_cfg.sda_pullup_en = GPIO_PULLUP_ENABLE;
    i2c_2_cfg.scl_pullup_en = GPIO_PULLUP_ENABLE;
    i2c_2_cfg.master.clk_speed = I2C_2_FREQ;

    i2c_param_config(I2C_2_PORT, &i2c_2_cfg);
    i2c_driver_install(I2C_2_PORT, I2C_MODE_MASTER, 0, 0, 0);

    //SQW GPIO
    gpio_config_t io_cfg = {
        .pin_bit_mask = 1ULL << SQW_PIN,
        .mode = GPIO_MODE_INPUT,
        .intr_type = GPIO_INTR_POSEDGE
    };
    gpio_config(&io_cfg);

    sqw_evt_queue = xQueueCreate(4, sizeof(uint32_t));

    gpio_install_isr_service(0);
    gpio_isr_handler_add(SQW_PIN, sqw_isr, NULL);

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
    vTaskDelay(pdMS_TO_TICKS(5));
    OLED_SCREENS[OLED_HOUR_2].init(spi_handle,(gpio_num_t)OLED_DC_PIN,(gpio_num_t)OLED_CS_PIN_HOUR_2);
    vTaskDelay(pdMS_TO_TICKS(5));
    OLED_SCREENS[OLED_MINUTE_1].init(spi_handle,(gpio_num_t)OLED_DC_PIN,(gpio_num_t)OLED_CS_PIN_MINUTE_1);
    vTaskDelay(pdMS_TO_TICKS(5));
    OLED_SCREENS[OLED_MINUTE_2].init(spi_handle,(gpio_num_t)OLED_DC_PIN,(gpio_num_t)OLED_CS_PIN_MINUTE_2);
    vTaskDelay(pdMS_TO_TICKS(5));
    OLED_SCREENS[OLED_SECOND_1].init(spi_handle,(gpio_num_t)OLED_DC_PIN,(gpio_num_t)OLED_CS_PIN_SECOND_1);
    vTaskDelay(pdMS_TO_TICKS(5));
    OLED_SCREENS[OLED_SECOND_2].init(spi_handle,(gpio_num_t)OLED_DC_PIN,(gpio_num_t)OLED_CS_PIN_SECOND_2);
    vTaskDelay(pdMS_TO_TICKS(5));
    /*INIT SPIFFS*/
    init_spiffs();
    //const char *video_file_path = "/spiffs/buffer2.bin";
    
    colon_display_task();

    OLED_SCREENS[OLED_HOUR_1].setBrightness(10);
    OLED_SCREENS[OLED_HOUR_2].setBrightness(10);
    OLED_SCREENS[OLED_MINUTE_1].setBrightness(10);
    OLED_SCREENS[OLED_MINUTE_2].setBrightness(10);
    OLED_SCREENS[OLED_SECOND_1].setBrightness(10);
    OLED_SCREENS[OLED_SECOND_2].setBrightness(10);

    ds3231_enable_sqw_1hz();

    ESP_LOGI(TAG, "Initialization complete.");

    // ---------------------------------------------------------------------
    // PART 2: Tasks start
    // ---------------------------------------------------------------------

    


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
    for (int i = 0; i < MAX_SCREENS; i++) {
        snow_render_buffers[i].front = snow_render_buffers[i].buf[0];
        snow_render_buffers[i].back  = snow_render_buffers[i].buf[1];
        snow_render_buffers[i].mux   = portMUX_INITIALIZER_UNLOCKED;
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

    xTaskCreate(snow_render_task, "snow1", 4096, &screen_ids[OLED_HOUR_1], 4, &snow_task_handles[0]);
    xTaskCreate(snow_render_task, "snow2", 4096, &screen_ids[OLED_HOUR_2], 4, &snow_task_handles[1]);
    xTaskCreate(snow_render_task, "snow3", 4096, &screen_ids[OLED_MINUTE_1], 4, &snow_task_handles[2]);
    xTaskCreate(snow_render_task, "snow4", 4096, &screen_ids[OLED_MINUTE_2], 4, &snow_task_handles[3]);
    xTaskCreate(snow_render_task, "snow5", 4096, &screen_ids[OLED_SECOND_1], 4, &snow_task_handles[4]);
    xTaskCreate(snow_render_task, "snow6", 4096, &screen_ids[OLED_SECOND_2], 4, &snow_task_handles[5]);
    // ...

    xTaskCreate(load_theme, "theme", 8192, NULL, 3, NULL);
    xTaskCreate(clock_main_task, "clock_main_task", 4096, NULL, 10, &clock_main_task_handle);
    
}