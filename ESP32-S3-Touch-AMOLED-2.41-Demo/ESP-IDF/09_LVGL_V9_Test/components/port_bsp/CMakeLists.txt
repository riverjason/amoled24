idf_component_register(
    SRCS
        "display_bsp.cpp"
        "i2c_port.c"
    PRIV_REQUIRES
        main
        espressif__esp_lvgl_adapter
        espressif__esp_lcd_sh8601
        espressif__esp_lcd_touch_ft5x06
    INCLUDE_DIRS "./")
