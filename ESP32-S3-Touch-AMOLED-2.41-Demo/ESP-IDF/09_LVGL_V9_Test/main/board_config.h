#pragma once

#include "user_config.h"

/* Display resolution (portrait) */
#define EXAMPLE_LCD_H_RES              LCD_WIDTH
#define EXAMPLE_LCD_V_RES              LCD_HEIGHT

/* I2C — touch / IMU / RTC share GPIO47/48 */
#define I2C_SCL_IO                     ESP32_I2C_SCL_PIN
#define I2C_SDA_IO                     ESP32_I2C_SDA_PIN
#define I2C_MASTER_NUM                 ESP32_I2C_DEV_NUM

/* SD card — 1-line SDMMC (see Waveshare wiki) */
#define CONFIG_EXAMPLE_PIN_CLK         4
#define CONFIG_EXAMPLE_PIN_CMD         5
#define CONFIG_EXAMPLE_PIN_D0          6
#define CONFIG_EXAMPLE_PIN_D1          (-1)
#define CONFIG_EXAMPLE_PIN_D2          (-1)
#define CONFIG_EXAMPLE_PIN_D3          (-1)

/* PCM5101 speaker — wire to 34-pin header (no onboard codec) */
#define BSP_I2S_SCLK                   GPIO_NUM_45
#define BSP_I2S_LCLK                   GPIO_NUM_46
#define BSP_I2S_DOUT                   GPIO_NUM_42
#define BSP_I2S_MCLK                   GPIO_NUM_NC
#define BSP_I2S_DSIN                   GPIO_NUM_NC

/* INMP441 microphone — BCLK/WS/DIN on GPIO38/39/40 */
#define MIC_I2S_BCLK                   GPIO_NUM_38
#define MIC_I2S_WS                     GPIO_NUM_39
#define MIC_I2S_DIN                    GPIO_NUM_40

/* Battery — GPIO17 ADC, GPIO16 power control */
#define EXAMPLE_ADC1_CHAN              ADC_CHANNEL_6
#define EXAMPLE_ADC_ATTEN              ADC_ATTEN_DB_12
#define BAT_CONTROL_PIN                GPIO_NUM_16
#define PWR_KEY_Input_PIN              15
#define PWR_Control_PIN                BAT_CONTROL_PIN
