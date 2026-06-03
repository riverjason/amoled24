#include "LVGL_Record.h"

#include "Audio_Record.h"
#include "ST7789.h"

#include <stdio.h>

static lv_obj_t *s_status_label;
static lv_obj_t *s_duration_label;
static lv_obj_t *s_info_label;
static lv_obj_t *s_level_bar;
static lv_obj_t *s_state_dot;

static const char *state_text(record_state_t state)
{
    switch (state) {
    case RECORD_STATE_RECORDING:
        return "Recording...";
    case RECORD_STATE_PLAYING:
        return "Playing...";
    case RECORD_STATE_IDLE:
    default:
        return "Idle";
    }
}

static lv_color_t state_color(record_state_t state)
{
    switch (state) {
    case RECORD_STATE_RECORDING:
        return lv_color_hex(0xFF4444);
    case RECORD_STATE_PLAYING:
        return lv_color_hex(0x44AA44);
    case RECORD_STATE_IDLE:
    default:
        return lv_color_hex(0x888888);
    }
}

static void ui_timer_cb(lv_timer_t *timer)
{
    (void)timer;
    record_status_t status;
    Audio_Record_GetStatus(&status);

    lv_label_set_text(s_status_label, state_text(status.state));
    lv_obj_set_style_text_color(s_status_label, state_color(status.state), 0);
    lv_obj_set_style_bg_color(s_state_dot, state_color(status.state), 0);

    char duration_buf[32];
    uint32_t sec = status.duration_ms / 1000;
    uint32_t ms = status.duration_ms % 1000;
    snprintf(duration_buf, sizeof(duration_buf), "Time: %02u.%01u s", (unsigned)sec, (unsigned)(ms / 100));
    lv_label_set_text(s_duration_label, duration_buf);

    if (status.state == RECORD_STATE_RECORDING) {
        lv_bar_set_value(s_level_bar, status.level, LV_ANIM_OFF);
    } else if (status.state == RECORD_STATE_IDLE) {
        lv_bar_set_value(s_level_bar, 0, LV_ANIM_OFF);
    }

    if (status.state == RECORD_STATE_RECORDING && status.buffer_full) {
        lv_label_set_text(s_info_label, "Buffer full, release BOOT");
    } else if (status.state == RECORD_STATE_RECORDING) {
        lv_label_set_text(s_info_label, "Recording... release BOOT to play");
    } else if (status.state == RECORD_STATE_PLAYING) {
        char info_buf[48];
        snprintf(info_buf, sizeof(info_buf), "Playing %u samples", (unsigned)status.sample_count);
        lv_label_set_text(s_info_label, info_buf);
    } else if (!status.mic_ok) {
        lv_label_set_text(s_info_label, "Mic no signal! Check wiring");
    } else {
        lv_label_set_text(s_info_label, "Hold BOOT to record");
    }
}

void LVGL_Record_Init(void)
{
    lv_obj_t *scr = lv_scr_act();
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x101820), 0);

#if LV_FONT_MONTSERRAT_18
    const lv_font_t *font_title = &lv_font_montserrat_18;
#else
    const lv_font_t *font_title = LV_FONT_DEFAULT;
#endif
#if LV_FONT_MONTSERRAT_14
    const lv_font_t *font_body = &lv_font_montserrat_14;
#elif LV_FONT_MONTSERRAT_12
    const lv_font_t *font_body = &lv_font_montserrat_12;
#else
    const lv_font_t *font_body = LV_FONT_DEFAULT;
#endif

    lv_obj_t *title = lv_label_create(scr);
    lv_label_set_text(title, "INMP441 Voice Recorder");
    lv_obj_set_style_text_color(title, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(title, font_title, 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 16);

    s_state_dot = lv_obj_create(scr);
    lv_obj_set_size(s_state_dot, 14, 14);
    lv_obj_set_style_radius(s_state_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(s_state_dot, 0, 0);
    lv_obj_set_style_bg_color(s_state_dot, lv_color_hex(0x888888), 0);
    lv_obj_align(s_state_dot, LV_ALIGN_TOP_LEFT, 20, 52);

    s_status_label = lv_label_create(scr);
    lv_label_set_text(s_status_label, "Idle");
    lv_obj_set_style_text_color(s_status_label, lv_color_hex(0xCCCCCC), 0);
    lv_obj_set_style_text_font(s_status_label, font_title, 0);
    lv_obj_align_to(s_status_label, s_state_dot, LV_ALIGN_OUT_RIGHT_MID, 8, 0);

    s_duration_label = lv_label_create(scr);
    lv_label_set_text(s_duration_label, "Time: 00.0 s");
    lv_obj_set_style_text_color(s_duration_label, lv_color_hex(0xAADDFF), 0);
    lv_obj_set_style_text_font(s_duration_label, font_body, 0);
    lv_obj_align(s_duration_label, LV_ALIGN_TOP_MID, 0, 88);

    lv_obj_t *level_title = lv_label_create(scr);
    lv_label_set_text(level_title, "Input Level");
    lv_obj_set_style_text_color(level_title, lv_color_hex(0xAAAAAA), 0);
    lv_obj_set_style_text_font(level_title, font_body, 0);
    lv_obj_align(level_title, LV_ALIGN_TOP_LEFT, 20, 120);

    s_level_bar = lv_bar_create(scr);
    lv_obj_set_size(s_level_bar, EXAMPLE_LCD_H_RES - 40, 18);
    lv_bar_set_range(s_level_bar, 0, 100);
    lv_bar_set_value(s_level_bar, 0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(s_level_bar, lv_color_hex(0x2A3340), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_level_bar, lv_color_hex(0x33CC66), LV_PART_INDICATOR);
    lv_obj_align(s_level_bar, LV_ALIGN_TOP_MID, 0, 145);

    lv_obj_t *hint_box = lv_obj_create(scr);
    lv_obj_set_size(hint_box, EXAMPLE_LCD_H_RES - 32, 90);
    lv_obj_set_style_bg_color(hint_box, lv_color_hex(0x1A2430), 0);
    lv_obj_set_style_border_color(hint_box, lv_color_hex(0x334455), 0);
    lv_obj_set_style_border_width(hint_box, 1, 0);
    lv_obj_set_style_radius(hint_box, 8, 0);
    lv_obj_align(hint_box, LV_ALIGN_BOTTOM_MID, 0, -24);

    s_info_label = lv_label_create(hint_box);
    lv_label_set_text(s_info_label, "Hold BOOT to record");
    lv_obj_set_style_text_color(s_info_label, lv_color_hex(0xDDDDDD), 0);
    lv_obj_set_style_text_font(s_info_label, font_body, 0);
    lv_obj_set_style_text_align(s_info_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(s_info_label, EXAMPLE_LCD_H_RES - 56);
    lv_obj_align(s_info_label, LV_ALIGN_CENTER, 0, -10);

    lv_obj_t *pin_label = lv_label_create(hint_box);
    lv_label_set_text(pin_label, "Mic: SCK=18 WS=43 SD=44");
    lv_obj_set_style_text_color(pin_label, lv_color_hex(0x778899), 0);
    lv_obj_set_style_text_font(pin_label, font_body, 0);
    lv_obj_align(pin_label, LV_ALIGN_BOTTOM_MID, 0, -6);

    lv_timer_create(ui_timer_cb, 100, NULL);
}
