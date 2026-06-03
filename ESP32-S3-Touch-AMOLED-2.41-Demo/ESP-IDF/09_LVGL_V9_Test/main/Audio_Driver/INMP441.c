#include "INMP441.h"

#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "INMP441";

static i2s_chan_handle_t s_mic_tx_chan;
static i2s_chan_handle_t s_mic_rx_chan;
static bool s_mic_ready = false;

static int16_t convert_raw(int32_t raw)
{
    int32_t sample = (raw >> 14) * MIC_GAIN;
    if (sample > 32767) {
        sample = 32767;
    } else if (sample < -32768) {
        sample = -32768;
    }
    return (int16_t)sample;
}

static esp_err_t mic_apply_config(void)
{
    i2s_std_config_t tx_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(MIC_SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIP_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = MIC_I2S_BCLK,
            .ws = MIC_I2S_WS,
            .dout = I2S_GPIO_UNUSED,
            .din = I2S_GPIO_UNUSED,
            .invert_flags = { .mclk_inv = false, .bclk_inv = false, .ws_inv = false },
        },
    };

    i2s_std_config_t rx_cfg = tx_cfg;
    rx_cfg.gpio_cfg.din = MIC_I2S_DIN;

    esp_err_t ret = i2s_channel_init_std_mode(s_mic_tx_chan, &tx_cfg);
    if (ret != ESP_OK) {
        return ret;
    }
    return i2s_channel_init_std_mode(s_mic_rx_chan, &rx_cfg);
}

esp_err_t INMP441_Init(void)
{
    if (s_mic_ready) {
        return ESP_OK;
    }

    gpio_reset_pin(MIC_I2S_BCLK);
    gpio_reset_pin(MIC_I2S_WS);
    gpio_reset_pin(MIC_I2S_DIN);

    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_cfg.dma_desc_num = 2;
    chan_cfg.dma_frame_num = 64;
    chan_cfg.auto_clear = true;

    esp_err_t ret = i2s_new_channel(&chan_cfg, &s_mic_tx_chan, &s_mic_rx_chan);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "i2s_new_channel failed: %s", esp_err_to_name(ret));
        return ret;
    }

    ret = mic_apply_config();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "i2s init failed: %s", esp_err_to_name(ret));
        i2s_del_channel(s_mic_tx_chan);
        i2s_del_channel(s_mic_rx_chan);
        s_mic_tx_chan = NULL;
        s_mic_rx_chan = NULL;
        return ret;
    }

    ret = i2s_channel_enable(s_mic_tx_chan);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "tx enable failed: %s", esp_err_to_name(ret));
        goto fail;
    }

    ret = i2s_channel_enable(s_mic_rx_chan);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "rx enable failed: %s", esp_err_to_name(ret));
        goto fail;
    }

    s_mic_ready = true;
    INMP441_Flush();
    ESP_LOGI(TAG, "Ready %u Hz, expect BCLK~1.024MHz WS~16kHz", (unsigned)MIC_SAMPLE_RATE);
    ESP_LOGI(TAG, "Pins BCLK=%d WS=%d SD=%d", MIC_I2S_BCLK, MIC_I2S_WS, MIC_I2S_DIN);
    return ESP_OK;

fail:
    i2s_del_channel(s_mic_tx_chan);
    i2s_del_channel(s_mic_rx_chan);
    s_mic_tx_chan = NULL;
    s_mic_rx_chan = NULL;
    return ret;
}

void INMP441_Flush(void)
{
    if (!s_mic_ready) {
        return;
    }

    int32_t dummy[256];
    size_t bytes_read = 0;
    for (int i = 0; i < 12; i++) {
        i2s_channel_read(s_mic_rx_chan, dummy, sizeof(dummy), &bytes_read, pdMS_TO_TICKS(50));
    }
}

void INMP441_Pause(void)
{
    if (!s_mic_ready || !s_mic_rx_chan) {
        return;
    }
    i2s_channel_disable(s_mic_rx_chan);
}

void INMP441_Resume(void)
{
    if (!s_mic_ready || !s_mic_rx_chan) {
        return;
    }
    if (i2s_channel_enable(s_mic_rx_chan) == ESP_OK) {
        INMP441_Flush();
    }
}

static int32_t raw_peak_from_buffer(const int32_t *raw, size_t frame_count)
{
    int32_t peak = 0;
    for (size_t j = 0; j < frame_count; j++) {
        int32_t lv = raw[j * 2];
        int32_t rv = raw[j * 2 + 1];
        int32_t la = lv >= 0 ? lv : -lv;
        int32_t ra = rv >= 0 ? rv : -rv;
        if (la > peak) {
            peak = la;
        }
        if (ra > peak) {
            peak = ra;
        }
    }
    return peak;
}

bool INMP441_SelfTest(uint32_t *raw_peak)
{
    if (!s_mic_ready) {
        return false;
    }

    int32_t raw[256];
    int32_t peak = 0;
    for (int i = 0; i < 15; i++) {
        size_t bytes_read = 0;
        esp_err_t ret = i2s_channel_read(
            s_mic_rx_chan, raw, sizeof(raw), &bytes_read, pdMS_TO_TICKS(100));
        if (ret != ESP_OK || bytes_read == 0) {
            continue;
        }
        size_t frames = bytes_read / (2 * sizeof(int32_t));
        int32_t chunk_peak = raw_peak_from_buffer(raw, frames);
        if (chunk_peak > peak) {
            peak = chunk_peak;
        }
    }

    if (raw_peak) {
        *raw_peak = (uint32_t)peak;
    }
    ESP_LOGI(TAG, "Self-test raw peak=%ld", (long)peak);
    return peak > 500;
}

esp_err_t INMP441_Read(int16_t *samples, size_t max_samples, size_t *samples_read, uint32_t timeout_ms)
{
    if (!s_mic_ready || !samples || !samples_read || max_samples == 0) {
        return ESP_ERR_INVALID_STATE;
    }

    int32_t raw[512];
    size_t total = 0;

    while (total < max_samples) {
        size_t frames_needed = max_samples - total;
        if (frames_needed > (sizeof(raw) / sizeof(raw[0]) / 2)) {
            frames_needed = sizeof(raw) / sizeof(raw[0]) / 2;
        }

        size_t bytes_read = 0;
        esp_err_t ret = i2s_channel_read(
            s_mic_rx_chan,
            raw,
            frames_needed * 2 * sizeof(int32_t),
            &bytes_read,
            pdMS_TO_TICKS(timeout_ms));
        if (ret != ESP_OK) {
            *samples_read = total;
            return total > 0 ? ESP_OK : ret;
        }

        size_t frame_count = bytes_read / (2 * sizeof(int32_t));
        for (size_t i = 0; i < frame_count && total < max_samples; i++) {
            int32_t left = raw[i * 2];
            int32_t right = raw[i * 2 + 1];
            int32_t al = left >= 0 ? left : -left;
            int32_t ar = right >= 0 ? right : -right;
            samples[total++] = convert_raw(al >= ar ? left : right);
        }

        if (frame_count == 0) {
            break;
        }
    }

    *samples_read = total;
    return ESP_OK;
}

uint16_t INMP441_PeakLevel(const int16_t *samples, size_t count)
{
    if (count == 0) {
        return 0;
    }

    int32_t peak = 0;
    for (size_t i = 0; i < count; i++) {
        int32_t v = samples[i];
        v = v >= 0 ? v : -v;
        if (v > peak) {
            peak = v;
        }
    }
    return (uint16_t)((peak * 100) / 32767);
}

uint32_t INMP441_GetSampleRate(void)
{
    return MIC_SAMPLE_RATE;
}

bool INMP441_IsReady(void)
{
    return s_mic_ready;
}
