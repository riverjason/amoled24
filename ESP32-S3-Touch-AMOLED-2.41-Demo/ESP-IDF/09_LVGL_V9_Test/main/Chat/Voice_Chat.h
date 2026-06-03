#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "Chat_Client.h"

typedef enum {
    VOICE_CHAT_IDLE = 0,
    VOICE_CHAT_RECORDING,
    VOICE_CHAT_UPLOADING,
} voice_chat_state_t;

typedef struct {
    voice_chat_state_t state;
    uint16_t level;
    uint32_t duration_ms;
    bool mic_ok;
} voice_chat_status_t;

void Voice_Chat_Init(void);
void Voice_Chat_GetStatus(voice_chat_status_t *status);
bool Voice_Chat_WaitAsr(char *asr_text, size_t asr_len, uint32_t timeout_ms);
bool Voice_Chat_WaitResult(chat_response_t *response, uint32_t timeout_ms);
