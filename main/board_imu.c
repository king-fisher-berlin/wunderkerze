// SPDX-License-Identifier: Apache-2.0
/* QMI8658 driver (6DOF, polled) and a Mahony filter. The gyroscope bias is
 * re-estimated whenever the device rests, which keeps the azimuth drift of
 * the gyro-only heading small between alignments. */

#include "board_imu.h"

#include <math.h>
#include <string.h>

#include "board.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "board_imu";

/* Registers (QMI8658A datasheet). */
#define REG_WHO_AM_I 0x00
#define REG_CTRL1 0x02
#define REG_CTRL2 0x03
#define REG_CTRL3 0x04
#define REG_CTRL5 0x06
#define REG_CTRL7 0x08
#define REG_AX_L 0x35
#define REG_RESET 0x60
#define WHO_AM_I_VALUE 0x05
#define RESET_VALUE 0xB0

#define CTRL1_ADDR_AI 0x40              /* Auto-increment, little-endian data. */
#define CTRL2_ACC_4G_112HZ 0x16         /* aFS ±4 g, aODR 112 Hz. */
#define CTRL3_GYR_512_112HZ 0x56        /* gFS ±512 dps, gODR 112 Hz. */
#define CTRL5_LPF_ON 0x11               /* Accel and gyro low-pass filters. */
#define CTRL7_ACC_GYR_ON 0x03
#define ACC_LSB_PER_G 8192.0f
#define GYR_LSB_PER_DPS 64.0f

#define I2C_TIMEOUT_MS 50
#define PERIOD_MS 10
#define TASK_STACK 4096
#define TASK_PRIORITY 4
#define DEG2RAD 0.017453292f

/* Mahony gains: fast convergence after start, then smooth. */
#define KP_START 8.0f
#define KP_RUN 1.2f
#define KI_RUN 0.02f
#define START_US (1500 * 1000)

/* Rest detection for the gyroscope bias. */
#define REST_GYRO_DPS 2.5f
#define REST_ACC_G 0.04f
#define REST_SAMPLES 100                /* 1 s */
#define BIAS_ALPHA 0.02f

/* Sensor axes -> device axes: +X points to the top of the screen, +Y to the
 * left and +Z out of the display (silkscreen next to U3, right-handed). */
static const float AXIS_RIGHT[3] = { 0.0f, -1.0f, 0.0f };
static const float AXIS_TOP[3] = { 1.0f, 0.0f, 0.0f };
static const float AXIS_OUT[3] = { 0.0f, 0.0f, 1.0f };

static struct {
    i2c_master_dev_handle_t dev;
    SemaphoreHandle_t lock;
    board_imu_orientation_t out;        /* Guarded by lock. */
    bool valid;                         /* Guarded by lock. */
    /* Task-owned filter state. */
    float q[4];
    float integral[3];
    float bias[3];
    int rest_count;
} m;

static esp_err_t write_reg(uint8_t reg, uint8_t value)
{
    const uint8_t buf[2] = { reg, value };
    return i2c_master_transmit(m.dev, buf, sizeof(buf), I2C_TIMEOUT_MS);
}

static esp_err_t read_regs(uint8_t reg, uint8_t *out, size_t len)
{
    return i2c_master_transmit_receive(m.dev, &reg, 1, out, len, I2C_TIMEOUT_MS);
}

static void mahony_update(float gx, float gy, float gz, float ax, float ay, float az, float dt, float kp, float ki)
{
    float *q = m.q;
    const float norm = sqrtf(ax * ax + ay * ay + az * az);
    if (norm > 0.3f) {
        ax /= norm;
        ay /= norm;
        az /= norm;
        /* Estimated "up" in body coordinates (third row of the rotation). */
        const float vx = 2.0f * (q[1] * q[3] - q[0] * q[2]);
        const float vy = 2.0f * (q[0] * q[1] + q[2] * q[3]);
        const float vz = q[0] * q[0] - q[1] * q[1] - q[2] * q[2] + q[3] * q[3];
        const float ex = ay * vz - az * vy;
        const float ey = az * vx - ax * vz;
        const float ez = ax * vy - ay * vx;
        if (ki > 0.0f) {
            m.integral[0] += ki * ex * dt;
            m.integral[1] += ki * ey * dt;
            m.integral[2] += ki * ez * dt;
        }
        gx += kp * ex + m.integral[0];
        gy += kp * ey + m.integral[1];
        gz += kp * ez + m.integral[2];
    }
    const float h = 0.5f * dt;
    const float q0 = q[0], q1 = q[1], q2 = q[2], q3 = q[3];
    q[0] += h * (-q1 * gx - q2 * gy - q3 * gz);
    q[1] += h * (q0 * gx + q2 * gz - q3 * gy);
    q[2] += h * (q0 * gy - q1 * gz + q3 * gx);
    q[3] += h * (q0 * gz + q1 * gy - q2 * gx);
    const float n = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    for (int i = 0; i < 4; i++) {
        q[i] /= n;
    }
}

/* World vector of a body-frame vector (rotation body -> world). */
static void rotate(const float b[3], float out[3])
{
    const float *q = m.q;
    const float r[3][3] = {
        { 1 - 2 * (q[2] * q[2] + q[3] * q[3]), 2 * (q[1] * q[2] - q[0] * q[3]), 2 * (q[1] * q[3] + q[0] * q[2]) },
        { 2 * (q[1] * q[2] + q[0] * q[3]), 1 - 2 * (q[1] * q[1] + q[3] * q[3]), 2 * (q[2] * q[3] - q[0] * q[1]) },
        { 2 * (q[1] * q[3] - q[0] * q[2]), 2 * (q[2] * q[3] + q[0] * q[1]), 1 - 2 * (q[1] * q[1] + q[2] * q[2]) },
    };
    for (int i = 0; i < 3; i++) {
        out[i] = r[i][0] * b[0] + r[i][1] * b[1] + r[i][2] * b[2];
    }
}

static void update_bias(const float g_dps[3], float acc_norm_g)
{
    const bool still = fabsf(g_dps[0] - m.bias[0]) < REST_GYRO_DPS && fabsf(g_dps[1] - m.bias[1]) < REST_GYRO_DPS
                       && fabsf(g_dps[2] - m.bias[2]) < REST_GYRO_DPS && fabsf(acc_norm_g - 1.0f) < REST_ACC_G;
    m.rest_count = still ? m.rest_count + 1 : 0;
    if (m.rest_count >= REST_SAMPLES) {
        for (int i = 0; i < 3; i++) {
            m.bias[i] += BIAS_ALPHA * (g_dps[i] - m.bias[i]);
        }
    }
}

static void imu_task(void *arg)
{
    (void)arg;
    const int64_t start = esp_timer_get_time();
    int64_t last = start;
    int errors = 0;
    TickType_t wake = xTaskGetTickCount();
    for (;;) {
        vTaskDelayUntil(&wake, pdMS_TO_TICKS(PERIOD_MS));
        uint8_t raw[12];
        if (read_regs(REG_AX_L, raw, sizeof(raw)) != ESP_OK) {
            if (++errors % 100 == 1) {
                ESP_LOGW(TAG, "read failed (%d)", errors);
            }
            continue;
        }
        const int64_t now = esp_timer_get_time();
        const float dt = (float)(now - last) * 1e-6f;
        last = now;
        float a[3], g[3];
        for (int i = 0; i < 3; i++) {
            a[i] = (float)(int16_t)(raw[2 * i] | (raw[2 * i + 1] << 8)) / ACC_LSB_PER_G;
            g[i] = (float)(int16_t)(raw[6 + 2 * i] | (raw[6 + 2 * i + 1] << 8)) / GYR_LSB_PER_DPS;
        }
        update_bias(g, sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]));
        const bool starting = now - start < START_US;
        mahony_update((g[0] - m.bias[0]) * DEG2RAD, (g[1] - m.bias[1]) * DEG2RAD, (g[2] - m.bias[2]) * DEG2RAD,
                      a[0], a[1], a[2], dt > 0.0f && dt < 0.1f ? dt : PERIOD_MS * 1e-3f,
                      starting ? KP_START : KP_RUN, starting ? 0.0f : KI_RUN);
        board_imu_orientation_t o;
        rotate(AXIS_RIGHT, o.x);
        rotate(AXIS_TOP, o.y);
        rotate(AXIS_OUT, o.z);
        xSemaphoreTake(m.lock, portMAX_DELAY);
        m.out = o;
        m.valid = !starting;
        xSemaphoreGive(m.lock);
    }
}

esp_err_t board_imu_start(void)
{
    ESP_RETURN_ON_FALSE(m.dev == NULL, ESP_ERR_INVALID_STATE, TAG, "started");
    const i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = BOARD_QMI8658_ADDR,
        .scl_speed_hz = BOARD_I2C_HZ,
    };
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(board_i2c(), &cfg, &m.dev), TAG, "add device");
    esp_err_t err = ESP_OK;
    uint8_t id = 0;
    if (read_regs(REG_WHO_AM_I, &id, 1) != ESP_OK || id != WHO_AM_I_VALUE) {
        ESP_LOGE(TAG, "QMI8658 not found (id 0x%02x)", id);
        err = ESP_ERR_NOT_FOUND;
        goto fail;
    }
    write_reg(REG_RESET, RESET_VALUE);
    vTaskDelay(pdMS_TO_TICKS(30));
    const uint8_t init[][2] = {
        { REG_CTRL1, CTRL1_ADDR_AI },
        { REG_CTRL2, CTRL2_ACC_4G_112HZ },
        { REG_CTRL3, CTRL3_GYR_512_112HZ },
        { REG_CTRL5, CTRL5_LPF_ON },
        { REG_CTRL7, CTRL7_ACC_GYR_ON },
    };
    for (size_t i = 0; i < sizeof(init) / sizeof(init[0]) && err == ESP_OK; i++) {
        err = write_reg(init[i][0], init[i][1]);
    }
    if (err != ESP_OK) {
        goto fail;
    }
    m.q[0] = 1.0f;
    m.lock = xSemaphoreCreateMutex();
    if (m.lock == NULL || xTaskCreate(imu_task, "imu", TASK_STACK, NULL, TASK_PRIORITY, NULL) != pdPASS) {
        err = ESP_ERR_NO_MEM;
        goto fail;
    }
    ESP_LOGI(TAG, "QMI8658 ready");
    return ESP_OK;
fail:
    if (m.lock != NULL) {
        vSemaphoreDelete(m.lock);
        m.lock = NULL;
    }
    i2c_master_bus_rm_device(m.dev);
    m.dev = NULL;
    return err;
}

bool board_imu_orientation(board_imu_orientation_t *out)
{
    if (m.lock == NULL || out == NULL) {
        return false;
    }
    xSemaphoreTake(m.lock, portMAX_DELAY);
    const bool valid = m.valid;
    if (valid) {
        *out = m.out;
    }
    xSemaphoreGive(m.lock);
    return valid;
}
