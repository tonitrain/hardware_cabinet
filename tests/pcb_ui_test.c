#define _POSIX_C_SOURCE 200809L
#include "pcb_ui.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>

static uint16_t frame[480][800];
static void flush(lv_display_t *d, const lv_area_t *a, uint8_t *pixels)
{
    (void)a; (void)pixels; lv_display_flush_ready(d);
}

static lv_obj_t *find_label(lv_obj_t *o, const char *text)
{
    if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) return NULL;
    if (lv_obj_check_type(o, &lv_label_class) && strstr(lv_label_get_text(o), text)) return o;
    for (uint32_t i=0; i<lv_obj_get_child_count(o); ++i) {
        lv_obj_t *hit = find_label(lv_obj_get_child(o, i), text);
        if (hit) return hit;
    }
    return NULL;
}

static lv_obj_t *shown(const char *s)
{
    lv_obj_t *o = find_label(lv_screen_active(), s);
    if (!o) fprintf(stderr, "Missing UI text: %s\n", s);
    assert(o);
    return o;
}

static void click(const char *s)
{
    lv_obj_t *b = lv_obj_get_parent(shown(s));
    assert(lv_obj_check_type(b, &lv_button_class) && !lv_obj_has_state(b, LV_STATE_DISABLED));
    lv_obj_send_event(b, LV_EVENT_CLICKED, NULL);
    lv_refr_now(NULL);
}

static unsigned color_count(uint32_t rgb)
{
    uint16_t color = lv_color_to_u16(lv_color_hex(rgb));
    unsigned result = 0;
    for (size_t y=0; y<480; ++y)
        for (size_t x=0; x<800; ++x)
            if (frame[y][x] == color) ++result;
    return result;
}

int main(int argc, char **argv)
{
    if (argc != 2) { fprintf(stderr, "Usage: pcb_ui_test EMPTY_STATE_DIRECTORY\n"); return 2; }
    lv_init();
    lv_display_t *display = lv_display_create(800, 480);
    lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_flush_cb(display, flush);
    lv_display_set_buffers(display, frame, NULL, sizeof(frame), LV_DISPLAY_RENDER_MODE_DIRECT);
    assert(pcb_ui_create(lv_screen_active(), "tests/fixtures", "navigation.json", argv[1], NULL));
    pcb_ui_open_default(); lv_refr_now(NULL);
    shown("2 components"); shown("0 / 5");
    click("Start soldering"); shown("gge21"); shown("Side: back");
    assert(color_count(0xffda48)>80);
    click("Net: off"); shown("Net: whole");
    assert(color_count(0x30e3ef)>20);
    click("Net: whole"); shown("Net: local");
    click("Done + next"); shown("Unassigned net"); shown("gge22");
    click("Skip"); shown("gge12"); shown("Side: front");
    click("Done + next"); shown("gge13"); shown("2 / 5");
    click("Undo"); shown("gge12"); shown("1 / 5");
    click("Files"); click("navigation.json"); shown("gge12"); shown("1 / 5");
    click("Layer: top"); shown("Layer: bottom");
    click("Layer: bottom"); shown("Layer: inner 1");
    click("Side: front"); shown("Side: back");
    click("Fit"); click("+"); click("-"); click("Locate"); shown("Side: front");
    click("Done + next"); click("Done + next"); click("Done + next"); shown("gge22");
    click("Done + next"); shown("All 5 pads completed");
    click("Undo"); shown("gge22"); shown("4 / 5");
    puts("LVGL navigator workflow passed.");
    return 0;
}
