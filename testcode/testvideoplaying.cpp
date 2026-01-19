/*test area*/
// --- NEW STREAMING PLAYBACK FUNCTION ---

// bool decompressRLE(FILE &f, uint8_t *buf, size_t len) {
//     size_t pos = 0;
//     while(pos < len) {
//         int count = fgetc(&f);
//         int value = fgetc(&f);
//         if(count < 0 || value < 0) return false; // EOF
//         for(int i=0;i<count && pos<len;i++) {
//             buf[pos++] = (uint8_t)value;
//         }
//     }
//     return true;
// }

// TaskHandle_t display_task_handles[6];
// static uint8_t shared_frame[1024];
// static SemaphoreHandle_t frame_mutex;
// static SemaphoreHandle_t spi_mutex;

// void video_decode_task(void *arg) {
//     FILE *f = fopen("/spiffs/main_digits.bin", "rb");
//     uint8_t tmp[1024];

//     while (1) {
//         TickType_t xLastWakeTime = xTaskGetTickCount();
//         if (!decompressRLE(*f, tmp, 1024)) {
//             fseek(f, 0, SEEK_SET);
//             decompressRLE(*f, tmp, 1024);
//         }

//         xSemaphoreTake(frame_mutex, portMAX_DELAY);
//         memcpy(shared_frame, tmp, 1024);
//         xSemaphoreGive(frame_mutex);

//         /* Notify tất cả display tasks */
//         for (int i = 0; i < 6; i++) {
//             if (display_task_handles[i]) {
//                 xTaskNotifyGive(display_task_handles[i]);
//             }
//         }
//         vTaskDelayUntil(&xLastWakeTime, pdMS_TO_TICKS(FRAME_PERIOD_MS));
//     }
// }

// void oled_display_task(void *arg) {
//     SSD1306 *oled = (SSD1306 *)arg;

//     while (1) {
//         /* ⏸ Chờ frame mới */
//         ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

//         xSemaphoreTake(frame_mutex, portMAX_DELAY);
//         memcpy(oled->buffer(), shared_frame, 1024);
//         xSemaphoreGive(frame_mutex);

//         xSemaphoreTake(spi_mutex, portMAX_DELAY);
//         oled->display();
//         xSemaphoreGive(spi_mutex);
//     }
// }

/*end test area*/