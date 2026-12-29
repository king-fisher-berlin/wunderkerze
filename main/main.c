// SPDX-License-Identifier: Apache-2.0
/* Wunderkerze: composition root and tasks.
 *
 * render (core 1)  simulation, then strips together with
 * helper (core 0)  a second strip renderer
 * audio  (core 0)  crackle synthesis while the sparkler burns
 * input  (core 0)  touch gestures, buttons, battery, auto power off
 * imu    (any)     orientation filter (board_imu.c)
 */

#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>

#include "board.h"
#include "board_audio.h"
#include "board_display.h"
#include "board_imu.h"
#include "board_power.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "info_panel.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "sparkler.h"
#include "sparkler_sound.h"

static const char *TAG = "wunderkerze";

_Static_assert(BOARD_LCD_SIZE == SPARKLER_SIZE && BOARD_LCD_SIZE == INFO_PANEL_SIZE, "renderer and panel size differ");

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
#define POWER_POLL_US (60 * 1000)       /* PWR button. */
#define BATTERY_POLL_US (1000 * 1000)
#define PANEL_IDLE_MS 20                /* Nothing to redraw in the info window. */
#define AUTO_OFF_DEFAULT 2              /* Index: 5 minutes. */
#define MOTION_COS 0.9976f              /* A turn by 4 degrees counts as use. */
#define NVS_NAMESPACE "wunderkerze"
#define NVS_AUTO_OFF "auto_off"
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
    info_panel_t panel;                 /* Render task only. */
    bool panel_drawn;                   /* This frame shows the info window. */
    atomic_bool panel_open;             /* Input -> render. */
    atomic_int panel_scroll_px;
    atomic_int panel_tap;               /* x << 16 | y, or -1. */
    atomic_int battery_pct;             /* -1 without battery. */
    atomic_bool external_power;
    atomic_int auto_off;                /* Index of the choice, render -> input. */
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
        if (app.panel_drawn) {
            info_panel_render(&app.panel, x0, width, y0, rows, strip);
        } else {
            sparkler_render(app.sparkler, y0, rows, accum, strip);
        }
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

/* Take over scrolling, taps and battery state; true if the window needs a redraw. */
static bool update_panel(bool opened)
{
    info_panel_t *p = &app.panel;
    const info_panel_t before = *p;
    const int scroll = atomic_exchange(&app.panel_scroll_px, 0);
    const int tap = atomic_exchange(&app.panel_tap, -1);
    p->battery_pct = atomic_load(&app.battery_pct);
    p->external_power = atomic_load(&app.external_power);
    if (opened) {
        p->scroll = 0;
        p->auto_off = atomic_load(&app.auto_off);
        return true;
    }
    info_panel_scroll(p, scroll);
    if (tap >= 0 && info_panel_tap(p, tap >> 16, tap & 0xFFFF)) {
        atomic_store(&app.auto_off, p->auto_off);
    }
    return p->scroll != before.scroll || p->auto_off != before.auto_off || p->battery_pct != before.battery_pct
           || p->external_power != before.external_power;
}

static void set_loudness(float loudness)
{
    if (atomic_exchange(&app.loudness, loudness) == 0.0f && loudness > 0.0f && app.audio != NULL) {
        xTaskNotifyGive(app.audio);
    }
}

static void draw_frame(void)
{
    atomic_store(&app.next_strip, 0);
    xTaskNotifyGive(app.helper);
    render_strips(app.accum[0]);
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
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
        if (atomic_load(&app.panel_open)) {
            /* The sparkler waits behind the window. */
            set_loudness(0.0f);
            const bool opened = !app.panel_drawn;
            app.panel_drawn = true;
            if (update_panel(opened)) {
                draw_frame();
            } else {
                vTaskDelay(pdMS_TO_TICKS(PANEL_IDLE_MS));
            }
            continue;
        }
        app.panel_drawn = false;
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
        set_loudness(sparkler_intensity(app.sparkler));
        draw_frame();
        frames++;
        if (now - status >= STATUS_PERIOD_US) {
            ESP_LOGI(TAG, "%s, %.1f fps, zoom %.2f, volume %d%s, battery %d%s, up=(%.2f %.2f %.2f), heap %u",
                     sparkler_phase_name(app.sparkler),
                     frames * 1e6 / (double)(now - status), app.sparkler->zoom, atomic_load(&app.volume),
                     atomic_load(&app.muted) ? " (muted)" : "", atomic_load(&app.battery_pct),
                     atomic_load(&app.external_power) ? " (usb)" : "", o.x[2], o.y[2], o.z[2],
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

typedef enum { TOUCH_TAP, TOUCH_VOLUME, TOUCH_ZOOM, TOUCH_SCROLL, TOUCH_IGNORED } gesture_t;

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

/* True while a finger is on the glass. */
static bool read_touch(void)
{
    static const char *const NAMES[] = { "tap", "volume", "zoom", "scroll", "ignored" };
    static bool down;
    static gesture_t gesture;
    static bool in_panel;               /* Where the touch began. */
    static int start_x, start_y, last_x, last_y, start_volume;
    static int64_t down_at, seen_at, swiped_at = -TAP_AFTER_SWIPE_US;
    const int64_t now = esp_timer_get_time();
    int x, y;
    if (!board_touch_read(&x, &y)) {
        if (down && now - seen_at >= RELEASE_US) {
            down = false;
            ESP_LOGI(TAG, "touch: %s, %d ms", NAMES[gesture], (int)((seen_at - down_at) / 1000));
            if (gesture != TOUCH_TAP) {
                swiped_at = seen_at;
            } else if (seen_at - down_at < TAP_MAX_US && down_at - swiped_at > TAP_AFTER_SWIPE_US) {
                if (in_panel) {
                    atomic_store(&app.panel_tap, start_x << 16 | start_y);
                } else {
                    on_tap(down_at);
                }
            }
        }
        return down;
    }
    seen_at = now;
    if (!down) {
        down = true;
        gesture = TOUCH_TAP;
        down_at = now;
        in_panel = atomic_load(&app.panel_open);
        start_x = x;
        start_y = y;
    }
    const int dx = abs(x - start_x), dy = abs(y - start_y);
    if (gesture == TOUCH_TAP && (dx >= SWIPE_START_PX || dy >= SWIPE_START_PX)) {
        /* The first clear movement decides; the value starts moving from here. */
        gesture = in_panel ? (dx > dy ? TOUCH_IGNORED : TOUCH_SCROLL) : dx > dy ? TOUCH_ZOOM : TOUCH_VOLUME;
        last_x = x;
        last_y = y;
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
    } else if (gesture == TOUCH_SCROLL) {
        atomic_fetch_add(&app.panel_scroll_px, last_y - y);
        last_y = y;
    }
    return true;
}

/* True on a press. */
static bool read_mute_button(void)
{
    static bool pressed, last_raw;
    bool clicked = false;
    const bool raw = gpio_get_level(BOARD_BUTTON_BOOT) == 0;
    if (raw == last_raw && raw != pressed) {
        pressed = raw;
        if (pressed) {
            clicked = true;
            const bool muted = !atomic_load(&app.muted);
            atomic_store(&app.muted, muted);
            atomic_store(&app.volume_touched, true);
            ESP_LOGI(TAG, "%s", muted ? "muted" : "unmuted");
        }
    }
    last_raw = raw;
    return clicked;
}

/* Polls the power chip; true on a short press of PWR, which toggles the info window. */
static bool read_power(int64_t now)
{
    static int64_t next_button, next_battery;
    if (now >= next_battery) {
        next_battery = now + BATTERY_POLL_US;
        int pct;
        bool external;
        if (board_power_read(&pct, &external) == ESP_OK) {
            atomic_store(&app.battery_pct, pct);
            atomic_store(&app.external_power, external);
        }
    }
    if (now < next_button) {
        return false;
    }
    next_button = now + POWER_POLL_US;
    if (!board_power_button_clicked()) {
        return false;
    }
    const bool open = !atomic_load(&app.panel_open);
    atomic_store(&app.panel_scroll_px, 0);
    atomic_store(&app.panel_tap, -1);
    atomic_store(&app.panel_open, open);
    ESP_LOGI(TAG, "info window %s", open ? "open" : "closed");
    return true;
}

static bool device_moved(void)
{
    static float ref[3];
    board_imu_orientation_t o;
    if (!board_imu_orientation(&o) || o.x[2] * ref[0] + o.y[2] * ref[1] + o.z[2] * ref[2] > MOTION_COS) {
        return false;
    }
    ref[0] = o.x[2];
    ref[1] = o.y[2];
    ref[2] = o.z[2];
    return true;
}

static int load_auto_off(void)
{
    uint8_t index = AUTO_OFF_DEFAULT;
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, NVS_AUTO_OFF, &index);
        nvs_close(h);
    }
    return index < INFO_AUTO_OFF_CHOICES ? index : AUTO_OFF_DEFAULT;
}

static void save_auto_off(int index)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_u8(h, NVS_AUTO_OFF, (uint8_t)index);
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
        nvs_close(h);
    }
    ESP_LOGI(TAG, "auto power off: %d min (%s)", INFO_AUTO_OFF_MINUTES[index], esp_err_to_name(err));
}

/* Switches off after the chosen idle time, but never on USB power. */
static void check_auto_off(int64_t now, bool used)
{
    static int64_t used_at;
    static int saved = -1;
    const int choice = atomic_load(&app.auto_off);
    if (saved < 0) {
        saved = choice;
    } else if (choice != saved) {
        saved = choice;
        save_auto_off(choice);
    }
    if (used || atomic_load(&app.external_power) || atomic_load(&app.loudness) > 0.0f || device_moved()) {
        used_at = now;
        return;
    }
    const int minutes = INFO_AUTO_OFF_MINUTES[choice];
    if (minutes > 0 && now - used_at >= (int64_t)minutes * 60 * 1000 * 1000) {
        ESP_LOGI(TAG, "idle for %d min, switching off", minutes);
        board_power_off();
        used_at = now;
    }
}

static void input_task(void *arg)
{
    (void)arg;
    for (;;) {
        const int64_t now = esp_timer_get_time();
        bool used = read_touch();
        used |= read_mute_button();
        used |= read_power(now);
        check_auto_off(now, used);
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
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "settings unavailable (%s)", esp_err_to_name(err));
    }
    atomic_store(&app.auto_off, load_auto_off());
    atomic_store(&app.volume, VOLUME_START);
    atomic_store(&app.battery_pct, -1);
    atomic_store(&app.external_power, true);    /* Until read: do not switch off. */
    atomic_store(&app.panel_tap, -1);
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
    if (board_power_init() != ESP_OK) {
        ESP_LOGW(TAG, "power chip unavailable; no info window and no auto power off");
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
