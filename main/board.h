// SPDX-License-Identifier: Apache-2.0
#pragma once

/* Waveshare ESP32-S3-Touch-AMOLED-1.75C: pins and bus addresses
 * (Waveshare BSP esp32_s3_touch_amoled_1_75c 3.0.1). */

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_err.h"

#define BOARD_LCD_SIZE 466
#define BOARD_LCD_COL_OFFSET 6          /* Panel RAM starts 6 columns left of the glass. */
#define BOARD_LCD_CS GPIO_NUM_12
#define BOARD_LCD_PCLK GPIO_NUM_38
#define BOARD_LCD_D0 GPIO_NUM_4
#define BOARD_LCD_D1 GPIO_NUM_5
#define BOARD_LCD_D2 GPIO_NUM_6
#define BOARD_LCD_D3 GPIO_NUM_7
#define BOARD_LCD_RST GPIO_NUM_1

#define BOARD_TOUCH_RST GPIO_NUM_2
#define BOARD_TOUCH_INT GPIO_NUM_11

#define BOARD_I2C_PORT I2C_NUM_1
#define BOARD_I2C_SDA GPIO_NUM_15
#define BOARD_I2C_SCL GPIO_NUM_14
#define BOARD_I2C_HZ 400000

#define BOARD_QMI8658_ADDR 0x6B
#define BOARD_AXP2101_ADDR 0x34

/* ES8311 codec and NS4150B speaker amplifier. */
#define BOARD_I2S_PORT I2S_NUM_0
#define BOARD_I2S_BCLK GPIO_NUM_9
#define BOARD_I2S_MCLK GPIO_NUM_16
#define BOARD_I2S_WS GPIO_NUM_45
#define BOARD_I2S_DOUT GPIO_NUM_8
#define BOARD_AMP_ENABLE GPIO_NUM_46

#define BOARD_BUTTON_BOOT GPIO_NUM_0    /* Lower button, active low, external pull-up. */

/** Shared I2C bus (touch, IMU, codec); created once by board_i2c(). */
i2c_master_bus_handle_t board_i2c(void);
