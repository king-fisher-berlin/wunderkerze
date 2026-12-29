// SPDX-License-Identifier: Apache-2.0
/* CO5300 466x466 AMOLED over QSPI (strip-wise DMA) and CST9217 touch. */

#include "board_display.h"

#include <string.h>

#include "board.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_lcd_co5300.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_touch_cst9217.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

static const char *TAG = "board_display";

#define LCD_SPI_HOST SPI2_HOST
#define TOUCH_TIMEOUT_MS 100
#define STRIP_BUFFERS 5
#define FLUSH_STACK 3072
#define FLUSH_PRIORITY 5

/* Waveshare BSP sequence; TEON (0x35) is sent although TE is not used. */
static const co5300_lcd_init_cmd_t LCD_INIT[] = {
    { 0xFE, (uint8_t[]){ 0x20 }, 1, 0 },
    { 0x19, (uint8_t[]){ 0x10 }, 1, 0 },
    { 0x1C, (uint8_t[]){ 0xA0 }, 1, 0 },
    { 0xFE, (uint8_t[]){ 0x00 }, 1, 0 },
    { 0xC4, (uint8_t[]){ 0x80 }, 1, 0 },
    { 0x3A, (uint8_t[]){ 0x55 }, 1, 0 },
    { 0x35, (uint8_t[]){ 0x00 }, 1, 0 },
    { 0x53, (uint8_t[]){ 0x20 }, 1, 0 },
    { 0x51, (uint8_t[]){ 0xFF }, 1, 0 },
    { 0x63, (uint8_t[]){ 0xFF }, 1, 0 },
    { 0x2A, (uint8_t[]){ 0x00, 0x06, 0x01, 0xD7 }, 4, 0 },
    { 0x2B, (uint8_t[]){ 0x00, 0x00, 0x01, 0xD1 }, 4, 600 },
    { 0x11, NULL, 0, 600 },
};

typedef struct {
    uint16_t *pixels;
    int16_t x0, y0, width, rows;
} strip_t;

static struct {
    esp_lcd_panel_handle_t panel;
    esp_lcd_touch_handle_t touch;
    QueueHandle_t free;                 /* Strip buffers ready for rendering. */
    QueueHandle_t ready;                /* Rendered strips (strip_t) for the flush task. */
    QueueHandle_t in_flight;            /* Buffers handed to the panel, in DMA order. */
} m;

static bool on_strip_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *event, void *ctx)
{
    (void)io;
    (void)event;
    (void)ctx;
    BaseType_t woken = pdFALSE;
    uint16_t *strip;
    if (xQueueReceiveFromISR(m.in_flight, &strip, &woken) == pdTRUE) {
        xQueueSendFromISR(m.free, &strip, &woken);
    }
    return woken == pdTRUE;
}

/* Window commands wait for the previous strip, so sending has its own task. */
static void flush_task(void *arg)
{
    (void)arg;
    strip_t s;
    for (;;) {
        xQueueReceive(m.ready, &s, portMAX_DELAY);
        xQueueSend(m.in_flight, &s.pixels, portMAX_DELAY);
        ESP_ERROR_CHECK(esp_lcd_panel_draw_bitmap(m.panel, s.x0, s.y0, s.x0 + s.width, s.y0 + s.rows, s.pixels));
    }
}

esp_err_t board_display_init(int strip_rows)
{
    const size_t strip_bytes = (size_t)strip_rows * BOARD_LCD_SIZE * sizeof(uint16_t);
    m.free = xQueueCreate(STRIP_BUFFERS, sizeof(uint16_t *));
    m.in_flight = xQueueCreate(STRIP_BUFFERS, sizeof(uint16_t *));
    m.ready = xQueueCreate(STRIP_BUFFERS, sizeof(strip_t));
    ESP_RETURN_ON_FALSE(m.free && m.in_flight && m.ready, ESP_ERR_NO_MEM, TAG, "queues");
    for (int i = 0; i < STRIP_BUFFERS; i++) {
        uint16_t *strip = heap_caps_calloc(1, strip_bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        ESP_RETURN_ON_FALSE(strip != NULL, ESP_ERR_NO_MEM, TAG, "strip buffer");
        xQueueSend(m.free, &strip, 0);
    }

    const spi_bus_config_t bus = CO5300_PANEL_BUS_QSPI_CONFIG(BOARD_LCD_PCLK, BOARD_LCD_D0, BOARD_LCD_D1,
                                                              BOARD_LCD_D2, BOARD_LCD_D3, strip_bytes);
    ESP_RETURN_ON_ERROR(spi_bus_initialize(LCD_SPI_HOST, &bus, SPI_DMA_CH_AUTO), TAG, "spi bus");
    esp_lcd_panel_io_handle_t io;
    const esp_lcd_panel_io_spi_config_t io_config = CO5300_PANEL_IO_QSPI_CONFIG(BOARD_LCD_CS, on_strip_done, NULL);
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_SPI_HOST, &io_config, &io), TAG,
                        "panel io");
    co5300_vendor_config_t vendor = {
        .init_cmds = LCD_INIT,
        .init_cmds_size = sizeof(LCD_INIT) / sizeof(LCD_INIT[0]),
        .flags = { .use_qspi_interface = 1 },
    };
    const esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = BOARD_LCD_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
        .vendor_config = &vendor,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_co5300(io, &panel_config, &m.panel), TAG, "panel");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_set_gap(m.panel, BOARD_LCD_COL_OFFSET, 0), TAG, "gap");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(m.panel), TAG, "reset");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(m.panel), TAG, "init");
    ESP_RETURN_ON_FALSE(xTaskCreatePinnedToCore(flush_task, "flush", FLUSH_STACK, NULL, FLUSH_PRIORITY, NULL, 0)
                        == pdPASS, ESP_ERR_NO_MEM, TAG, "flush task");
    /* Clear the panel RAM before switching on, so no old picture flashes up. */
    for (int y = 0; y < BOARD_LCD_SIZE; y += strip_rows) {
        uint16_t *strip = board_display_acquire();
        memset(strip, 0, strip_bytes);
        board_display_submit(strip, 0, y, BOARD_LCD_SIZE,
                             y + strip_rows > BOARD_LCD_SIZE ? BOARD_LCD_SIZE - y : strip_rows);
    }
    while (uxQueueMessagesWaiting(m.free) < STRIP_BUFFERS) {
        vTaskDelay(1);
    }
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(m.panel, true), TAG, "on");
    ESP_LOGI(TAG, "CO5300 ready");
    return ESP_OK;
}

uint16_t *board_display_acquire(void)
{
    uint16_t *strip = NULL;
    xQueueReceive(m.free, &strip, portMAX_DELAY);
    return strip;
}

void board_display_submit(uint16_t *strip, int x0, int y0, int width, int rows)
{
    const strip_t item = { strip, (int16_t)x0, (int16_t)y0, (int16_t)width, (int16_t)rows };
    xQueueSend(m.ready, &item, portMAX_DELAY);
}

esp_err_t board_touch_init(void)
{
    esp_lcd_panel_io_i2c_config_t io_config = ESP_LCD_TOUCH_IO_I2C_CST9217_CONFIG();
    io_config.scl_speed_hz = BOARD_I2C_HZ;
    io_config.transaction_timeout_ms = TOUCH_TIMEOUT_MS;
    esp_lcd_panel_io_handle_t io = NULL;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_i2c(board_i2c(), &io_config, &io), TAG, "touch io");
    const esp_lcd_touch_config_t config = {
        .x_max = BOARD_LCD_SIZE,
        .y_max = BOARD_LCD_SIZE,
        .rst_gpio_num = BOARD_TOUCH_RST,
        .int_gpio_num = BOARD_TOUCH_INT,
        .levels = { .reset = 0, .interrupt = 0 },
        .flags = { .mirror_x = 1, .mirror_y = 1 },  /* Mounted rotated by 180 degrees. */
    };
    return esp_lcd_touch_new_i2c_cst9217(io, &config, &m.touch);
}

bool board_touch_read(int *x, int *y)
{
    if (m.touch == NULL || esp_lcd_touch_read_data(m.touch) != ESP_OK) {
        return false;
    }
    esp_lcd_touch_point_data_t point[1];
    uint8_t count = 0;
    if (esp_lcd_touch_get_data(m.touch, point, &count, 1) != ESP_OK || count == 0) {
        return false;
    }
    *x = point[0].x;
    *y = point[0].y;
    return true;
}
