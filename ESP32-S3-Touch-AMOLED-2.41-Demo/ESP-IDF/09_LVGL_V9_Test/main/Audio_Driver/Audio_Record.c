#include "Audio_Record.h"

#include "INMP441.h"
#include "PCM5101.h"

#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "Audio_Record";

#define BOOT_BUTTON_PIN         GPIO_NUM_0
#define MIN_RECORD_SAMPLES      320

static int16_t *s_record_buf = NULL;
static size_t s_record_capacity = 0;
static size_t s_record_count = 0;
static volatile record_status_t s_status = {
    .state = RECORD_STATE_IDLE,
    .duration_ms = 0,
    .level = 0,
    .sample_count = 0,
    .buffer_full = false,
    .mic_ok = false,
};

static bool boot_pressed(void)
{
    return gpio_get_level(BOOT_BUTTON_PIN) == 0;
}

static void boot_button_init(void)
{
    gpio_config_t cfg = {
        .pin_bit_mask = 1ULL << BOOT_BUTTON_PIN,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&cfg);
}

static void record_task(void *arg)
{
    int16_t chunk[512];

    while (1) {
        bool pressed = boot_pressed();

        switch (s_status.state) {
        case RECORD_STATE_IDLE:
            if (pressed) {
                if (!INMP441_IsReady()) {
                    ESP_LOGE(TAG, "Microphone not ready");
                    break;
                }
                INMP441_Flush();
                s_record_count = 0;
                s_status.duration_ms = 0;
                s_status.level = 0;
                s_status.buffer_full = false;
                s_status.state = RECORD_STATE_RECORDING;
                ESP_LOGI(TAG, "Recording started");
            }
            break;

        case RECORD_STATE_RECORDING: {
            if (!pressed) {
                if (s_record_count < MIN_RECORD_SAMPLES) {
                    ESP_LOGW(TAG, "Too short (%u samples)", (unsigned)s_record_count);
                    s_status.state = RECORD_STATE_IDLE;
                    s_status.level = 0;
                    break;
                }
                if (s_status.level < 2) {
                    ESP_LOGW(TAG, "No audio detected, check wiring");
                }
                s_status.sample_count = s_record_count;
                s_status.state = RECORD_STATE_PLAYING;
                ESP_LOGI(TAG, "Stopped, samples=%u peak=%u",
                         (unsigned)s_record_count, (unsigned)s_status.level);
                break;
            }

            if (s_record_count >= s_record_capacity) {
                s_status.buffer_full = true;
                s_status.sample_count = s_record_count;
                s_status.state = RECORD_STATE_PLAYING;
                break;
            }

            size_t space = s_record_capacity - s_record_count;
            size_t to_read = space > (sizeof(chunk) / sizeof(chunk[0]))
                                 ? (sizeof(chunk) / sizeof(chunk[0]))
                                 : space;
            size_t got = 0;
            if (INMP441_Read(chunk, to_read, &got, 200) == ESP_OK && got > 0) {
                for (size_t i = 0; i < got; i++) {
                    s_record_buf[s_record_count + i] = chunk[i];
                }
                s_record_count += got;
                s_status.duration_ms = (uint32_t)((s_record_count * 1000ULL) / INMP441_GetSampleRate());
                uint16_t chunk_level = INMP441_PeakLevel(chunk, got);
                if (chunk_level > s_status.level) {
                    s_status.level = chunk_level;
                }
            }
            break;
        }

        case RECORD_STATE_PLAYING:
            if (s_record_count > 0) {
                ESP_LOGI(TAG, "Playback %u samples", (unsigned)s_record_count);
                Audio_PlayPCM(s_record_buf, s_record_count, INMP441_GetSampleRate());
            } else {
                ESP_LOGW(TAG, "Nothing recorded");
            }
            s_status.duration_ms = 0;
            s_status.level = 0;
            s_status.state = RECORD_STATE_IDLE;
            break;

        default:
            s_status.state = RECORD_STATE_IDLE;
            break;
        }

        vTaskDelay(pdMS_TO_TICKS(5));
    }
}

void Audio_Record_Init(void)
{
    s_record_capacity = INMP441_GetSampleRate() * MIC_RECORD_MAX_SEC;
    size_t buf_bytes = s_record_capacity * sizeof(int16_t);
    s_record_buf = heap_caps_malloc(buf_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_record_buf) {
        s_record_buf = heap_caps_malloc(buf_bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    if (!s_record_buf) {
        ESP_LOGE(TAG, "Failed to allocate %u bytes", (unsigned)buf_bytes);
        return;
    }

    boot_button_init();

    if (INMP441_Init() != ESP_OK) {
        ESP_LOGE(TAG, "INMP441 init failed, check SCK on GPIO18");
        return;
    }

    uint32_t raw_peak = 0;
    s_status.mic_ok = INMP441_SelfTest(&raw_peak);
    if (!s_status.mic_ok) {
        ESP_LOGW(TAG, "Mic self-test low signal (peak=%u), check SCK/WS/SD", (unsigned)raw_peak);
    }

    xTaskCreatePinnedToCore(record_task, "record_task", 8192, NULL, 5, NULL, 1);
    ESP_LOGI(TAG, "Hold BOOT to record, release to play (max %ds)", MIC_RECORD_MAX_SEC);
}

void Audio_Record_GetStatus(record_status_t *status)
{
    if (status) {
        *status = s_status;
    }
}
