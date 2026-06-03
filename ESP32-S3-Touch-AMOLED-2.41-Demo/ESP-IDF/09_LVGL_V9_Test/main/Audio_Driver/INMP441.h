#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#include "board_config.h"

#define MIC_SAMPLE_RATE     16000
#define MIC_RECORD_MAX_SEC  8
#define MIC_GAIN            8

esp_err_t INMP441_Init(void);
void INMP441_Flush(void);
void INMP441_Pause(void);
void INMP441_Resume(void);
esp_err_t INMP441_Read(int16_t *samples, size_t max_samples, size_t *samples_read, uint32_t timeout_ms);
uint32_t INMP441_GetSampleRate(void);
bool INMP441_IsReady(void);
uint16_t INMP441_PeakLevel(const int16_t *samples, size_t count);
bool INMP441_SelfTest(uint32_t *raw_peak);
