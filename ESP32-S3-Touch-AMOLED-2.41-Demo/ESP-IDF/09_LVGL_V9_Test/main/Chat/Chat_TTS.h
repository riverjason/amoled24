#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

void Chat_TTS_Init(void);
void Chat_TTS_PlayAsync(const char *text);
