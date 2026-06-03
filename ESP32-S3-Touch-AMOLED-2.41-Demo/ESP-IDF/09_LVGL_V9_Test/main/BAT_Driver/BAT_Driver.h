#pragma once

#include "esp_log.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"


/*---------------------------------------------------------------
        ADC General Macros
---------------------------------------------------------------*/
#include "board_config.h"

#define Measurement_offset 0.994500  

extern float BAT_analogVolts;

void BAT_Init(void);
float BAT_Get_Volts(void);