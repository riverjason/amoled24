#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

extern bool Scan_finish;
extern uint16_t WIFI_NUM;
extern uint16_t BLE_NUM;

void Wireless_Init(void);
bool Wireless_IsConnected(void);
esp_err_t Wireless_GetIp(char *buf, size_t len);
const char *Wireless_GetStatusText(void);
