// SPDX-License-Identifier: Apache-2.0
/* ES8311 codec with speaker amplifier through esp_codec_dev. */

#include "board_audio.h"

#include "board.h"
#include "driver/i2s_std.h"
#include "esp_check.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"

static const char *TAG = "board_audio";

static esp_codec_dev_handle_t s_codec;
static int s_rate;

esp_err_t board_audio_init(int sample_rate)
{
    s_rate = sample_rate;
    i2s_chan_handle_t tx = NULL;
    i2s_chan_config_t chan = I2S_CHANNEL_DEFAULT_CONFIG(BOARD_I2S_PORT, I2S_ROLE_MASTER);
    chan.auto_clear = true;
    ESP_RETURN_ON_ERROR(i2s_new_channel(&chan, &tx, NULL), TAG, "i2s channel");
    const i2s_std_config_t std = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(sample_rate),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO),
        .gpio_cfg = {
            .mclk = BOARD_I2S_MCLK,
            .bclk = BOARD_I2S_BCLK,
            .ws = BOARD_I2S_WS,
            .dout = BOARD_I2S_DOUT,
            .din = I2S_GPIO_UNUSED,
        },
    };
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(tx, &std), TAG, "i2s mode");
    ESP_RETURN_ON_ERROR(i2s_channel_enable(tx), TAG, "i2s enable");

    audio_codec_i2s_cfg_t i2s_cfg = { .port = BOARD_I2S_PORT, .tx_handle = tx };
    audio_codec_i2c_cfg_t i2c_cfg = {
        .port = BOARD_I2C_PORT,
        .addr = ES8311_CODEC_DEFAULT_ADDR,
        .bus_handle = board_i2c(),
    };
    const audio_codec_data_if_t *data = audio_codec_new_i2s_data(&i2s_cfg);
    es8311_codec_cfg_t es8311 = {
        .ctrl_if = audio_codec_new_i2c_ctrl(&i2c_cfg),
        .gpio_if = audio_codec_new_gpio(),
        .codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC,
        .pa_pin = BOARD_AMP_ENABLE,
        .use_mclk = true,
        .hw_gain = { .pa_voltage = 5.0f, .codec_dac_voltage = 3.3f },
    };
    ESP_RETURN_ON_FALSE(data && es8311.ctrl_if && es8311.gpio_if, ESP_ERR_NO_MEM, TAG, "codec interfaces");
    esp_codec_dev_cfg_t dev = {
        .dev_type = ESP_CODEC_DEV_TYPE_OUT,
        .codec_if = es8311_codec_new(&es8311),
        .data_if = data,
    };
    ESP_RETURN_ON_FALSE(dev.codec_if != NULL, ESP_ERR_NOT_FOUND, TAG, "ES8311 not found");
    s_codec = esp_codec_dev_new(&dev);
    return s_codec != NULL ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t board_audio_enable(bool on)
{
    if (!on) {
        return esp_codec_dev_close(s_codec) == ESP_CODEC_DEV_OK ? ESP_OK : ESP_FAIL;
    }
    esp_codec_dev_sample_info_t format = { .bits_per_sample = 16, .channel = 1, .sample_rate = (uint32_t)s_rate };
    return esp_codec_dev_open(s_codec, &format) == ESP_CODEC_DEV_OK ? ESP_OK : ESP_FAIL;
}

esp_err_t board_audio_volume(int percent)
{
    return esp_codec_dev_set_out_vol(s_codec, percent) == ESP_CODEC_DEV_OK ? ESP_OK : ESP_FAIL;
}

esp_err_t board_audio_write(const int16_t *samples, size_t count)
{
    return esp_codec_dev_write(s_codec, (void *)samples, (int)(count * sizeof(int16_t))) == ESP_CODEC_DEV_OK
               ? ESP_OK : ESP_FAIL;
}
