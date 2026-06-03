#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#define CHAT_MSG_MAX_LEN        384
#define CHAT_IMAGE_MAX_BYTES    (160 * 160 * 2)
#define CHAT_TTS_MAX_BYTES      (24000 * 8 * 2)

typedef struct {
    char reply[CHAT_MSG_MAX_LEN];
    char asr_text[CHAT_MSG_MAX_LEN];
    bool ok;
    bool has_image;
    uint16_t image_w;
    uint16_t image_h;
    uint8_t *image_rgb565;
    size_t image_len;
    bool has_tts;
    uint32_t tts_sample_rate;
    int16_t *tts_pcm;
    size_t tts_sample_count;
    char error[64];
} chat_response_t;

/** Copy UTF-8 text without splitting a multibyte character at the end. */
void Chat_TextCopyUtf8(char *dst, const char *src, size_t dst_size);

void Chat_Client_Init(void);
esp_err_t Chat_Client_Ping(void);
esp_err_t Chat_Client_Send(const char *message, chat_response_t *response);
esp_err_t Chat_Client_SendVoiceAsr(const int16_t *samples, size_t sample_count, uint32_t sample_rate,
                                   chat_response_t *response);
esp_err_t Chat_Client_SendVoice(const int16_t *samples, size_t sample_count, uint32_t sample_rate,
                                chat_response_t *response);
esp_err_t Chat_Client_FetchTts(const char *text, int16_t **pcm_out, size_t *sample_count,
                               uint32_t *sample_rate);
void Chat_Client_FreeResponse(chat_response_t *response);
