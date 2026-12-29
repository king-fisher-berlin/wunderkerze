// SPDX-License-Identifier: Apache-2.0
/* Wunderkerze: composition root and tasks.
 *
 * render (core 1)  simulation, then strips together with
 * helper (core 0)  a second strip renderer
 * audio  (core 0)  crackle synthesis while the sparkler burns
 * input  (core 0)  taps, volume and zoom swipes, mute button
 * imu    (any)     orientation filter (board_imu.c)
 */

#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>

#include "board.h"
#include "board_audio.h"
#include "board_display.h"
#include "board_imu.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sparkler.h"
#include "sparkler_sound.h"

static const char *TAG = "wunderkerze";

_Static_assert(BOARD_LCD_SIZE == SPARKLER_SIZE, "renderer and panel size differ");

#define STRIP_ROWS 16
#define STRIPS ((SPARKLER_SIZE + STRIP_ROWS - 1) / STRIP_ROWS)
#define MAX_STEP_S 0.05f
#define RENDER_STACK 12288              /* The renderer keeps about 6 KB of row tables there. */
#define AUDIO_CHUNK 256
#define AUDIO_TAIL_CHUNKS 40            /* Lets the last crackles and the DMA queue run out. */
#define INPUT_PERIOD_MS 8
#define RELEASE_US (70 * 1000)          /* Bridges gaps between touch reports. */
#define SWIPE_START_PX 18               /* Below that a touch is a tap. */
#define TAP_MAX_US (600 * 1000)
#define TAP_AFTER_SWIPE_US (250 * 1000) /* A finger still bouncing after a swipe is no tap. */
#define DOUBLE_TAP_US (400 * 1000)
#define VOLUME_FULL_PX 300              /* Finger travel for 0..100 %. */
#define ZOOM_DOUBLE_PX 180.0f           /* Finger travel for twice the size. */
#define VOLUME_START 85
#define VOLUME_SHOW_US (1500 * 1000)
#define VOLUME_FADE_US (300 * 1000)
#define STATUS_PERIOD_US (5 * 1000 * 1000)

static struct {
    i2c_master_bus_handle_t i2c;
    sparkler_t *sparkler;               /* Written by render only, between frames. */
    uint16_t *accum[2];                 /* One per rendering core. */
    atomic_int next_strip;
    atomic_bool tapped, restart;        /* Input -> render. */
    atomic_int zoom_px;                 /* Pending horizontal finger travel. */
    atomic_int volume;                  /* 0..100, input -> audio, render. */
    atomic_bool muted;
    atomic_bool volume_touched;         /* Show the volume bar. */
    _Atomic float loudness;             /* 0..1, render -> audio. */
    TaskHandle_t render, helper, audio;
} app;

i2c_master_bus_handle_t board_i2c(void)
{
    /* Created once from app_main before any other task uses the bus. */
    if (app.i2c == NULL) {
        const i2c_master_bus_config_t cfg = {
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .i2c_port = BOARD_I2C_PORT,
            .sda_io_num = BOARD_I2C_SDA,
            .scl_io_num = BOARD_I2C_SCL,
            .glitch_ignore_cnt = 7,
            .flags.enable_internal_pullup = true,
        };
        ESP_ERROR_CHECK(i2c_new_master_bus(&cfg, &app.i2c));
    }
    return app.i2c;
}

static void render_strips(uint16_t *accum)
{
    int i;
    while ((i = atomic_fetch_add(&app.next_strip, 1)) < STRIPS) {
        const int y0 = i * STRIP_ROWS;
        const int rows = y0 + STRIP_ROWS > SPARKLER_SIZE ? SPARKLER_SIZE - y0 : STRIP_ROWS;
        int x0, width;
        sparkler_window(app.sparkler, y0, rows, &x0, &width);
        uint16_t *strip = board_display_acquire();
        sparkler_render(app.sparkler, y0, rows, accum, strip);
        board_display_submit(strip, x0, y0, width, rows);
    }
}

static void helper_task(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        render_strips(app.accum[1]);
        xTaskNotifyGive(app.render);
    }
}

static void render_task(void *arg)
{
    (void)arg;
    board_imu_orientation_t o = { .x = { 1, 0, 0 }, .y = { 0, 1, 0 }, .z = { 0, 0, 1 } };
    int64_t last = esp_timer_get_time(), status = last;
    int64_t volume_until = 0;
    int frames = 0;
    for (;;) {
        const int64_t now = esp_timer_get_time();
        float dt = (float)(now - last) * 1e-6f;
        last = now;
        if (atomic_exchange(&app.tapped, false)) {
            sparkler_tap(app.sparkler);
            ESP_LOGI(TAG, "tap -> %s", sparkler_phase_name(app.sparkler));
        }
        if (atomic_exchange(&app.restart, false)) {
            sparkler_restart(app.sparkler);
            atomic_store(&app.zoom_px, 0);
            ESP_LOGI(TAG, "restart");
        }
        const int zoom_px = atomic_exchange(&app.zoom_px, 0);
        if (zoom_px != 0) {
            sparkler_zoom_by(app.sparkler, exp2f((float)zoom_px / ZOOM_DOUBLE_PX));
        }
        if (atomic_exchange(&app.volume_touched, false)) {
            volume_until = now + VOLUME_SHOW_US;
        }
        sparkler_show_volume(app.sparkler, (float)atomic_load(&app.volume) * 0.01f, atomic_load(&app.muted),
                             (float)(volume_until - now) / VOLUME_FADE_US);
        board_imu_orientation(&o);
        sparkler_update(app.sparkler, dt < MAX_STEP_S ? dt : MAX_STEP_S, o.x, o.y, o.z);
        const float loudness = sparkler_intensity(app.sparkler);
        if (atomic_exchange(&app.loudness, loudness) == 0.0f && loudness > 0.0f && app.audio != NULL) {
            xTaskNotifyGive(app.audio);
        }
        atomic_store(&app.next_strip, 0);
        xTaskNotifyGive(app.helper);
        render_strips(app.accum[0]);
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        frames++;
        if (now - status >= STATUS_PERIOD_US) {
            ESP_LOGI(TAG, "%s, %.1f fps, zoom %.2f, volume %d%s, up=(%.2f %.2f %.2f), heap %u",
                     sparkler_phase_name(app.sparkler),
                     frames * 1e6 / (double)(now - status), app.sparkler->zoom, atomic_load(&app.volume),
                     atomic_load(&app.muted) ? " (muted)" : "", o.x[2], o.y[2], o.z[2],
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
            frames = 0;
            status = now;
        }
    }
}

static void audio_task(void *arg)
{
    (void)arg;
    static sparkler_sound_t sound;
    static int16_t chunk[AUDIO_CHUNK];
    sparkler_sound_init(&sound, esp_random());
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        if (board_audio_enable(true) != ESP_OK) {
            ESP_LOGW(TAG, "speaker unavailable");
            continue;
        }
        int volume = -1;
        for (int tail = AUDIO_TAIL_CHUNKS; tail > 0;) {
            const float loudness = atomic_load(&app.loudness);
            tail = loudness > 0.0f ? AUDIO_TAIL_CHUNKS : tail - 1;
            sparkler_sound_render(&sound, loudness, chunk, AUDIO_CHUNK);
            const int wanted = atomic_load(&app.muted) ? 0 : atomic_load(&app.volume);
            if (wanted != volume) {
                volume = wanted;
                board_audio_volume(volume);
            }
            if (board_audio_write(chunk, AUDIO_CHUNK) != ESP_OK) {
                ESP_LOGW(TAG, "audio write failed");
                break;
            }
        }
        board_audio_enable(false);
    }
}

typedef enum { TOUCH_TAP, TOUCH_VOLUME, TOUCH_ZOOM } gesture_t;

/* The first tap acts at once; a second one shortly after it restarts. */
static void on_tap(int64_t now)
{
    static int64_t last_tap = -DOUBLE_TAP_US;
    if (now - last_tap < DOUBLE_TAP_US) {
        last_tap = -DOUBLE_TAP_US;
        atomic_store(&app.restart, true);
    } else {
        last_tap = now;
        atomic_store(&app.tapped, true);
    }
}

static void read_touch(void)
{
    static bool down;
    static gesture_t gesture;
    static int start_x, start_y, last_x, start_volume;
    static int64_t down_at, seen_at, swiped_at = -TAP_AFTER_SWIPE_US;
    const int64_t now = esp_timer_get_time();
    int x, y;
    if (!board_touch_read(&x, &y)) {
        if (down && now - seen_at >= RELEASE_US) {
            down = false;
            ESP_LOGI(TAG, "touch: %s, %d ms", gesture == TOUCH_TAP ? "tap" : gesture == TOUCH_ZOOM ? "zoom" : "volume",
                     (int)((seen_at - down_at) / 1000));
            if (gesture != TOUCH_TAP) {
                swiped_at = seen_at;
            } else if (seen_at - down_at < TAP_MAX_US && down_at - swiped_at > TAP_AFTER_SWIPE_US) {
                on_tap(down_at);
            }
        }
        return;
    }
    seen_at = now;
    if (!down) {
        down = true;
        gesture = TOUCH_TAP;
        down_at = now;
        start_x = x;
        start_y = y;
    }
    const int dx = abs(x - start_x), dy = abs(y - start_y);
    if (gesture == TOUCH_TAP && (dx >= SWIPE_START_PX || dy >= SWIPE_START_PX)) {
        /* The first clear movement decides; the value starts moving from here. */
        gesture = dx > dy ? TOUCH_ZOOM : TOUCH_VOLUME;
        last_x = x;
        start_y = y;
        start_volume = atomic_load(&app.volume);
        if (gesture == TOUCH_VOLUME) {
            atomic_store(&app.muted, false);
        }
    }
    if (gesture == TOUCH_VOLUME) {
        const int volume = start_volume + (start_y - y) * 100 / VOLUME_FULL_PX;
        atomic_store(&app.volume, volume < 0 ? 0 : volume > 100 ? 100 : volume);
        atomic_store(&app.volume_touched, true);
    } else if (gesture == TOUCH_ZOOM) {
        atomic_fetch_add(&app.zoom_px, x - last_x);
        last_x = x;
    }
}

static void read_mute_button(void)
{
    static bool pressed, last_raw;
    const bool raw = gpio_get_level(BOARD_BUTTON_BOOT) == 0;
    if (raw == last_raw && raw != pressed) {
        pressed = raw;
        if (pressed) {
            const bool muted = !atomic_load(&app.muted);
            atomic_store(&app.muted, muted);
            atomic_store(&app.volume_touched, true);
            ESP_LOGI(TAG, "%s", muted ? "muted" : "unmuted");
        }
    }
    last_raw = raw;
}

static void input_task(void *arg)
{
    (void)arg;
    for (;;) {
        read_touch();
        read_mute_button();
        vTaskDelay(pdMS_TO_TICKS(INPUT_PERIOD_MS));
    }
}

static void start_task(TaskFunction_t fn, const char *name, int stack, int priority, TaskHandle_t *out, int core)
{
    ESP_ERROR_CHECK(xTaskCreatePinnedToCore(fn, name, stack, NULL, priority, out, core) == pdPASS ? ESP_OK
                                                                                                  : ESP_ERR_NO_MEM);
}

void app_main(void)
{
    atomic_store(&app.volume, VOLUME_START);
    board_i2c();
    ESP_ERROR_CHECK(board_display_init(STRIP_ROWS));

    app.sparkler = heap_caps_malloc(sizeof(*app.sparkler), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    for (int i = 0; i < 2; i++) {
        app.accum[i] = heap_caps_calloc(1, SPARKLER_ACCUM_BYTES(STRIP_ROWS), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    ESP_ERROR_CHECK(app.sparkler && app.accum[0] && app.accum[1] ? ESP_OK : ESP_ERR_NO_MEM);
    sparkler_init(app.sparkler, esp_random());

    /* The picture works without sensors or sound, so those only warn. */
    if (board_imu_start() != ESP_OK) {
        ESP_LOGW(TAG, "IMU unavailable; the view stays from above");
    }
    if (board_audio_init(SPARKLER_SOUND_RATE) == ESP_OK) {
        start_task(audio_task, "audio", 4096, 6, &app.audio, 0);
    } else {
        ESP_LOGW(TAG, "audio unavailable");
    }
    if (board_touch_init() != ESP_OK) {
        ESP_LOGE(TAG, "touch unavailable");
    }
    const gpio_config_t button = {
        .pin_bit_mask = 1ULL << BOARD_BUTTON_BOOT,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&button));
    start_task(input_task, "input", 4096, 4, NULL, 0);
#if CONFIG_WUNDERKERZE_AUTOSTART
    atomic_store(&app.tapped, true);
#endif
    start_task(helper_task, "helper", RENDER_STACK, 3, &app.helper, 0);
    start_task(render_task, "render", RENDER_STACK, 3, &app.render, 1);
}
