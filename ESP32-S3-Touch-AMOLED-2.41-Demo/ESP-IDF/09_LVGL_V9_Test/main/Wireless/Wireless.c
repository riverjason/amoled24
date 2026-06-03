#include "Wireless.h"

#include "Chat_Client.h"
#include "wifi_config.h"

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#include <stdio.h>
#include <string.h>

static const char *TAG = "Wireless";

#define WIFI_CONNECTED_BIT BIT0
#define WIFI_FAIL_BIT      BIT1

bool Scan_finish = false;
uint16_t WIFI_NUM = 0;
uint16_t BLE_NUM = 0;

static EventGroupHandle_t s_wifi_event_group;
static bool s_wifi_initialized = false;
static bool s_connected = false;
static char s_status_text[48] = "WiFi init";
static char s_ip_str[16] = "0.0.0.0";
static int s_retry_count = 0;

static void proxy_ping_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(800));
    esp_err_t ping = Chat_Client_Ping();
#if VOICE_CONNECT_TEST_ON_BOOT
    if (ping == ESP_OK) {
        static int16_t silence[3200];
        memset(silence, 0, sizeof(silence));
        chat_response_t resp;
        memset(&resp, 0, sizeof(resp));
        esp_err_t err = Chat_Client_SendVoice(silence, 3200, 16000, &resp);
        ESP_LOGI(TAG, "Voice self-test err=%s ok=%d reply=%.48s",
                 esp_err_to_name(err), resp.ok ? 1 : 0, resp.reply);
        Chat_Client_FreeResponse(&resp);
    }
#endif
    vTaskDelete(NULL);
}

static void wifi_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data)
{
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
        snprintf(s_status_text, sizeof(s_status_text), "Connecting...");
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *disc = (wifi_event_sta_disconnected_t *)event_data;
        s_connected = false;
        snprintf(s_ip_str, sizeof(s_ip_str), "0.0.0.0");
        ESP_LOGW(TAG, "WiFi disconnected, reason=%d", disc ? (int)disc->reason : -1);
        if (s_retry_count < 15) {
            esp_wifi_connect();
            s_retry_count++;
            snprintf(s_status_text, sizeof(s_status_text), "Retry %d", s_retry_count);
        } else {
            xEventGroupSetBits(s_wifi_event_group, WIFI_FAIL_BIT);
            snprintf(s_status_text, sizeof(s_status_text), "WiFi failed");
        }
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
        snprintf(s_ip_str, sizeof(s_ip_str), IPSTR, IP2STR(&event->ip_info.ip));
        s_retry_count = 0;
        s_connected = true;
        snprintf(s_status_text, sizeof(s_status_text), "Online");
        xEventGroupSetBits(s_wifi_event_group, WIFI_CONNECTED_BIT);
        ESP_LOGI(TAG, "Got IP: %s", s_ip_str);
        xTaskCreate(proxy_ping_task, "proxy_ping", 4096, NULL, 3, NULL);
    }
}

void Wireless_Init(void)
{
    if (s_wifi_initialized) {
        return;
    }

    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "NVS init failed: %s", esp_err_to_name(ret));
        snprintf(s_status_text, sizeof(s_status_text), "NVS err");
        return;
    }

    s_wifi_event_group = xEventGroupCreate();
    if (!s_wifi_event_group) {
        ESP_LOGE(TAG, "Event group create failed");
        snprintf(s_status_text, sizeof(s_status_text), "WiFi no mem");
        return;
    }

    ret = esp_netif_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Netif init failed: %s", esp_err_to_name(ret));
        snprintf(s_status_text, sizeof(s_status_text), "Netif err");
        return;
    }

    ret = esp_event_loop_create_default();
    if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "Event loop failed: %s", esp_err_to_name(ret));
        snprintf(s_status_text, sizeof(s_status_text), "Event err");
        return;
    }

    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ret = esp_wifi_init(&cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "WiFi init failed: %s", esp_err_to_name(ret));
        snprintf(s_status_text, sizeof(s_status_text), "WiFi no mem");
        return;
    }

    ret = esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL, NULL);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "WiFi handler register failed: %s", esp_err_to_name(ret));
        return;
    }

    ret = esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL, NULL);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "IP handler register failed: %s", esp_err_to_name(ret));
        return;
    }

    wifi_config_t wifi_config = {0};
    strncpy((char *)wifi_config.sta.ssid, WIFI_SSID, sizeof(wifi_config.sta.ssid) - 1);
    strncpy((char *)wifi_config.sta.password, WIFI_PASSWORD, sizeof(wifi_config.sta.password) - 1);
    wifi_config.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;

    if (esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK ||
        esp_wifi_set_config(WIFI_IF_STA, &wifi_config) != ESP_OK ||
        esp_wifi_start() != ESP_OK) {
        ESP_LOGE(TAG, "WiFi start failed");
        snprintf(s_status_text, sizeof(s_status_text), "WiFi start err");
        return;
    }

    ESP_LOGI(TAG, "Connecting to %s", WIFI_SSID);
    Scan_finish = true;
    s_wifi_initialized = true;
}

bool Wireless_IsConnected(void)
{
    return s_connected;
}

esp_err_t Wireless_GetIp(char *buf, size_t len)
{
    if (!buf || len == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    if (s_connected) {
        esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
        if (netif) {
            esp_netif_ip_info_t ip_info;
            if (esp_netif_get_ip_info(netif, &ip_info) == ESP_OK && ip_info.ip.addr != 0) {
                snprintf(buf, len, IPSTR, IP2STR(&ip_info.ip));
                return ESP_OK;
            }
        }
    }

    strncpy(buf, s_ip_str, len - 1);
    buf[len - 1] = '\0';
    return ESP_OK;
}

const char *Wireless_GetStatusText(void)
{
    return s_status_text;
}
