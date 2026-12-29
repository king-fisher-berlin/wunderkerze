// SPDX-License-Identifier: Apache-2.0

#include "board_power.h"

#include "board.h"
#include "esp_check.h"

static const char *TAG = "board_power";

#define REG_STATUS1 0x00
#define REG_CHIP_ID 0x03
#define REG_COMMON_CONFIG 0x10
#define REG_GAUGE_CTRL 0x18
#define REG_ADC_ENABLE 0x30
#define REG_IRQ_ENABLE2 0x41
#define REG_IRQ_STATUS2 0x49            /* Write 1 to clear. */
#define REG_BATTERY_PCT 0xA4
#define CHIP_ID_AXP2101 0x4A
#define STATUS1_VBUS_GOOD 0x20
#define STATUS1_BATTERY_PRESENT 0x08
#define COMMON_POWER_OFF 0x01
#define GAUGE_ENABLE 0x08
#define ADC_VBAT_ENABLE 0x01
#define IRQ2_SHORT_PRESS 0x08
#define I2C_TIMEOUT_MS 50

static i2c_master_dev_handle_t s_dev;

static esp_err_t read_reg(uint8_t reg, uint8_t *value)
{
    return i2c_master_transmit_receive(s_dev, &reg, 1, value, 1, I2C_TIMEOUT_MS);
}

static esp_err_t write_reg(uint8_t reg, uint8_t value)
{
    const uint8_t buf[2] = { reg, value };
    return i2c_master_transmit(s_dev, buf, sizeof(buf), I2C_TIMEOUT_MS);
}

static esp_err_t set_bits(uint8_t reg, uint8_t bits)
{
    uint8_t value = 0;
    ESP_RETURN_ON_ERROR(read_reg(reg, &value), TAG, "read 0x%02x", reg);
    return (value & bits) == bits ? ESP_OK : write_reg(reg, value | bits);
}

esp_err_t board_power_init(void)
{
    const i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = BOARD_AXP2101_ADDR,
        .scl_speed_hz = BOARD_I2C_HZ,
    };
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(board_i2c(), &cfg, &s_dev), TAG, "add device");
    uint8_t id = 0;
    esp_err_t err = read_reg(REG_CHIP_ID, &id);
    if (err == ESP_OK && id != CHIP_ID_AXP2101) {
        err = ESP_ERR_NOT_FOUND;
    }
    if (err != ESP_OK) {
        i2c_master_bus_rm_device(s_dev);
        s_dev = NULL;
        return err;
    }
    ESP_RETURN_ON_ERROR(set_bits(REG_ADC_ENABLE, ADC_VBAT_ENABLE), TAG, "adc");
    ESP_RETURN_ON_ERROR(set_bits(REG_GAUGE_CTRL, GAUGE_ENABLE), TAG, "gauge");
    ESP_RETURN_ON_ERROR(set_bits(REG_IRQ_ENABLE2, IRQ2_SHORT_PRESS), TAG, "button events");
    /* Forget the press that switched the device on. */
    return write_reg(REG_IRQ_STATUS2, IRQ2_SHORT_PRESS);
}

esp_err_t board_power_read(int *battery_pct, bool *external)
{
    if (s_dev == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    uint8_t status = 0, pct = 0;
    esp_err_t err = read_reg(REG_STATUS1, &status);
    if (err == ESP_OK) {
        err = read_reg(REG_BATTERY_PCT, &pct);
    }
    if (err == ESP_OK) {
        *battery_pct = (status & STATUS1_BATTERY_PRESENT) != 0 && pct <= 100 ? pct : -1;
        *external = (status & STATUS1_VBUS_GOOD) != 0;
    }
    return err;
}

bool board_power_button_clicked(void)
{
    uint8_t status = 0;
    return s_dev != NULL && read_reg(REG_IRQ_STATUS2, &status) == ESP_OK && (status & IRQ2_SHORT_PRESS) != 0
           && write_reg(REG_IRQ_STATUS2, IRQ2_SHORT_PRESS) == ESP_OK;
}

void board_power_off(void)
{
    if (s_dev != NULL) {
        set_bits(REG_COMMON_CONFIG, COMMON_POWER_OFF);
    }
}
