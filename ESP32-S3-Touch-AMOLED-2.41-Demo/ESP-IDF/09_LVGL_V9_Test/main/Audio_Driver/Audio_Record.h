#pragma once

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

typedef enum {
    RECORD_STATE_IDLE = 0,
    RECORD_STATE_RECORDING,
    RECORD_STATE_PLAYING,
} record_state_t;

typedef struct {
    record_state_t state;
    uint32_t duration_ms;
    uint16_t level;
    size_t sample_count;
    bool buffer_full;
    bool mic_ok;
} record_status_t;

void Audio_Record_Init(void);
void Audio_Record_GetStatus(record_status_t *status);
