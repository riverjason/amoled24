#include "i2c_port.h"

#include "user_config.h"

#include <stdlib.h>
#include <string.h>

#include "esp_log.h"

static const char *TAG = "I2C";
static i2c_master_bus_handle_t s_bus;
static bool s_ready;

#define I2C_MASTER_FREQ_HZ    400000
#define I2C_MASTER_TIMEOUT_MS 1000

static i2c_master_dev_handle_t get_dev(uint8_t addr)
{
    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = addr,
        .scl_speed_hz = I2C_MASTER_FREQ_HZ,
    };
    i2c_master_dev_handle_t dev = NULL;
    if (i2c_master_bus_add_device(s_bus, &dev_cfg, &dev) != ESP_OK) {
        return NULL;
    }
    return dev;
}

void I2C_Init(void)
{
    if (s_ready) {
        return;
    }

    i2c_master_bus_config_t bus_cfg = {
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .i2c_port = ESP32_I2C_DEV_NUM,
        .scl_io_num = ESP32_I2C_SCL_PIN,
        .sda_io_num = ESP32_I2C_SDA_PIN,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_ERROR_CHECK(i2c_new_master_bus(&bus_cfg, &s_bus));
    s_ready = true;
    ESP_LOGI(TAG, "I2C master ready SDA=%d SCL=%d", ESP32_I2C_SDA_PIN, ESP32_I2C_SCL_PIN);
}

bool I2C_IsReady(void)
{
    return s_ready;
}

i2c_master_bus_handle_t I2C_GetBusHandle(void)
{
    return s_bus;
}

esp_err_t I2C_Write(uint8_t driver_addr, uint8_t reg_addr, const uint8_t *reg_data, uint32_t length)
{
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }

    i2c_master_dev_handle_t dev = get_dev(driver_addr);
    if (!dev) {
        return ESP_FAIL;
    }

    uint8_t *buf = malloc(length + 1);
    if (!buf) {
        i2c_master_bus_rm_device(dev);
        return ESP_ERR_NO_MEM;
    }
    buf[0] = reg_addr;
    memcpy(buf + 1, reg_data, length);

    esp_err_t ret = i2c_master_transmit(dev, buf, length + 1, I2C_MASTER_TIMEOUT_MS);
    free(buf);
    i2c_master_bus_rm_device(dev);
    return ret;
}

esp_err_t I2C_Read(uint8_t driver_addr, uint8_t reg_addr, uint8_t *reg_data, uint32_t length)
{
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }

    i2c_master_dev_handle_t dev = get_dev(driver_addr);
    if (!dev) {
        return ESP_FAIL;
    }

    esp_err_t ret = i2c_master_transmit_receive(dev, &reg_addr, 1, reg_data, length, I2C_MASTER_TIMEOUT_MS);
    i2c_master_bus_rm_device(dev);
    return ret;
}
