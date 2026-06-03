#include "Voice_Chat.h"

#include "Chat_Client.h"
#include "INMP441.h"
#include "PCM5101.h"
#include "Wireless.h"
#include "wifi_config.h"

#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include <string.h>

static const char *TAG = "Voice_Chat";

#define BOOT_BUTTON_PIN         GPIO_NUM_0
#define MIN_VOICE_SAMPLES       3200
#define VOICE_MAX_SEC           5
#define BOOT_RELEASE_DEBOUNCE   10
#define VOICE_POLL_MS           5
#define VOICE_UPLOAD_TIMEOUT_MS 130000
#define VOICE_UPLOAD_STACK      5120
#define VOICE_RECORD_STACK      5120

static StackType_t *s_upload_stack;
static StackType_t *s_record_stack;
static StaticTask_t s_upload_tcb;
static StaticTask_t s_record_tcb;

static int16_t *s_voice_buf = NULL;
static size_t s_voice_capacity = 0;
static size_t s_voice_count = 0;
static volatile voice_chat_status_t s_status = {
    .state = VOICE_CHAT_IDLE,
    .level = 0,
    .duration_ms = 0,
    .mic_ok = false,
};

static QueueHandle_t s_upload_queue;
static SemaphoreHandle_t s_asr_sem;
static SemaphoreHandle_t s_result_sem;
static chat_response_t s_last_response;
static char s_last_asr[CHAT_MSG_MAX_LEN];
static uint32_t s_upload_started_ms = 0;

static void drain_voice_events(void)
{
    if (s_asr_sem) {
        while (xSemaphoreTake(s_asr_sem, 0) == pdTRUE) {
        }
    }
    if (s_result_sem) {
        while (xSemaphoreTake(s_result_sem, 0) == pdTRUE) {
        }
    }
}

static void signal_asr(const char *asr_text)
{
    Chat_TextCopyUtf8(s_last_asr, asr_text ? asr_text : "", sizeof(s_last_asr));
    xSemaphoreGive(s_asr_sem);
}

static void play_reply_tts(const char *reply)
{
    if (!reply || reply[0] == '\0') {
        return;
    }

#if !VOICE_TTS_ENABLE
    ESP_LOGI(TAG, "TTS disabled (text-only mode)");
    return;
#endif

    int16_t *pcm = NULL;
    size_t sample_count = 0;
    uint32_t sample_rate = 0;
    esp_err_t err = Chat_Client_FetchTts(reply, &pcm, &sample_count, &sample_rate);
    if (err != ESP_OK || !pcm || sample_count == 0) {
        ESP_LOGW(TAG, "TTS skip err=%s", esp_err_to_name(err));
        free(pcm);
        return;
    }

    ESP_LOGI(TAG, "Playing TTS %u samples @ %u Hz", (unsigned)sample_count,
             (unsigned)sample_rate);
    INMP441_Pause();
    Audio_PlayPCM(pcm, sample_count, sample_rate);
    INMP441_Resume();
    free(pcm);
}

static void finish_llm(chat_response_t *resp)
{
    Chat_Client_FreeResponse(&s_last_response);
    s_last_response = *resp;
    if (resp) {
        resp->image_rgb565 = NULL;
        resp->has_image = false;
        resp->image_len = 0;
    }
    ESP_LOGI(TAG, "Result ok=%d has_image=%d img=%ux%u",
             s_last_response.ok ? 1 : 0,
             s_last_response.has_image ? 1 : 0,
             (unsigned)s_last_response.image_w,
             (unsigned)s_last_response.image_h);
    xSemaphoreGive(s_result_sem);
}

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

static void voice_upload_worker(void *arg)
{
    (void)arg;
    size_t sample_count = 0;

    ESP_LOGI(TAG, "Upload worker ready");
    while (1) {
        if (xQueueReceive(s_upload_queue, &sample_count, portMAX_DELAY) != pdTRUE) {
            continue;
        }

        drain_voice_events();
        ESP_LOGI(TAG, "Upload start samples=%u", (unsigned)sample_count);

        chat_response_t asr_resp;
        memset(&asr_resp, 0, sizeof(asr_resp));
        char asr_text[CHAT_MSG_MAX_LEN] = {0};

        esp_err_t err = Chat_Client_SendVoiceAsr(
            s_voice_buf, sample_count, INMP441_GetSampleRate(), &asr_resp);
        if (err == ESP_OK && asr_resp.ok) {
            Chat_TextCopyUtf8(asr_text, asr_resp.asr_text, sizeof(asr_text));
            ESP_LOGI(TAG, "ASR ok: %s", asr_text);
            signal_asr(asr_text);
        } else {
            ESP_LOGW(TAG, "ASR failed err=%s %s", esp_err_to_name(err), asr_resp.error);
            chat_response_t fail = {0};
            if (asr_resp.error[0]) {
                snprintf(fail.error, sizeof(fail.error), "%s", asr_resp.error);
            } else {
                strncpy(fail.error, "ASR failed", sizeof(fail.error) - 1);
            }
            finish_llm(&fail);
            s_status.state = VOICE_CHAT_IDLE;
            continue;
        }

        chat_response_t llm_resp;
        memset(&llm_resp, 0, sizeof(llm_resp));
        err = Chat_Client_Send(asr_text, &llm_resp);
        ESP_LOGI(TAG, "LLM done err=%s ok=%d has_image=%d",
                 esp_err_to_name(err), llm_resp.ok ? 1 : 0, llm_resp.has_image ? 1 : 0);
        if (err != ESP_OK && !llm_resp.error[0]) {
            snprintf(llm_resp.error, sizeof(llm_resp.error), "LLM failed");
        }

        char reply_tts[CHAT_MSG_MAX_LEN] = {0};
        if (llm_resp.ok && llm_resp.reply[0]) {
            Chat_TextCopyUtf8(reply_tts, llm_resp.reply, sizeof(reply_tts));
        }

        finish_llm(&llm_resp);

        if (reply_tts[0]) {
            play_reply_tts(reply_tts);
        }
        s_status.state = VOICE_CHAT_IDLE;
    }
}

static bool queue_voice_upload(size_t count)
{
    if (uxQueueMessagesWaiting(s_upload_queue) > 0) {
        ESP_LOGW(TAG, "Upload queue busy");
        return false;
    }

    s_status.state = VOICE_CHAT_UPLOADING;
    s_upload_started_ms = (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);

    if (xQueueSend(s_upload_queue, &count, 0) != pdTRUE) {
        ESP_LOGW(TAG, "Upload queue send failed");
        s_status.state = VOICE_CHAT_IDLE;
        return false;
    }

    ESP_LOGI(TAG, "Upload queued %u samples", (unsigned)count);
    return true;
}

static void voice_record_task(void *arg)
{
    (void)arg;
    int16_t chunk[512];
    bool prev_pressed = false;
    int release_streak = 0;

    while (1) {
        bool pressed = boot_pressed();

        switch (s_status.state) {
        case VOICE_CHAT_IDLE:
            release_streak = 0;
            if (pressed && !prev_pressed) {
                if (uxQueueMessagesWaiting(s_upload_queue) > 0) {
                    ESP_LOGW(TAG, "BOOT ignored: upload busy");
                } else if (!INMP441_IsReady()) {
                    ESP_LOGW(TAG, "BOOT ignored: mic not ready");
                } else if (!Wireless_IsConnected()) {
                    ESP_LOGW(TAG, "BOOT ignored: WiFi offline");
                } else {
                    Audio_StopPCM();
                    INMP441_Flush();
                    s_voice_count = 0;
                    s_status.level = 0;
                    s_status.duration_ms = 0;
                    s_status.state = VOICE_CHAT_RECORDING;
                    ESP_LOGI(TAG, "Recording... (max %ds)", VOICE_MAX_SEC);
                }
            }
            break;

        case VOICE_CHAT_RECORDING:
            if (!pressed) {
                release_streak++;
                if (release_streak < BOOT_RELEASE_DEBOUNCE) {
                    break;
                }
                release_streak = 0;
                if (s_voice_count < MIN_VOICE_SAMPLES) {
                    ESP_LOGW(TAG, "Too short (%u)", (unsigned)s_voice_count);
                    s_status.state = VOICE_CHAT_IDLE;
                    break;
                }
                ESP_LOGI(TAG, "Release upload %u samples (%.1fs)",
                         (unsigned)s_voice_count,
                         (float)s_voice_count / INMP441_GetSampleRate());
                queue_voice_upload(s_voice_count);
                break;
            }
            release_streak = 0;

            if (s_voice_count >= s_voice_capacity) {
                if (queue_voice_upload(s_voice_count)) {
                    ESP_LOGI(TAG, "Upload %u samples (max)", (unsigned)s_voice_count);
                }
                break;
            }

            size_t space = s_voice_capacity - s_voice_count;
            size_t to_read = space > (sizeof(chunk) / sizeof(chunk[0]))
                                 ? (sizeof(chunk) / sizeof(chunk[0]))
                                 : space;
            size_t got = 0;
            if (INMP441_Read(chunk, to_read, &got, 200) == ESP_OK && got > 0) {
                memcpy(&s_voice_buf[s_voice_count], chunk, got * sizeof(int16_t));
                s_voice_count += got;
                s_status.duration_ms = (uint32_t)((s_voice_count * 1000ULL) / INMP441_GetSampleRate());
                uint16_t lv = INMP441_PeakLevel(chunk, got);
                if (lv > s_status.level) {
                    s_status.level = lv;
                }
            }
            taskYIELD();
            break;

        case VOICE_CHAT_UPLOADING: {
            uint32_t now_ms = (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
            if (now_ms - s_upload_started_ms > VOICE_UPLOAD_TIMEOUT_MS) {
                ESP_LOGW(TAG, "Upload timeout, reset");
                s_status.state = VOICE_CHAT_IDLE;
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(200));
            break;
        }
        }

        prev_pressed = pressed;
        if (s_status.state == VOICE_CHAT_RECORDING) {
            taskYIELD();
        } else {
            vTaskDelay(pdMS_TO_TICKS(VOICE_POLL_MS));
        }
    }
}

static bool s_voice_inited = false;

void Voice_Chat_Init(void)
{
    if (s_voice_inited) {
        return;
    }
    s_voice_capacity = INMP441_GetSampleRate() * VOICE_MAX_SEC;
    size_t bytes = s_voice_capacity * sizeof(int16_t);
    s_voice_buf = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_voice_buf) {
        s_voice_buf = heap_caps_malloc(bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    if (!s_voice_buf) {
        ESP_LOGE(TAG, "Buffer alloc failed");
        return;
    }

    boot_button_init();
    s_upload_queue = xQueueCreate(1, sizeof(size_t));
    s_asr_sem = xSemaphoreCreateBinary();
    s_result_sem = xSemaphoreCreateBinary();
    if (!s_upload_queue || !s_asr_sem || !s_result_sem) {
        ESP_LOGE(TAG, "Queue/sem create failed");
        return;
    }

    if (INMP441_Init() != ESP_OK) {
        ESP_LOGE(TAG, "Mic init failed");
        return;
    }

    s_upload_stack = (StackType_t *)heap_caps_malloc(
        VOICE_UPLOAD_STACK * sizeof(StackType_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_record_stack = (StackType_t *)heap_caps_malloc(
        VOICE_RECORD_STACK * sizeof(StackType_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_upload_stack || !s_record_stack) {
        ESP_LOGE(TAG, "Voice task stack alloc failed");
        return;
    }

    uint32_t raw_peak = 0;
    s_status.mic_ok = INMP441_SelfTest(&raw_peak);

    BaseType_t up_ok = (xTaskCreateStaticPinnedToCore(
        voice_upload_worker, "voice_up", VOICE_UPLOAD_STACK, NULL, 5,
        s_upload_stack, &s_upload_tcb, 1) != NULL) ? pdPASS : pdFAIL;
    if (up_ok != pdPASS) {
        ESP_LOGE(TAG, "Upload worker create failed (int=%u psram=%u)",
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
        return;
    }

    BaseType_t rec_ok = (xTaskCreateStaticPinnedToCore(
        voice_record_task, "voice_record", VOICE_RECORD_STACK, NULL, 5,
        s_record_stack, &s_record_tcb, 1) != NULL) ? pdPASS : pdFAIL;
    if (rec_ok != pdPASS) {
        ESP_LOGE(TAG, "Record task create failed");
        return;
    }

    ESP_LOGI(TAG, "Hold BOOT to talk (max %ds)", VOICE_MAX_SEC);
    s_voice_inited = true;
}

void Voice_Chat_GetStatus(voice_chat_status_t *status)
{
    if (status) {
        *status = s_status;
    }
}

bool Voice_Chat_WaitAsr(char *asr_text, size_t asr_len, uint32_t timeout_ms)
{
    if (!s_asr_sem) {
        return false;
    }
    if (xSemaphoreTake(s_asr_sem, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        return false;
    }

    if (asr_text && asr_len > 0) {
        Chat_TextCopyUtf8(asr_text, s_last_asr, asr_len);
    }
    return s_last_asr[0] != '\0';
}

bool Voice_Chat_WaitResult(chat_response_t *response, uint32_t timeout_ms)
{
    if (!response || !s_result_sem) {
        return false;
    }
    if (xSemaphoreTake(s_result_sem, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        return false;
    }

    *response = s_last_response;
    s_last_response.image_rgb565 = NULL;
    return true;
}
