#include "Chat_TTS.h"

#include "Chat_Client.h"
#include "INMP441.h"
#include "PCM5101.h"
#include "wifi_config.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include <string.h>

static const char *TAG = "Chat_TTS";

static QueueHandle_t s_tts_queue;

static void tts_worker(void *arg)
{
    (void)arg;
    char text[CHAT_MSG_MAX_LEN];

    while (1) {
        if (xQueueReceive(s_tts_queue, text, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        if (text[0] == '\0') {
            continue;
        }

#if !VOICE_TTS_ENABLE
        ESP_LOGI(TAG, "TTS disabled, skip: %.32s", text);
        continue;
#endif

        int16_t *pcm = NULL;
        size_t sample_count = 0;
        uint32_t sample_rate = 0;
        esp_err_t err = Chat_Client_FetchTts(text, &pcm, &sample_count, &sample_rate);
        if (err != ESP_OK || !pcm || sample_count == 0) {
            ESP_LOGW(TAG, "TTS fetch/play skip err=%s", esp_err_to_name(err));
            free(pcm);
            continue;
        }

        ESP_LOGI(TAG, "Playing TTS %u samples @ %u Hz", (unsigned)sample_count,
                 (unsigned)sample_rate);
        INMP441_Pause();
        Audio_PlayPCM(pcm, sample_count, sample_rate);
        INMP441_Resume();
        free(pcm);
    }
}

void Chat_TTS_Init(void)
{
    if (s_tts_queue) {
        return;
    }

    s_tts_queue = xQueueCreate(2, CHAT_MSG_MAX_LEN);
    if (!s_tts_queue) {
        ESP_LOGE(TAG, "TTS queue create failed");
        return;
    }

    BaseType_t ok = xTaskCreatePinnedToCore(tts_worker, "chat_tts", 12288, NULL, 6, NULL, 1);
    if (ok != pdPASS) {
        ESP_LOGE(TAG, "TTS worker create failed");
    }
}

void Chat_TTS_PlayAsync(const char *text)
{
#if !VOICE_TTS_ENABLE
    (void)text;
    return;
#endif
    if (!text || text[0] == '\0' || !s_tts_queue) {
        return;
    }

    ESP_LOGI(TAG, "Schedule TTS: %.32s", text);
    if (xQueueSend(s_tts_queue, text, 0) != pdTRUE) {
        ESP_LOGW(TAG, "TTS queue full");
    }
}
