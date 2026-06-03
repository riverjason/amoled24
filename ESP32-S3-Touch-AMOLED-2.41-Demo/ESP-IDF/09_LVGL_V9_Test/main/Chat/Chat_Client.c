#include "Chat_Client.h"

#include "wifi_config.h"

#include "cJSON.h"
#include "esp_http_client.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mbedtls/base64.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static const char *TAG = "Chat_Client";

#define HTTP_RESP_BUF_SIZE      131072

void Chat_TextCopyUtf8(char *dst, const char *src, size_t dst_size)
{
    if (!dst || dst_size == 0) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }

    size_t di = 0;
    size_t si = 0;
    while (src[si] != '\0' && di + 1 < dst_size) {
        unsigned char lead = (unsigned char)src[si];
        size_t char_len = 1;
        if (lead >= 0xF0) {
            char_len = 4;
        } else if (lead >= 0xE0) {
            char_len = 3;
        } else if (lead >= 0xC0) {
            char_len = 2;
        }

        if (di + char_len >= dst_size) {
            break;
        }

        for (size_t k = 0; k < char_len; k++) {
            if (src[si] == '\0') {
                dst[di] = '\0';
                return;
            }
            dst[di++] = src[si++];
        }
    }
    dst[di] = '\0';
}

static char *s_http_buf = NULL;
static int s_http_len = 0;
static SemaphoreHandle_t s_http_mutex = NULL;

static esp_err_t http_event_handler(esp_http_client_event_t *evt)
{
    if (evt->event_id == HTTP_EVENT_ON_DATA && evt->data_len > 0) {
        if (s_http_len + evt->data_len < HTTP_RESP_BUF_SIZE - 1) {
            memcpy(s_http_buf + s_http_len, evt->data, evt->data_len);
            s_http_len += evt->data_len;
            s_http_buf[s_http_len] = '\0';
        } else {
            ESP_LOGW(TAG, "HTTP response truncated (%d+%d)", s_http_len, evt->data_len);
        }
    }
    return ESP_OK;
}

void Chat_Client_Init(void)
{
    if (!s_http_buf) {
        s_http_buf = heap_caps_malloc(HTTP_RESP_BUF_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!s_http_buf) {
            s_http_buf = malloc(HTTP_RESP_BUF_SIZE);
        }
    }
    if (!s_http_mutex) {
        s_http_mutex = xSemaphoreCreateMutex();
    }
}

esp_err_t Chat_Client_Ping(void)
{
    char url[96];
    snprintf(url, sizeof(url), "http://%s:%d/health", CHAT_PROXY_HOST, CHAT_PROXY_PORT);

    if (!s_http_mutex || xSemaphoreTake(s_http_mutex, pdMS_TO_TICKS(5000)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    s_http_len = 0;
    s_http_buf[0] = '\0';

    esp_http_client_config_t config = {
        .url = url,
        .method = HTTP_METHOD_GET,
        .timeout_ms = 10000,
        .buffer_size = 2048,
        .event_handler = http_event_handler,
    };

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) {
        xSemaphoreGive(s_http_mutex);
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    xSemaphoreGive(s_http_mutex);

    ESP_LOGI(TAG, "Ping %s err=%s status=%d", url, esp_err_to_name(err), status);
    return (err == ESP_OK && status == 200) ? ESP_OK : ESP_FAIL;
}

void Chat_Client_FreeResponse(chat_response_t *response)
{
    if (!response) {
        return;
    }
    if (response->image_rgb565) {
        free(response->image_rgb565);
        response->image_rgb565 = NULL;
    }
    response->image_len = 0;
    response->has_image = false;
    if (response->tts_pcm) {
        free(response->tts_pcm);
        response->tts_pcm = NULL;
    }
    response->tts_sample_count = 0;
    response->tts_sample_rate = 0;
    response->has_tts = false;
}

static const char *json_find_string_value(const char *json, const char *key, size_t *val_len)
{
    if (!json || !key || !val_len) {
        return NULL;
    }

    char keypat[64];
    snprintf(keypat, sizeof(keypat), "\"%s\"", key);
    const char *field = strstr(json, keypat);
    if (!field) {
        return NULL;
    }

    const char *colon = strchr(field + strlen(keypat), ':');
    if (!colon) {
        return NULL;
    }

    const char *p = colon + 1;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') {
        p++;
    }
    if (*p != '"') {
        return NULL;
    }
    p++;

    const char *start = p;
    while (*p && *p != '"') {
        p++;
    }
    if (*p != '"') {
        return NULL;
    }

    *val_len = (size_t)(p - start);
    return start;
}

static bool decode_rgb565_b64(const char *b64, size_t b64_len, chat_response_t *response)
{
    if (!b64 || b64_len == 0 || !response) {
        return false;
    }

    size_t olen = 0;
    size_t max_out = (b64_len / 4 + 1) * 3;
    uint8_t *decoded = heap_caps_malloc(max_out, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!decoded) {
        decoded = malloc(max_out);
    }
    if (!decoded) {
        return false;
    }

    int ret = mbedtls_base64_decode(decoded, max_out, &olen, (const unsigned char *)b64, b64_len);
    if (ret != 0 || olen < 4) {
        free(decoded);
        return false;
    }

    response->image_w = (uint16_t)(decoded[0] << 8 | decoded[1]);
    response->image_h = (uint16_t)(decoded[2] << 8 | decoded[3]);
    size_t payload = olen - 4;
    size_t expected = (size_t)response->image_w * response->image_h * 2;

    if (response->image_w == 0 || response->image_h == 0 || expected == 0 || payload != expected) {
        ESP_LOGW(TAG, "Image size mismatch w=%u h=%u payload=%u expected=%u",
                 (unsigned)response->image_w, (unsigned)response->image_h,
                 (unsigned)payload, (unsigned)expected);
        free(decoded);
        return false;
    }

    uint8_t *pixels = heap_caps_malloc(payload, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!pixels) {
        pixels = malloc(payload);
    }
    if (!pixels) {
        free(decoded);
        return false;
    }

    memcpy(pixels, decoded + 4, payload);
    free(decoded);

    for (size_t i = 0; i + 1 < payload; i += 2) {
        uint8_t tmp = pixels[i];
        pixels[i] = pixels[i + 1];
        pixels[i + 1] = tmp;
    }

    response->image_rgb565 = pixels;
    response->image_len = payload;
    response->has_image = true;
    return true;
}

static void remove_json_string_field(char *json, const char *key)
{
    char keypat[64];
    snprintf(keypat, sizeof(keypat), "\"%s\"", key);
    char *field = strstr(json, keypat);
    if (!field) {
        return;
    }

    char *before = field;
    if (before > json && before[-1] == ',') {
        before--;
    }

    char *colon = strchr(field, ':');
    if (!colon) {
        return;
    }
    char *val = colon + 1;
    while (*val == ' ' || *val == '\t' || *val == '\n' || *val == '\r') {
        val++;
    }
    if (*val != '"') {
        return;
    }
    val++;
    while (*val && *val != '"') {
        val++;
    }
    if (*val != '"') {
        return;
    }
    val++;
    while (*val == ' ' || *val == '\t' || *val == '\n' || *val == '\r') {
        val++;
    }
    if (*val == ',') {
        val++;
    }

    memmove(before, val, strlen(val) + 1);
}

static void parse_response(char *json, chat_response_t *response)
{
    if (!json || !response) {
        return;
    }

    size_t img_len = 0;
    const char *img_b64 = json_find_string_value(json, "image_rgb565_b64", &img_len);
    if (img_b64 && img_len > 0) {
        if (decode_rgb565_b64(img_b64, img_len, response)) {
            ESP_LOGI(TAG, "Image decoded %ux%u", (unsigned)response->image_w,
                     (unsigned)response->image_h);
        } else {
            ESP_LOGW(TAG, "Image decode failed b64_len=%u", (unsigned)img_len);
        }
        remove_json_string_field(json, "image_rgb565_b64");
    }

    cJSON *root = cJSON_Parse(json);
    if (!root) {
        snprintf(response->error, sizeof(response->error), "Bad JSON");
        if (response->has_image) {
            response->ok = true;
        }
        return;
    }

    cJSON *ok = cJSON_GetObjectItem(root, "ok");
    response->ok = cJSON_IsTrue(ok);

    cJSON *reply = cJSON_GetObjectItem(root, "reply");
    if (cJSON_IsString(reply) && reply->valuestring) {
        Chat_TextCopyUtf8(response->reply, reply->valuestring, sizeof(response->reply));
    }

    cJSON *asr = cJSON_GetObjectItem(root, "asr_text");
    if (cJSON_IsString(asr) && asr->valuestring) {
        Chat_TextCopyUtf8(response->asr_text, asr->valuestring, sizeof(response->asr_text));
    }

    cJSON *err = cJSON_GetObjectItem(root, "error");
    if (cJSON_IsString(err) && err->valuestring) {
        strncpy(response->error, err->valuestring, sizeof(response->error) - 1);
    }

    cJSON_Delete(root);

    if (response->has_image && !response->ok && response->reply[0] == '\0') {
        strncpy(response->reply, "图片已生成", sizeof(response->reply) - 1);
    }
    if (response->has_image) {
        response->ok = true;
    }
}

static bool response_success(const chat_response_t *response)
{
    return response && (response->ok || response->has_image);
}

static esp_err_t http_post_json(const char *path, const char *post_data, chat_response_t *response, int timeout_ms)
{
    char url[96];
    snprintf(url, sizeof(url), "http://%s:%d%s", CHAT_PROXY_HOST, CHAT_PROXY_PORT, path);

    if (!s_http_mutex || xSemaphoreTake(s_http_mutex, pdMS_TO_TICKS(5000)) != pdTRUE) {
        snprintf(response->error, sizeof(response->error), "HTTP busy");
        return ESP_ERR_TIMEOUT;
    }

    s_http_len = 0;
    s_http_buf[0] = '\0';

    esp_http_client_config_t config = {
        .url = url,
        .method = HTTP_METHOD_POST,
        .timeout_ms = timeout_ms,
        .buffer_size = 4096,
        .buffer_size_tx = 4096,
        .event_handler = http_event_handler,
    };

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) {
        xSemaphoreGive(s_http_mutex);
        return ESP_ERR_NO_MEM;
    }

    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_post_field(client, post_data, (int)strlen(post_data));
    ESP_LOGI(TAG, "POST %s len=%u", url, (unsigned)strlen(post_data));

    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    xSemaphoreGive(s_http_mutex);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "POST %s failed: %s", path, esp_err_to_name(err));
        snprintf(response->error, sizeof(response->error), "HTTP err");
        return err;
    }
    if (status != 200) {
        snprintf(response->error, sizeof(response->error), "HTTP %d", status);
        return ESP_FAIL;
    }

    parse_response(s_http_buf, response);
    ESP_LOGI(TAG, "HTTP resp %d bytes ok=%d has_image=%d", s_http_len,
             response->ok ? 1 : 0, response->has_image ? 1 : 0);
    return response_success(response) ? ESP_OK : ESP_FAIL;
}

esp_err_t Chat_Client_Send(const char *message, chat_response_t *response)
{
    if (!message || !response || message[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }

    memset(response, 0, sizeof(*response));

    cJSON *body = cJSON_CreateObject();
    cJSON_AddStringToObject(body, "message", message);
    char *post_data = cJSON_PrintUnformatted(body);
    cJSON_Delete(body);
    if (!post_data) {
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = http_post_json(CHAT_PROXY_PATH, post_data, response, 120000);
    free(post_data);
    return err;
}

esp_err_t Chat_Client_SendVoiceAsr(const int16_t *samples, size_t sample_count, uint32_t sample_rate,
                                   chat_response_t *response)
{
    if (!samples || !response || sample_count == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    memset(response, 0, sizeof(*response));

    const size_t pcm_bytes = sample_count * sizeof(int16_t);
    char url[96];
    snprintf(url, sizeof(url), "http://%s:%d%s", CHAT_PROXY_HOST, CHAT_PROXY_PORT, CHAT_VOICE_ASR_PATH);

    char sr_hdr[12];
    char sc_hdr[12];
    snprintf(sr_hdr, sizeof(sr_hdr), "%u", (unsigned)sample_rate);
    snprintf(sc_hdr, sizeof(sc_hdr), "%u", (unsigned)sample_count);

    if (!s_http_mutex || xSemaphoreTake(s_http_mutex, pdMS_TO_TICKS(5000)) != pdTRUE) {
        snprintf(response->error, sizeof(response->error), "HTTP busy");
        return ESP_ERR_TIMEOUT;
    }

    s_http_len = 0;
    s_http_buf[0] = '\0';

    esp_http_client_config_t config = {
        .url = url,
        .method = HTTP_METHOD_POST,
        .timeout_ms = 60000,
        .buffer_size = 4096,
        .buffer_size_tx = 4096,
        .event_handler = http_event_handler,
    };

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) {
        xSemaphoreGive(s_http_mutex);
        return ESP_ERR_NO_MEM;
    }

    esp_http_client_set_header(client, "Content-Type", "application/octet-stream");
    esp_http_client_set_header(client, "X-Sample-Rate", sr_hdr);
    esp_http_client_set_header(client, "X-Sample-Count", sc_hdr);
    esp_http_client_set_post_field(client, (const char *)samples, (int)pcm_bytes);

    ESP_LOGI(TAG, "POST %s pcm=%u bytes (%u samples)", url, (unsigned)pcm_bytes, (unsigned)sample_count);

    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    xSemaphoreGive(s_http_mutex);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ASR POST failed: %s", esp_err_to_name(err));
        snprintf(response->error, sizeof(response->error), "HTTP err");
        return err;
    }
    if (status != 200) {
        ESP_LOGE(TAG, "ASR POST HTTP %d", status);
        snprintf(response->error, sizeof(response->error), "HTTP %d", status);
        return ESP_FAIL;
    }

    parse_response(s_http_buf, response);
    ESP_LOGI(TAG, "ASR ok=%d text=%.32s", response->ok ? 1 : 0, response->asr_text);
    return response_success(response) ? ESP_OK : ESP_FAIL;
}

esp_err_t Chat_Client_SendVoice(const int16_t *samples, size_t sample_count, uint32_t sample_rate,
                                chat_response_t *response)
{
    if (!samples || !response || sample_count == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    memset(response, 0, sizeof(*response));

    const size_t pcm_bytes = sample_count * sizeof(int16_t);
    char url[96];
    snprintf(url, sizeof(url), "http://%s:%d%s", CHAT_PROXY_HOST, CHAT_PROXY_PORT, CHAT_VOICE_PCM_PATH);

    char sr_hdr[12];
    char sc_hdr[12];
    snprintf(sr_hdr, sizeof(sr_hdr), "%u", (unsigned)sample_rate);
    snprintf(sc_hdr, sizeof(sc_hdr), "%u", (unsigned)sample_count);

    if (!s_http_mutex || xSemaphoreTake(s_http_mutex, pdMS_TO_TICKS(5000)) != pdTRUE) {
        snprintf(response->error, sizeof(response->error), "HTTP busy");
        return ESP_ERR_TIMEOUT;
    }

    s_http_len = 0;
    s_http_buf[0] = '\0';

    esp_http_client_config_t config = {
        .url = url,
        .method = HTTP_METHOD_POST,
        .timeout_ms = 90000,
        .buffer_size = 4096,
        .buffer_size_tx = 4096,
        .event_handler = http_event_handler,
    };

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) {
        xSemaphoreGive(s_http_mutex);
        return ESP_ERR_NO_MEM;
    }

    esp_http_client_set_header(client, "Content-Type", "application/octet-stream");
    esp_http_client_set_header(client, "X-Sample-Rate", sr_hdr);
    esp_http_client_set_header(client, "X-Sample-Count", sc_hdr);
    esp_http_client_set_post_field(client, (const char *)samples, (int)pcm_bytes);

    ESP_LOGI(TAG, "POST %s pcm=%u bytes (%u samples)", url, (unsigned)pcm_bytes, (unsigned)sample_count);

    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    xSemaphoreGive(s_http_mutex);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Voice POST failed: %s", esp_err_to_name(err));
        snprintf(response->error, sizeof(response->error), "HTTP err");
        return err;
    }
    if (status != 200) {
        ESP_LOGE(TAG, "Voice POST HTTP %d", status);
        snprintf(response->error, sizeof(response->error), "HTTP %d", status);
        return ESP_FAIL;
    }

    parse_response(s_http_buf, response);
    ESP_LOGI(TAG, "Voice reply ok=%d asr=%.32s", response->ok ? 1 : 0, response->asr_text);
    return response_success(response) ? ESP_OK : ESP_FAIL;
}

typedef struct {
    uint8_t *buf;
    size_t cap;
    size_t len;
    uint32_t sample_rate;
    size_t sample_count;
} tts_download_t;

static esp_err_t tts_http_event_handler(esp_http_client_event_t *evt)
{
    tts_download_t *dl = (tts_download_t *)evt->user_data;
    if (!dl) {
        return ESP_OK;
    }

    if (evt->event_id == HTTP_EVENT_ON_HEADER && evt->header_key && evt->header_value) {
        if (strcasecmp(evt->header_key, "X-Sample-Rate") == 0) {
            dl->sample_rate = (uint32_t)atoi(evt->header_value);
        } else if (strcasecmp(evt->header_key, "X-Sample-Count") == 0) {
            dl->sample_count = (size_t)atoi(evt->header_value);
        }
    }

    if (evt->event_id == HTTP_EVENT_ON_DATA && evt->data_len > 0) {
        if (dl->len + evt->data_len <= dl->cap) {
            memcpy(dl->buf + dl->len, evt->data, evt->data_len);
            dl->len += evt->data_len;
        } else {
            ESP_LOGW(TAG, "TTS response truncated (%u+%d)", (unsigned)dl->len, evt->data_len);
        }
    }
    return ESP_OK;
}

esp_err_t Chat_Client_FetchTts(const char *text, int16_t **pcm_out, size_t *sample_count,
                               uint32_t *sample_rate)
{
    if (!text || text[0] == '\0' || !pcm_out || !sample_count || !sample_rate) {
        return ESP_ERR_INVALID_ARG;
    }

    *pcm_out = NULL;
    *sample_count = 0;
    *sample_rate = 0;

    cJSON *body = cJSON_CreateObject();
    cJSON_AddStringToObject(body, "text", text);
    char *post_data = cJSON_PrintUnformatted(body);
    cJSON_Delete(body);
    if (!post_data) {
        return ESP_ERR_NO_MEM;
    }

    uint8_t *tts_buf = heap_caps_malloc(CHAT_TTS_MAX_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!tts_buf) {
        tts_buf = malloc(CHAT_TTS_MAX_BYTES);
    }
    if (!tts_buf) {
        free(post_data);
        return ESP_ERR_NO_MEM;
    }

    tts_download_t dl = {
        .buf = tts_buf,
        .cap = CHAT_TTS_MAX_BYTES,
        .len = 0,
        .sample_rate = 24000,
        .sample_count = 0,
    };

    char url[96];
    snprintf(url, sizeof(url), "http://%s:%d%s", CHAT_PROXY_HOST, CHAT_PROXY_PORT, CHAT_TTS_PATH);

    if (!s_http_mutex || xSemaphoreTake(s_http_mutex, pdMS_TO_TICKS(60000)) != pdTRUE) {
        free(tts_buf);
        free(post_data);
        return ESP_ERR_TIMEOUT;
    }

    esp_http_client_config_t config = {
        .url = url,
        .method = HTTP_METHOD_POST,
        .timeout_ms = 60000,
        .buffer_size = 4096,
        .buffer_size_tx = 4096,
        .event_handler = tts_http_event_handler,
        .user_data = &dl,
    };

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) {
        xSemaphoreGive(s_http_mutex);
        free(tts_buf);
        free(post_data);
        return ESP_ERR_NO_MEM;
    }

    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_post_field(client, post_data, (int)strlen(post_data));
    ESP_LOGI(TAG, "POST %s text=%.32s", url, text);

    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    xSemaphoreGive(s_http_mutex);
    free(post_data);

    if (err != ESP_OK || status != 200) {
        ESP_LOGW(TAG, "TTS fetch failed err=%s status=%d", esp_err_to_name(err), status);
        free(tts_buf);
        return (err != ESP_OK) ? err : ESP_FAIL;
    }

    if (dl.len < 2) {
        free(tts_buf);
        return ESP_FAIL;
    }

    size_t count = dl.sample_count;
    if (count == 0) {
        count = dl.len / sizeof(int16_t);
    }
    if (count == 0 || count * sizeof(int16_t) > dl.len) {
        free(tts_buf);
        return ESP_FAIL;
    }

    *pcm_out = (int16_t *)tts_buf;
    *sample_count = count;
    *sample_rate = dl.sample_rate ? dl.sample_rate : 24000;
    ESP_LOGI(TAG, "TTS pcm %u samples @ %u Hz", (unsigned)count, (unsigned)*sample_rate);
    return ESP_OK;
}
