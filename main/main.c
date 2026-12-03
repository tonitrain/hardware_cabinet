#include <stdio.h>
#include "esp_log.h"
#include "esp_err.h"
#include "esp_check.h"
#include "sdkconfig.h"
#include "bsp/esp-bsp.h"
#include "lvgl.h"
#include "led_strip.h"
#include "pcb_ui.h"
#include "esp_lcd_touch_gt911.h"

static const char *TAG = "cabinet";

static led_strip_handle_t s_strip;
static int s_led_pos = -1;
static lv_obj_t *s_touch_label;
static lv_obj_t *s_led_label;
static int s_touch_count;

static lv_obj_t *s_diagnostics, *s_navigator;

static void log_touch_geometry(void)
{
    if (bsp_i2c_init() != ESP_OK) return;
    const i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS,
        .scl_speed_hz = 100000,
    };
    i2c_master_dev_handle_t touch;
    if (i2c_master_bus_add_device(bsp_i2c_get_handle(), &cfg, &touch) != ESP_OK) return;
    const uint8_t addr[] = {0x80, 0x48};
    uint8_t size[4];
    if (i2c_master_transmit_receive(touch, addr, sizeof(addr), size, sizeof(size), 100) == ESP_OK)
        ESP_LOGI(TAG, "GT911 configured touch area: %u x %u", size[0] | (size[1] << 8),
                 size[2] | (size[3] << 8));
    i2c_master_bus_rm_device(touch);
}

static void show_diagnostics(void)
{
    lv_screen_load(s_diagnostics);
}

static void open_navigator(lv_event_t *e)
{
    (void)e;
    lv_screen_load(s_navigator);
    pcb_ui_files();
}

static esp_err_t led_init(void)
{
    led_strip_config_t strip_cfg = {
        .strip_gpio_num = CONFIG_CABINET_LED_GPIO,
        .max_leds = CONFIG_CABINET_LED_COUNT,
        .led_model = LED_MODEL_WS2812,
        .color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB,
    };
    led_strip_rmt_config_t rmt_cfg = {
        .resolution_hz = 10 * 1000 * 1000,
    };
    ESP_RETURN_ON_ERROR(led_strip_new_rmt_device(&strip_cfg, &rmt_cfg, &s_strip), TAG, "led strip init");
    return led_strip_clear(s_strip);
}

static void led_show(int pos)
{
    if (!s_strip) return;
    led_strip_clear(s_strip);
    if (pos >= 0) {
        led_strip_set_pixel(s_strip, pos, 0, 40, 0);
    }
    led_strip_refresh(s_strip);
}

/* LVGL event callbacks run inside the LVGL task, which already holds the display lock. */
static void on_touch_btn(lv_event_t *e)
{
    s_touch_count++;
    lv_label_set_text_fmt(s_touch_label, "Touch OK: %d", s_touch_count);
}

static void on_led_next(lv_event_t *e)
{
    s_led_pos = (s_led_pos + 1) % CONFIG_CABINET_LED_COUNT;
    led_show(s_led_pos);
    lv_label_set_text_fmt(s_led_label, "LED %d / %d on (GPIO %d)", s_led_pos + 1,
                          CONFIG_CABINET_LED_COUNT, CONFIG_CABINET_LED_GPIO);
}

static void on_led_off(lv_event_t *e)
{
    s_led_pos = -1;
    led_show(-1);
    lv_label_set_text(s_led_label, "LED off");
}

static lv_obj_t *add_button(lv_obj_t *parent, const char *text, lv_event_cb_t cb)
{
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_size(btn, 260, 90);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lbl = lv_label_create(btn);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_28, 0);
    lv_label_set_text(lbl, text);
    lv_obj_center(lbl);
    return btn;
}

static lv_obj_t *add_label(lv_obj_t *parent, const char *text)
{
    lv_obj_t *lbl = lv_label_create(parent);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_28, 0);
    lv_label_set_text(lbl, text);
    return lbl;
}

static void build_ui(const char *sd_status)
{
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_flex_flow(scr, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(scr, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(scr, 16, 0);

    add_label(scr, "Hardware Cabinet - M0");
    s_touch_label = add_label(scr, "Touch OK: 0");
    add_button(scr, "Tap me", on_touch_btn);
    add_label(scr, sd_status);
    if (s_navigator) add_button(scr, "PCB navigator", open_navigator);
    s_led_label = add_label(scr, "LED off");

    lv_obj_t *row = lv_obj_create(scr);
    lv_obj_set_size(row, 560, 110);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    add_button(row, "LED next", on_led_next);
    add_button(row, "LED off", on_led_off);
}

void app_main(void)
{
    char sd_status[96];

    esp_err_t err = bsp_sdcard_mount();
    bool mounted = err == ESP_OK;
    if (mounted) {
        snprintf(sd_status, sizeof(sd_status), "SD card: mounted at %s", BSP_SD_MOUNT_POINT);
    } else {
        snprintf(sd_status, sizeof(sd_status), "SD card: not available (%s)", esp_err_to_name(err));
    }
    ESP_LOGI(TAG, "%s", sd_status);

    err = led_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "LED init failed: %s", esp_err_to_name(err));
    }

    log_touch_geometry();
    const bsp_display_cfg_t display_cfg = {
        .lvgl_port_cfg = ESP_LVGL_PORT_INIT_CONFIG(),
        .buffer_size = BSP_LCD_H_RES * BSP_LCD_V_RES,
        .double_buffer = true,
        .hw_cfg = {
            .dsi_bus = {.lane_bit_rate_mbps = BSP_LCD_MIPI_DSI_LANE_BITRATE_MBPS},
        },
        .flags = {.buff_spiram = true, .sw_rotate = true},
    };
    lv_display_t *disp = bsp_display_start_with_config(&display_cfg);
    if (disp == NULL) {
        ESP_LOGE(TAG, "display init failed");
        return;
    }
    bsp_display_brightness_set(100);

    bsp_display_lock(0);
    s_diagnostics = lv_screen_active();

    if (mounted) {
        s_navigator = lv_obj_create(NULL);
        if (s_navigator && !pcb_ui_create(s_navigator, BSP_SD_MOUNT_POINT, CONFIG_CABINET_PCB_FILENAME,
                                          BSP_SD_MOUNT_POINT, show_diagnostics)) {
            lv_obj_delete(s_navigator);
            s_navigator = NULL;
        }
    }
    build_ui(sd_status);
    if (s_navigator) {
        lv_screen_load(s_navigator);
        pcb_ui_open_default();
    }
    bsp_display_unlock();
    ESP_LOGI(TAG, "Cabinet UI ready");
}
