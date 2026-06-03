#include <stdio.h>
#include <string.h>
#include <freertos/FreeRTOS.h>
#include <esp_log.h>
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_vendor.h>
#include <esp_lcd_panel_ops.h>
#include "esp_lcd_sh8601.h"
#include "esp_lcd_touch_ft5x06.h"
#include "display_bsp.h"
#include "esp_lv_adapter.h"
#include "i2c_port.h"
#include "user_config.h"
#include "lvgl.h"

static const char* TAG = "Display";
i2c_master_dev_handle_t touch_dev_handle;
esp_lcd_touch_handle_t ret_touch = NULL;
static esp_lcd_panel_io_handle_t s_lcd_io_handle = NULL;
static lv_display_t *s_lvgl_disp = NULL;

static const sh8601_lcd_init_cmd_t lcd_init_cmds[] = {
    {0xFE, (uint8_t []){0x20}, 1, 0},	
    {0x26, (uint8_t []){0x0A}, 1, 0}, 
    {0x24, (uint8_t []){0x80}, 1, 0}, 
    {0xFE, (uint8_t []){0x00}, 1, 0},    
    {0x3A, (uint8_t []){0x55}, 1, 0},   
    {0xC2, (uint8_t []){0x00}, 1, 10},  
    {0x35, (uint8_t []){0x00}, 0, 0},
    {0x51, (uint8_t []){0x00}, 1, 10},
    {0x11, (uint8_t []){0x00}, 0, 80},  
    {0x2A, (uint8_t []){0x00,0x10,0x01,0xD1}, 4, 0},
    {0x2B, (uint8_t []){0x00,0x00,0x02,0x57}, 4, 0}, 
    {0x29, (uint8_t []){0x00}, 0, 10},
    {0x51, (uint8_t []){0xFF}, 1, 0},
};

/* SH8601 QSPI: even X; expand Y to full stripe bands to avoid seam artifacts */
#define LVGL_STRIPE_H   (LCD_HEIGHT / 10)

static void area_rounder_cb(lv_area_t *area, void *user_data)
{
    (void)user_data;
    area->x1 = (area->x1 >> 1) << 1;
    area->x2 = ((area->x2 >> 1) << 1) + 1;

    int y1 = area->y1;
    int y2 = area->y2;
    area->y1 = (y1 / LVGL_STRIPE_H) * LVGL_STRIPE_H;
    area->y2 = ((y2 / LVGL_STRIPE_H) + 1) * LVGL_STRIPE_H - 1;
    if (area->y2 >= LCD_HEIGHT) {
        area->y2 = LCD_HEIGHT - 1;
    }
}

void DisplayPort_TouchInit(void) {

    /* FT6336 coords are swapped vs panel (see 09_LVGL_Test example_qspi_with_ram.c) */
    const esp_lcd_touch_config_t tp_cfg = {
        .x_max = LCD_HEIGHT - 1,
        .y_max = LCD_WIDTH - 1,
        .rst_gpio_num = Touch_RST_PIN,
        .int_gpio_num = Touch_INT_PIN,
        .levels = {
            .reset = 0,
            .interrupt = 0,
        },
        .flags = {
            .swap_xy = 0,
            .mirror_x = 0,
            .mirror_y = 0,
        },
    };
    esp_lcd_panel_io_handle_t tp_io_handle = NULL;
    esp_lcd_panel_io_i2c_config_t tp_io_config = {
        .dev_addr = ESP_LCD_TOUCH_IO_I2C_FT5x06_ADDRESS,
        .control_phase_bytes = 1,
        .dc_bit_offset = 0,
        .lcd_cmd_bits = 8,
        .flags = {
            .disable_control_phase = 1,
        },
        .scl_speed_hz = 400000,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_i2c(I2C_GetBusHandle(), &tp_io_config, &tp_io_handle));
    ESP_ERROR_CHECK(esp_lcd_touch_new_i2c_ft5x06(tp_io_handle, &tp_cfg, &ret_touch));
}

extern "C" {

void DisplayPort_Init(void) {
    I2C_Init();
    const int frame_bytes = LCD_WIDTH * LCD_HEIGHT * sizeof(uint16_t);
    spi_bus_config_t buscfg = {};
    buscfg.sclk_io_num = LCD_SCL_PIN;
    buscfg.data0_io_num = LCD_D0_PIN;
    buscfg.data1_io_num = LCD_D1_PIN;
    buscfg.data2_io_num = LCD_D2_PIN;
    buscfg.data3_io_num = LCD_D3_PIN;
    buscfg.max_transfer_sz = frame_bytes;
    ESP_ERROR_CHECK(spi_bus_initialize(LCD_SPI_NUM, &buscfg, SPI_DMA_CH_AUTO));

    ESP_LOGI(TAG, "Install panel IO");
    esp_lcd_panel_io_spi_config_t io_config = {};
    io_config.cs_gpio_num = LCD_CS_PIN;
    io_config.dc_gpio_num = -1;
    io_config.spi_mode = 0;
    io_config.pclk_hz = 40 * 1000 * 1000;
    io_config.trans_queue_depth = 10;
    io_config.on_color_trans_done = NULL;
    io_config.user_ctx = NULL;
    io_config.lcd_cmd_bits = 32;
    io_config.lcd_param_bits = 8;
    io_config.flags.quad_mode = true;
    esp_lcd_panel_io_handle_t io_handle = NULL;
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_SPI_NUM, &io_config, &io_handle));
    s_lcd_io_handle = io_handle;

    sh8601_vendor_config_t vendor_config = {};
    vendor_config.init_cmds = lcd_init_cmds;
    vendor_config.init_cmds_size = sizeof(lcd_init_cmds) / sizeof(lcd_init_cmds[0]);
    vendor_config.flags.use_qspi_interface = 1;

    esp_lcd_panel_dev_config_t panel_config = {};
    panel_config.reset_gpio_num = LCD_RST_PIN;
    panel_config.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB;
    panel_config.bits_per_pixel = 16;
    panel_config.vendor_config = &vendor_config;
    esp_lcd_panel_handle_t panel_handle = NULL;
    ESP_ERROR_CHECK(esp_lcd_new_panel_sh8601(io_handle, &panel_config, &panel_handle));
    ESP_ERROR_CHECK(esp_lcd_panel_reset(panel_handle));
    ESP_ERROR_CHECK(esp_lcd_panel_init(panel_handle));
    ESP_ERROR_CHECK(esp_lcd_panel_set_gap(panel_handle, 0x10, 0x00));
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel_handle, true));

    /* Ensure panel brightness is max after init sequence */
    if (s_lcd_io_handle) {
        uint32_t lcd_cmd = (0x02UL << 24) | (0x51UL << 8);
        uint8_t brightness = 0xFF;
        esp_lcd_panel_io_tx_param(s_lcd_io_handle, lcd_cmd, &brightness, 1);
    }

    ESP_LOGI(TAG, "Panel ready %dx%d", LCD_WIDTH, LCD_HEIGHT);

    esp_lv_adapter_config_t cfg = ESP_LV_ADAPTER_DEFAULT_CONFIG();
    ESP_ERROR_CHECK(esp_lv_adapter_init(&cfg));
    esp_lv_adapter_display_config_t disp_cfg = ESP_LV_ADAPTER_DISPLAY_SPI_WITH_PSRAM_DEFAULT_CONFIG(
        panel_handle,
        io_handle,
        LCD_WIDTH,
        LCD_HEIGHT,
        ESP_LV_ADAPTER_ROTATE_0
    );
    /* 60-line stripes (official demo); do NOT use LV_DISPLAY_RENDER_MODE_FULL here —
     * FULL mode needs a full-screen draw buffer; stripe buffers cause LVGL task hang. */
    disp_cfg.profile.buffer_height = LCD_HEIGHT / 10;
    lv_display_t *disp = esp_lv_adapter_register_display(&disp_cfg);
    assert(disp != NULL);
    s_lvgl_disp = disp;
    ESP_ERROR_CHECK(esp_lv_adapter_set_area_rounder_cb(disp, area_rounder_cb, NULL));
    ESP_LOGI(TAG, "LVGL buf stripe %d lines, double_buf=%d",
             (int)disp_cfg.profile.buffer_height, (int)disp_cfg.profile.require_double_buffer);

    DisplayPort_TouchInit();
    esp_lv_adapter_touch_config_t touch_cfg = ESP_LV_ADAPTER_TOUCH_DEFAULT_CONFIG(disp, ret_touch);
    lv_indev_t *touch = esp_lv_adapter_register_touch(&touch_cfg);
    assert(touch != NULL);

    ESP_ERROR_CHECK(esp_lv_adapter_start());
}

int DisplayPort_Lock(int lock) {
    return esp_lv_adapter_lock(lock);
}

void DisplayPort_Unlock(void) {
    esp_lv_adapter_unlock();
}

void DisplayPort_ForceFullRefresh(void)
{
    if (!s_lvgl_disp) {
        return;
    }
    lv_obj_t *scr = lv_display_get_screen_active(s_lvgl_disp);
    if (scr) {
        lv_obj_invalidate(scr);
    }
}

} /* extern "C" */