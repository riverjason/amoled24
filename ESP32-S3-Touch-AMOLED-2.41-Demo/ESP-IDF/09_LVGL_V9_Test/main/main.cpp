#include <stdio.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <esp_log.h>
#include <esp_heap_caps.h>
#include "display_bsp.h"
#include "lvgl.h"

extern "C" {
#include "BAT_Driver.h"
#include "Chat_Client.h"
#include "LVGL_Chat.h"
#include "PCF85063.h"
#include "PWR_Key.h"
#include "QMI8658.h"
#include "Voice_Chat.h"
#include "Wireless.h"
#include "nvs_flash.h"
}

static const char *TAG = "main";

static void log_heap(const char *stage)
{
    ESP_LOGI(TAG, "Heap [%s] internal=%u psram=%u",
             stage,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}

static void driver_init(void);

static void driver_loop(void *parameter)
{
    while (1) {
        QMI8658_Loop();
        PCF85063_Loop();
        BAT_Get_Volts();
        PWR_Loop();
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

static void driver_init(void)
{
    PCF85063_Init();
    QMI8658_Init();
    xTaskCreatePinnedToCore(driver_loop, "driver", 3072, NULL, 3, NULL, 0);
}

static void deferred_init_task(void *parameter)
{
    vTaskDelay(pdMS_TO_TICKS(300));

    Chat_Client_Init();
    driver_init();

    vTaskDelete(NULL);
}

extern "C" void app_main(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    PWR_Init();
    BAT_Init();

    /* WiFi + mic I2S DMA need internal RAM — init voice before LVGL/display */
    Wireless_Init();
    log_heap("after WiFi");
    Voice_Chat_Init();
    log_heap("after Voice");

    DisplayPort_Init();
    log_heap("after Display");

    if (DisplayPort_Lock(-1) == ESP_OK) {
        LVGL_Chat_Init();
        DisplayPort_Unlock();
    } else {
        ESP_LOGE(TAG, "Failed to lock LVGL display port");
    }

    xTaskCreatePinnedToCore(deferred_init_task, "deferred", 6144, NULL, 3, NULL, 0);

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
