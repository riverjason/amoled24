#pragma once

#include <stdint.h>
#include <stdbool.h>

#include "driver/i2c_master.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

void I2C_Init(void);
bool I2C_IsReady(void);
i2c_master_bus_handle_t I2C_GetBusHandle(void);
esp_err_t I2C_Write(uint8_t driver_addr, uint8_t reg_addr, const uint8_t *reg_data, uint32_t length);
esp_err_t I2C_Read(uint8_t driver_addr, uint8_t reg_addr, uint8_t *reg_data, uint32_t length);

#ifdef __cplusplus
}
#endif
