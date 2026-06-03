#include "LVGL_Chat.h"

#include "board_config.h"
#include "Chat_Client.h"
#include "Voice_Chat.h"
#include "Wireless.h"
#include "wifi_config.h"
#include "lvgl.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *TAG = "LVGL_Chat";

typedef struct {
    char text[CHAT_MSG_MAX_LEN];
    bool is_user;
    bool has_image;
    uint16_t image_w;
    uint16_t image_h;
    uint8_t *image_rgb565;
    size_t image_len;
    bool ok;
    char error[64];
} chat_ui_event_t;

#define MAX_CHAT_BUBBLES        24
#define CHAT_TOP_Y              44
#define CHAT_INPUT_BAR_H        78
#define CHAT_BOTTOM_PAD         6
#define CHAT_KB_H               180
#define CHAT_CAND_H             48

static lv_obj_t *s_status_label;
static lv_obj_t *s_chat_list;
static lv_obj_t *s_chat_content;
static lv_obj_t *s_input_row;
static lv_obj_t *s_input;
static lv_obj_t *s_send_btn;
static lv_obj_t *s_send_lbl;
static lv_obj_t *s_kb;
static lv_obj_t *s_pinyin_ime;
static lv_font_t const *s_font_cjk;
static bool s_busy = false;
static bool s_voice_pending_bubble = false;
static bool s_voice_thinking_bubble = false;
static bool s_follow_bottom = true;
static lv_timer_t *s_scroll_bottom_timer = NULL;
static bool s_ui_ready = false;
static bool s_chat_needs_refr = false;
static char s_status_text[64];

static QueueHandle_t s_req_queue;
static QueueHandle_t s_evt_queue;

static void apply_light_text_style(lv_obj_t *obj)
{
    lv_obj_set_style_text_color(obj, lv_color_hex(0xF8FAFC), 0);
    lv_obj_set_style_text_opa(obj, LV_OPA_COVER, 0);
    if (s_font_cjk) {
        lv_obj_set_style_text_font(obj, s_font_cjk, 0);
    }
}

static void apply_input_styles(void)
{
    if (!s_input || !s_send_btn || !s_send_lbl) {
        return;
    }

    lv_obj_set_style_bg_color(s_input, lv_color_hex(0x1E293B), 0);
    lv_obj_set_style_bg_opa(s_input, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(s_input, lv_color_hex(0x475569), 0);
    lv_obj_set_style_border_width(s_input, 1, 0);
    lv_obj_set_style_radius(s_input, 6, 0);
    apply_light_text_style(s_input);
    lv_obj_set_style_text_color(s_input, lv_color_hex(0x94A3B8), LV_PART_TEXTAREA_PLACEHOLDER);

    lv_obj_set_style_bg_color(s_send_btn, lv_color_hex(0x2563EB), 0);
    lv_obj_set_style_bg_opa(s_send_btn, LV_OPA_COVER, 0);
    apply_light_text_style(s_send_lbl);

    if (s_kb) {
        lv_obj_set_style_bg_color(s_kb, lv_color_hex(0x111827), 0);
        lv_obj_set_style_text_color(s_kb, lv_color_hex(0xF8FAFC), 0);
        if (s_font_cjk) {
            lv_obj_set_style_text_font(s_kb, s_font_cjk, 0);
        }
    }
}

static void refresh_layout(bool kb_visible)
{
    if (!s_chat_list || !s_input_row) {
        return;
    }

    lv_coord_t bottom_reserve = CHAT_INPUT_BAR_H + CHAT_BOTTOM_PAD;
    if (kb_visible) {
        bottom_reserve += CHAT_KB_H + CHAT_CAND_H;
    }

    lv_coord_t chat_h = EXAMPLE_LCD_V_RES - CHAT_TOP_Y - bottom_reserve - 2;
    if (chat_h < 80) {
        chat_h = 80;
    }

    lv_obj_set_height(s_chat_list, chat_h);
    lv_obj_align(s_chat_list, LV_ALIGN_TOP_MID, 0, CHAT_TOP_Y);
    lv_obj_align(s_input_row, LV_ALIGN_BOTTOM_MID, 0,
                 kb_visible ? -(CHAT_KB_H + CHAT_CAND_H + CHAT_BOTTOM_PAD) : -CHAT_BOTTOM_PAD);
}

static void set_busy(bool busy)
{
    s_busy = busy;
    if (!s_send_btn || !s_send_lbl) {
        return;
    }
    if (busy) {
        lv_obj_add_state(s_send_btn, LV_STATE_DISABLED);
        lv_label_set_text(s_send_lbl, "...");
    } else {
        lv_obj_clear_state(s_send_btn, LV_STATE_DISABLED);
        lv_label_set_text(s_send_lbl, "发送");
    }
}

static void trim_chat_list(void)
{
    while (lv_obj_get_child_cnt(s_chat_content) > MAX_CHAT_BUBBLES) {
        lv_obj_del(lv_obj_get_child(s_chat_content, 0));
    }
}

static void scroll_chat_to_bottom(void)
{
    if (!s_follow_bottom || !s_chat_list || !s_chat_content) {
        return;
    }

    lv_obj_update_layout(s_chat_content);
    int32_t cnt = lv_obj_get_child_cnt(s_chat_content);
    if (cnt > 0) {
        lv_obj_t *last = lv_obj_get_child(s_chat_content, cnt - 1);
        lv_obj_scroll_to_view(last, LV_ANIM_OFF);
    }
    lv_coord_t bottom = lv_obj_get_scroll_bottom(s_chat_list);
    if (bottom > 0) {
        lv_obj_scroll_by(s_chat_list, 0, -bottom, LV_ANIM_OFF);
    }
}

static void scroll_deferred_cb(lv_timer_t *timer)
{
    scroll_chat_to_bottom();
    s_scroll_bottom_timer = NULL;
    lv_timer_del(timer);
}

static void scroll_chat_to_bottom_deferred(void)
{
    if (!s_follow_bottom) {
        return;
    }

    scroll_chat_to_bottom();
    if (s_scroll_bottom_timer) {
        lv_timer_del(s_scroll_bottom_timer);
        s_scroll_bottom_timer = NULL;
    }
    s_scroll_bottom_timer = lv_timer_create(scroll_deferred_cb, 80, NULL);
}

static void chat_scroll_event_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);

    if (code == LV_EVENT_SCROLL_BEGIN) {
        if (s_scroll_bottom_timer) {
            lv_timer_del(s_scroll_bottom_timer);
            s_scroll_bottom_timer = NULL;
        }
    }

    if (code == LV_EVENT_SCROLL || code == LV_EVENT_SCROLL_END) {
        s_follow_bottom = (lv_obj_get_scroll_bottom(s_chat_list) < 24);
    }
}

static void flush_chat_display(void)
{
    if (!s_chat_list || !s_chat_content) {
        return;
    }

    lv_obj_update_layout(s_chat_content);
    lv_obj_invalidate(s_chat_content);
    lv_obj_invalidate(s_chat_list);

    lv_display_t *disp = lv_display_get_default();
    if (disp) {
        lv_obj_t *scr = lv_display_get_screen_active(disp);
        if (scr) {
            lv_obj_invalidate(scr);
        }
        /* Do not call lv_refr_now here — runs on LVGL task stack and overflows
         * when rendering image bubbles (nested refresh during ui_poll_cb). */
    }
    s_chat_needs_refr = false;
}

static void request_chat_refresh(void)
{
    s_chat_needs_refr = true;
}

static void finish_bubble_update(void)
{
    trim_chat_list();
    scroll_chat_to_bottom_deferred();
    request_chat_refresh();
}

static void add_bubble(const char *text, bool is_user, const chat_ui_event_t *img_evt)
{
    const bool has_img = img_evt && img_evt->has_image && img_evt->image_rgb565 &&
                         img_evt->image_w > 0 && img_evt->image_h > 0;
    if ((!text || text[0] == '\0') && !has_img) {
        return;
    }
    if (!text) {
        text = "";
    }

    ESP_LOGI(TAG, "Bubble %s: %.48s%s", is_user ? "user" : "bot", text,
             strlen(text) > 48 ? "..." : "");

    const lv_coord_t max_bubble_w = EXAMPLE_LCD_H_RES - 16;

    lv_obj_t *row = lv_obj_create(s_chat_content);
    lv_obj_remove_style_all(row);
    lv_obj_set_width(row, lv_pct(100));
    lv_obj_set_height(row, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_all(row, 2, 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(row, LV_OBJ_FLAG_SCROLL_CHAIN_VER);
    lv_obj_add_flag(row, LV_OBJ_FLAG_GESTURE_BUBBLE);

    lv_obj_t *bubble = lv_obj_create(row);
    lv_obj_set_width(bubble, max_bubble_w);
    lv_obj_set_height(bubble, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(bubble, 8, 0);
    lv_obj_set_style_pad_all(bubble, 6, 0);
    lv_obj_set_style_border_width(bubble, 0, 0);
    lv_obj_set_style_pad_row(bubble, 6, 0);
    lv_obj_clear_flag(bubble, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(bubble, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(bubble, LV_OBJ_FLAG_SCROLL_CHAIN_VER);
    lv_obj_add_flag(bubble, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_flag(bubble, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    lv_obj_set_flex_flow(bubble, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(bubble, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    if (is_user) {
        lv_obj_set_style_bg_color(bubble, lv_color_hex(0x2563EB), 0);
        lv_obj_set_style_bg_opa(bubble, LV_OPA_COVER, 0);
        lv_obj_align(bubble, LV_ALIGN_TOP_RIGHT, -4, 0);
    } else {
        lv_obj_set_style_bg_color(bubble, lv_color_hex(0x334155), 0);
        lv_obj_set_style_bg_opa(bubble, LV_OPA_COVER, 0);
        lv_obj_align(bubble, LV_ALIGN_TOP_LEFT, 4, 0);
    }

    lv_obj_t *label = lv_label_create(bubble);
    if (text[0] != '\0') {
        lv_label_set_text(label, text);
        lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
        lv_obj_set_width(label, max_bubble_w - 16);
        lv_obj_set_style_text_color(label, lv_color_hex(0xFFFFFF), 0);
        lv_obj_set_style_text_opa(label, LV_OPA_COVER, 0);
        if (s_font_cjk) {
            lv_obj_set_style_text_font(label, s_font_cjk, 0);
        }
    } else {
        lv_obj_add_flag(label, LV_OBJ_FLAG_HIDDEN);
    }

    if (has_img) {
        uint8_t *img_copy = heap_caps_malloc(img_evt->image_len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!img_copy) {
            img_copy = malloc(img_evt->image_len);
        }
        if (!img_copy) {
            ESP_LOGW(TAG, "Image alloc failed %u bytes", (unsigned)img_evt->image_len);
        } else {
            memcpy(img_copy, img_evt->image_rgb565, img_evt->image_len);
            lv_image_dsc_t *dsc = lv_malloc(sizeof(lv_image_dsc_t));
            if (!dsc) {
                free(img_copy);
                ESP_LOGW(TAG, "Image dsc alloc failed");
            } else {
                memset(dsc, 0, sizeof(*dsc));
                dsc->header.cf = LV_COLOR_FORMAT_RGB565;
                dsc->header.w = img_evt->image_w;
                dsc->header.h = img_evt->image_h;
                dsc->data_size = img_evt->image_len;
                dsc->data = img_copy;

                lv_obj_t *img = lv_image_create(bubble);
                lv_image_set_src(img, dsc);
                lv_coord_t max_img_w = max_bubble_w - 16;
                lv_coord_t disp_w = img_evt->image_w;
                lv_coord_t disp_h = img_evt->image_h;
                if (img_evt->image_w > max_img_w) {
                    uint32_t scale = (uint32_t)((max_img_w * 256) / img_evt->image_w);
                    lv_image_set_scale(img, scale);
                    disp_w = (img_evt->image_w * scale) / 256;
                    disp_h = (img_evt->image_h * scale) / 256;
                }
                lv_obj_set_size(img, disp_w, disp_h);
                lv_obj_set_user_data(img, dsc);
                ESP_LOGI(TAG, "Bubble image shown %ux%u", (unsigned)img_evt->image_w,
                         (unsigned)img_evt->image_h);
            }
        }
    }

    lv_obj_update_layout(bubble);
    lv_obj_update_layout(row);

    finish_bubble_update();
}

static void input_event_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_obj_t *ta = lv_event_get_target_obj(e);

    if (code == LV_EVENT_FOCUSED) {
        if (lv_indev_get_type(lv_indev_active()) != LV_INDEV_TYPE_KEYPAD) {
            lv_keyboard_set_textarea(s_kb, ta);
            lv_obj_clear_flag(s_kb, LV_OBJ_FLAG_HIDDEN);
            refresh_layout(true);
        }
    } else if (code == LV_EVENT_DEFOCUSED) {
        lv_keyboard_set_textarea(s_kb, NULL);
        lv_obj_add_flag(s_kb, LV_OBJ_FLAG_HIDDEN);
        refresh_layout(false);
    } else if (code == LV_EVENT_READY) {
        lv_obj_add_flag(s_kb, LV_OBJ_FLAG_HIDDEN);
        refresh_layout(false);
    }
}

static void send_btn_event_cb(lv_event_t *e)
{
    (void)e;
    if (s_busy || !Wireless_IsConnected()) {
        return;
    }

    const char *text = lv_textarea_get_text(s_input);
    if (!text || text[0] == '\0') {
        return;
    }

    chat_ui_event_t req = {0};
    req.is_user = true;
    Chat_TextCopyUtf8(req.text, text, sizeof(req.text));
    add_bubble(req.text, true, NULL);
    lv_textarea_set_text(s_input, "");
    lv_obj_add_flag(s_kb, LV_OBJ_FLAG_HIDDEN);
    refresh_layout(false);
    set_busy(true);
    add_bubble("思考中...", false, NULL);

    if (xQueueSend(s_req_queue, &req, 0) != pdPASS) {
        set_busy(false);
    }
}

static void chat_worker(void *arg)
{
    (void)arg;
    chat_ui_event_t req;

    while (1) {
        if (xQueueReceive(s_req_queue, &req, portMAX_DELAY) != pdTRUE) {
            continue;
        }

        chat_response_t resp;
        memset(&resp, 0, sizeof(resp));
        esp_err_t err = Chat_Client_Send(req.text, &resp);

        chat_ui_event_t evt = {0};
        evt.is_user = false;
        evt.ok = (err == ESP_OK && (resp.ok || resp.has_image));
        if (evt.ok) {
            Chat_TextCopyUtf8(evt.text, resp.reply, sizeof(evt.text));
            if (evt.text[0] == '\0' && resp.has_image) {
                strncpy(evt.text, "图片已生成", sizeof(evt.text) - 1);
            }
        } else if (resp.error[0]) {
            snprintf(evt.text, sizeof(evt.text), "Error: %s", resp.error);
        } else if (resp.reply[0]) {
            Chat_TextCopyUtf8(evt.text, resp.reply, sizeof(evt.text));
        } else {
            strncpy(evt.text, "Request failed", sizeof(evt.text) - 1);
        }

        if (resp.has_image) {
            evt.has_image = true;
            evt.image_w = resp.image_w;
            evt.image_h = resp.image_h;
            evt.image_len = resp.image_len;
            evt.image_rgb565 = resp.image_rgb565;
            resp.image_rgb565 = NULL;
        }

        xQueueSend(s_evt_queue, &evt, portMAX_DELAY);
        Chat_Client_FreeResponse(&resp);
    }
}

static void remove_last_bubble(void)
{
    int child_cnt = lv_obj_get_child_cnt(s_chat_content);
    if (child_cnt > 0) {
        lv_obj_del(lv_obj_get_child(s_chat_content, child_cnt - 1));
        scroll_chat_to_bottom_deferred();
        request_chat_refresh();
    }
}

static void ui_poll_cb(lv_timer_t *timer)
{
    (void)timer;

    char ip[16];
    Wireless_GetIp(ip, sizeof(ip));
    voice_chat_status_t voice;
    Voice_Chat_GetStatus(&voice);

    char status[64];
    if (voice.state == VOICE_CHAT_RECORDING) {
        snprintf(status, sizeof(status), "\xe5\xbd\x95\xe9\x9f\xb3 %u.%us | %s",
                 (unsigned)(voice.duration_ms / 1000),
                 (unsigned)((voice.duration_ms / 100) % 10),
                 ip);
    } else {
        snprintf(status, sizeof(status), "%s | %s", Wireless_GetStatusText(), ip);
    }
    if (strcmp(status, s_status_text) != 0) {
        strncpy(s_status_text, status, sizeof(s_status_text) - 1);
        s_status_text[sizeof(s_status_text) - 1] = '\0';
        lv_label_set_text(s_status_label, s_status_text);
    }

    if (voice.state == VOICE_CHAT_UPLOADING && !s_voice_pending_bubble) {
        set_busy(true);
        add_bubble("识别中...", false, NULL);
        s_voice_pending_bubble = true;
    }

    char asr_text[CHAT_MSG_MAX_LEN];
    if (Voice_Chat_WaitAsr(asr_text, sizeof(asr_text), 0)) {
        if (s_voice_pending_bubble) {
            remove_last_bubble();
            s_voice_pending_bubble = false;
        }
        add_bubble(asr_text, true, NULL);
        add_bubble("思考中...", false, NULL);
        s_voice_thinking_bubble = true;
    }

    chat_response_t voice_resp;
    if (Voice_Chat_WaitResult(&voice_resp, 0)) {
        if (s_voice_pending_bubble) {
            remove_last_bubble();
            s_voice_pending_bubble = false;
        }
        if (s_voice_thinking_bubble) {
            remove_last_bubble();
            s_voice_thinking_bubble = false;
        }
        chat_ui_event_t evt = {0};
        evt.ok = (voice_resp.ok || voice_resp.has_image);
        if (evt.ok) {
            Chat_TextCopyUtf8(evt.text, voice_resp.reply, sizeof(evt.text));
            if (evt.text[0] == '\0' && voice_resp.has_image) {
                strncpy(evt.text, "图片已生成", sizeof(evt.text) - 1);
            }
        } else if (voice_resp.error[0]) {
            snprintf(evt.text, sizeof(evt.text), "Error: %s", voice_resp.error);
        } else {
            strncpy(evt.text, "Voice request failed", sizeof(evt.text) - 1);
        }
        if (voice_resp.has_image) {
            evt.has_image = true;
            evt.image_w = voice_resp.image_w;
            evt.image_h = voice_resp.image_h;
            evt.image_len = voice_resp.image_len;
            evt.image_rgb565 = voice_resp.image_rgb565;
            voice_resp.image_rgb565 = NULL;
            ESP_LOGI(TAG, "Voice reply image %ux%u ptr=%p",
                     (unsigned)evt.image_w, (unsigned)evt.image_h, (void *)evt.image_rgb565);
        }
        add_bubble(evt.text, false, evt.has_image ? &evt : NULL);
        if (evt.image_rgb565) {
            free(evt.image_rgb565);
        }
        Chat_Client_FreeResponse(&voice_resp);
        set_busy(false);
    }

    chat_ui_event_t evt;
    if (s_evt_queue && xQueueReceive(s_evt_queue, &evt, 0) == pdTRUE) {
        remove_last_bubble();

        add_bubble(evt.text, false, evt.has_image ? &evt : NULL);
        if (evt.image_rgb565) {
            free(evt.image_rgb565);
        }
#if VOICE_TTS_ENABLE
        if (evt.ok && evt.text[0] != '\0') {
            Chat_TTS_PlayAsync(evt.text);
        }
#endif
        set_busy(false);
    }

    if (s_chat_needs_refr) {
        flush_chat_display();
        scroll_chat_to_bottom();
    }
}

void LVGL_Chat_Init(void)
{
    LV_FONT_DECLARE(lv_font_cn_36);
    s_font_cjk = &lv_font_cn_36;

    s_req_queue = xQueueCreate(2, sizeof(chat_ui_event_t));
    s_evt_queue = xQueueCreate(2, sizeof(chat_ui_event_t));
    if (!s_req_queue || !s_evt_queue) {
        ESP_LOGE(TAG, "UI queue create failed");
        return;
    }
    xTaskCreatePinnedToCore(chat_worker, "chat_worker", 6144, NULL, 4, NULL, 1);

    lv_obj_t *scr = lv_scr_act();
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x0F172A), 0);

    s_status_label = lv_label_create(scr);
    lv_label_set_text(s_status_label, "WiFi 初始化...");
    strncpy(s_status_text, "WiFi 初始化...", sizeof(s_status_text) - 1);
    s_status_text[sizeof(s_status_text) - 1] = '\0';
    lv_obj_set_style_text_color(s_status_label, lv_color_hex(0xE2E8F0), 0);
    lv_obj_set_style_text_opa(s_status_label, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(s_status_label, s_font_cjk, 0);
    lv_obj_set_width(s_status_label, EXAMPLE_LCD_H_RES - 8);
    lv_label_set_long_mode(s_status_label, LV_LABEL_LONG_CLIP);
    lv_obj_align(s_status_label, LV_ALIGN_TOP_MID, 0, 4);

    s_chat_list = lv_obj_create(scr);
    lv_obj_set_width(s_chat_list, EXAMPLE_LCD_H_RES);
    lv_obj_align(s_chat_list, LV_ALIGN_TOP_MID, 0, CHAT_TOP_Y);
    lv_obj_set_style_bg_color(s_chat_list, lv_color_hex(0x111827), 0);
    lv_obj_set_style_bg_opa(s_chat_list, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_chat_list, 0, 0);
    lv_obj_set_style_pad_all(s_chat_list, 4, 0);
    lv_obj_set_scrollbar_mode(s_chat_list, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_scroll_dir(s_chat_list, LV_DIR_VER);
    lv_obj_add_flag(s_chat_list, LV_OBJ_FLAG_SCROLL_MOMENTUM);
    lv_obj_clear_flag(s_chat_list, LV_OBJ_FLAG_SCROLL_ELASTIC);
    lv_obj_add_flag(s_chat_list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(s_chat_list, chat_scroll_event_cb, LV_EVENT_SCROLL_BEGIN, NULL);
    lv_obj_add_event_cb(s_chat_list, chat_scroll_event_cb, LV_EVENT_SCROLL, NULL);
    lv_obj_add_event_cb(s_chat_list, chat_scroll_event_cb, LV_EVENT_SCROLL_END, NULL);

    s_chat_content = lv_obj_create(s_chat_list);
    lv_obj_remove_style_all(s_chat_content);
    lv_obj_set_width(s_chat_content, EXAMPLE_LCD_H_RES - 8);
    lv_obj_set_height(s_chat_content, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_row(s_chat_content, 4, 0);
    lv_obj_set_flex_flow(s_chat_content, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_chat_content, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_clear_flag(s_chat_content, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(s_chat_content, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s_chat_content, LV_OBJ_FLAG_SCROLL_CHAIN_VER);
    lv_obj_add_flag(s_chat_content, LV_OBJ_FLAG_GESTURE_BUBBLE);

    s_input_row = lv_obj_create(scr);
    lv_obj_remove_style_all(s_input_row);
    lv_obj_set_size(s_input_row, EXAMPLE_LCD_H_RES, CHAT_INPUT_BAR_H);
    lv_obj_set_style_bg_color(s_input_row, lv_color_hex(0x111827), 0);
    lv_obj_set_style_bg_opa(s_input_row, LV_OPA_COVER, 0);

    s_input = lv_textarea_create(s_input_row);
    lv_obj_set_size(s_input, EXAMPLE_LCD_H_RES - 88, 66);
    lv_obj_align(s_input, LV_ALIGN_LEFT_MID, 2, 0);
    lv_textarea_set_one_line(s_input, true);
    lv_textarea_set_placeholder_text(s_input, "输入文字...");
    lv_obj_set_style_text_font(s_input, s_font_cjk, 0);
    lv_obj_add_event_cb(s_input, input_event_cb, LV_EVENT_ALL, NULL);

    s_send_btn = lv_btn_create(s_input_row);
    lv_obj_set_size(s_send_btn, 80, 66);
    lv_obj_align(s_send_btn, LV_ALIGN_RIGHT_MID, -2, 0);
    lv_obj_add_event_cb(s_send_btn, send_btn_event_cb, LV_EVENT_CLICKED, NULL);
    s_send_lbl = lv_label_create(s_send_btn);
    lv_label_set_text(s_send_lbl, "发送");
    lv_obj_center(s_send_lbl);

#if LV_USE_IME_PINYIN
    s_pinyin_ime = lv_ime_pinyin_create(scr);
    lv_obj_set_style_text_font(s_pinyin_ime, s_font_cjk, 0);
    s_kb = lv_keyboard_create(scr);
    lv_ime_pinyin_set_keyboard(s_pinyin_ime, s_kb);
    lv_obj_add_flag(s_kb, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_size(s_kb, EXAMPLE_LCD_H_RES, CHAT_KB_H);
    lv_obj_align(s_kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_t *cand = lv_ime_pinyin_get_cand_panel(s_pinyin_ime);
    lv_obj_set_size(cand, EXAMPLE_LCD_H_RES, CHAT_CAND_H);
    lv_obj_align(cand, LV_ALIGN_BOTTOM_MID, 0, -CHAT_KB_H);
#else
    s_kb = lv_keyboard_create(scr);
    lv_obj_add_flag(s_kb, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_size(s_kb, EXAMPLE_LCD_H_RES, CHAT_KB_H);
    lv_obj_align(s_kb, LV_ALIGN_BOTTOM_MID, 0, 0);
#endif

    apply_input_styles();

    add_bubble("按住 BOOT 说话", false, NULL);
    add_bubble("说「画一张猫」可生成图片", false, NULL);
    add_bubble("Mac 启动 proxy:8765", false, NULL);
    refresh_layout(false);
    lv_obj_move_foreground(s_input_row);
    lv_obj_move_foreground(s_kb);
    lv_obj_move_foreground(s_status_label);
    s_ui_ready = true;
    s_chat_needs_refr = true;
    lv_timer_create(ui_poll_cb, 100, NULL);
}
