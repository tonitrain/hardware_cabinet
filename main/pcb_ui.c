#include "pcb_ui.h"
#include "pcb_nav.h"
#include "pcb_store.h"
#include "pcb_trace.h"
#include "pcb_view.h"
#include <dirent.h>
#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

enum { NET_OFF, NET_WHOLE, NET_LOCAL };
typedef enum { ADVANCE, SKIP, UNDO, NETWORK, FLIP, LAYER, FIT, FOCUS, ZOOM_IN,
               ZOOM_OUT, FILES, BACK, CANCEL, RESET_PROGRESS, RESET_BOARD,
               RESET_CONFIRM, RESET_CANCEL, ACTION_COUNT } action_t;
static struct {
    lv_obj_t *screen, *workspace, *picker, *list, *message, *title, *progress, *map, *detail;
    lv_obj_t *reset_page, *reset_prompt, *reset_list;
    size_t reset_component;
    lv_obj_t *buttons[ACTION_COUNT];
    const char *root, *initial, *state_dir;
    void (*back)(void);
    pcb_file_t file;
    pcb_nav_t *nav;
    pcb_scene_t *scene;
    pcb_trace_t *trace;
    pcb_view_t view;
    lv_draw_buf_t *bitmap;
    int net_mode;
    bool copper[53];
    bool pan_pending;
} ui;

static void color(lv_obj_t *o, uint32_t rgb)
{
    lv_obj_set_style_bg_color(o, lv_color_hex(rgb), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
}

static void panel(lv_obj_t *o, lv_flex_flow_t flow, int gap)
{
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(o, flow);
    lv_obj_set_style_pad_gap(o, gap, 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
}

static lv_obj_t *label(lv_obj_t *parent, const char *s, uint32_t rgb)
{
    lv_obj_t *o = lv_label_create(parent);
    lv_label_set_text(o, s);
    lv_obj_set_style_text_color(o, lv_color_hex(rgb), 0);
    return o;
}

static void on_action(lv_event_t *e);

static lv_obj_t *button(lv_obj_t *parent, action_t action, const char *s, bool primary)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_height(b, 40);
    lv_obj_set_width(b, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_hor(b, 13, 0);
    lv_obj_set_style_radius(b, 6, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_opa(b, LV_OPA_50, LV_STATE_DISABLED);
    color(b, primary ? 0x28675d : 0x263a44);
    lv_obj_t *l = label(b, s, 0xf0f5f7);
    lv_obj_center(l);
    lv_obj_add_event_cb(b, on_action, LV_EVENT_CLICKED, (void *)(uintptr_t)action);
    ui.buttons[action] = b;
    return b;
}

static void caption(action_t a, const char *s)
{
    lv_label_set_text(lv_obj_get_child(ui.buttons[a], 0), s);
}

static void enabled(action_t a, bool yes)
{
    if (yes) lv_obj_remove_state(ui.buttons[a], LV_STATE_DISABLED);
    else lv_obj_add_state(ui.buttons[a], LV_STATE_DISABLED);
}

static void layout_view(void)
{
    lv_obj_update_layout(ui.screen);
    pcb_view_fit(&ui.view, ui.scene, lv_obj_get_width(ui.map), lv_obj_get_height(ui.map));
}

static void focus(void)
{
    size_t pad = pcb_nav_current(ui.nav);
    if (pad != PCB_NONE) pcb_view_focus(&ui.view, ui.scene, pad);
}

static void refresh_trace(void)
{
    pcb_trace_free(ui.trace);
    ui.trace = NULL;
    size_t current = pcb_nav_current(ui.nav);
    if (ui.net_mode == NET_LOCAL && current != PCB_NONE && ui.file.board->pads[current].net != PCB_NONE)
        ui.trace = pcb_trace_build(ui.file.board, current);
}

static void render_map(void);

static void refresh(bool redraw)
{
    pcb_board_t *b = ui.file.board;
    size_t pad = pcb_nav_current(ui.nav), total = pcb_nav_total(ui.nav);
    bool started = pcb_nav_started(ui.nav);
    char text[384];
    snprintf(text, sizeof(text), "%zu / %zu", pcb_nav_completed(ui.nav), total);
    lv_label_set_text(ui.progress, text);
    caption(ADVANCE, started ? "Done + next" : "Start soldering");
    enabled(ADVANCE, total && (!started || pad != PCB_NONE));
    enabled(SKIP, pad != PCB_NONE);
    enabled(UNDO, pcb_nav_can_undo(ui.nav));
    enabled(RESET_PROGRESS, total > 0);
    enabled(FOCUS, pad != PCB_NONE);
    enabled(NETWORK, pad != PCB_NONE && b->pads[pad].net != PCB_NONE);
    caption(NETWORK, ui.net_mode == NET_OFF ? "Net: off" :
                     ui.file.gerber ? "Net: pads" : ui.net_mode == NET_WHOLE ? "Net: whole" : "Net: local");
    caption(FLIP, ui.view.bottom ? "Side: back" : "Side: front");
    snprintf(text, sizeof(text), "Layer: %s", ui.view.layer == 1 ? "top" : "bottom");
    if (ui.view.layer > 2) snprintf(text, sizeof(text), "Layer: inner %d", ui.view.layer-20);
    caption(LAYER, text);
    if (pad != PCB_NONE) {
        const pcb_pad_t *p = b->pads + pad;
        const pcb_component_t *owner = p->component != PCB_NONE ? b->components+p->component : NULL;
        const char *ref = !owner ? "Free pad" : owner->reference[0] ? owner->reference : owner->id;
        snprintf(text, sizeof(text), "%s   /   Pin %s   /   %s   /   %s", ref,
                 *p->pin ? p->pin : "-", p->net == PCB_NONE ? "Unassigned net" : b->nets[p->net], p->id);
        if (ui.net_mode == NET_LOCAL && p->net != PCB_NONE) {
            size_t used = strlen(text);
            if (!ui.trace) snprintf(text+used, sizeof(text)-used, "   |   Trace unavailable");
            else if (ui.trace->uncertain) snprintf(text+used, sizeof(text)-used,
                     "   |   %zu unconfirmed", ui.trace->uncertain);
        }
    } else if (started) {
        snprintf(text, sizeof(text), "All %zu pads completed", total);
    } else {
        snprintf(text, sizeof(text), "%zu components   /   %zu pads   /   %zu nets",
                 b->component_count, b->pad_count, b->net_count);
    }
    lv_label_set_text(ui.detail, text);
    lv_obj_update_layout(ui.screen);
    if (redraw || ui.pan_pending || !ui.bitmap ||
        (int)ui.bitmap->header.w != lv_obj_get_width(ui.map) ||
        (int)ui.bitmap->header.h != lv_obj_get_height(ui.map)) render_map();
}

typedef struct {
    lv_layer_t layer;
    uint8_t *pixels;
    int width, height, stride;
    int *left, *right;
} draw_ctx_t;

/* Rasterize a rounded stroke a scanline at a time. A real board can have
 * tens of thousands of outline segments in view; this keeps the LVGL draw
 * queue bounded by the visible labels and a single RGB565 board image. */
static void paint_line(void *arg, int x1, int y1, int x2, int y2, int width, uint32_t rgb)
{
    draw_ctx_t *d = arg;
    int dx = abs(x2-x1), dy = -abs(y2-y1), error = dx+dy;
    int sx = x1 < x2 ? 1 : -1, sy = y1 < y2 ? 1 : -1;
    int radius = width/2, spans[33];
    if (radius > 32) radius = 32;
    for (int i = 0; i <= radius; ++i)
        spans[i] = (int)sqrtf((float)(radius*radius-i*i));
    uint16_t color = lv_color_to_u16(lv_color_hex(rgb));
    bool merge_rows = radius > 1 && d->left;
    int first = (y1 < y2 ? y1 : y2) - radius;
    int last = (y1 > y2 ? y1 : y2) + radius;
    if (first < 0) first = 0;
    if (last >= d->height) last = d->height - 1;
    if (merge_rows) {
        for (int y = first; y <= last; ++y) {
            d->left[y] = d->width;
            d->right[y] = -1;
        }
    }
    for (;;) {
        for (int row = -radius; row <= radius; ++row) {
            int y = y1 + row;
            if (y < 0 || y >= d->height) continue;
            int half = spans[abs(row)];
            int left = x1-half, right = x1+half;
            if (left < 0) left = 0;
            if (right >= d->width) right = d->width-1;
            if (merge_rows) {
                if (left < d->left[y]) d->left[y] = left;
                if (right > d->right[y]) d->right[y] = right;
            } else {
                uint16_t *pixels = (uint16_t *)(d->pixels + y*d->stride);
                for (int x = left; x <= right; ++x) pixels[x] = color;
            }
        }
        if (x1 == x2 && y1 == y2) break;
        int twice = 2*error;
        if (twice >= dy) { error += dy; x1 += sx; }
        if (twice <= dx) { error += dx; y1 += sy; }
    }
    if (merge_rows) {
        for (int y = first; y <= last; ++y) {
            uint16_t *pixels = (uint16_t *)(d->pixels + y*d->stride);
            for (int x = d->left[y]; x <= d->right[y]; ++x) pixels[x] = color;
        }
    }
}

static void paint_text(void *arg, int x, int y, const char *value, uint32_t rgb)
{
    draw_ctx_t *ctx = arg;
    lv_draw_label_dsc_t d;
    lv_draw_label_dsc_init(&d);
    d.text = value;
    d.color = lv_color_hex(rgb);
    d.flag = LV_TEXT_FLAG_EXPAND;
    lv_area_t area = {x, y, ctx->width-1, y+22};
    lv_draw_label(&ctx->layer, &d, &area);
}

static void render_map(void)
{
    if (!ui.scene) return;
    ui.pan_pending = false;
    lv_obj_update_layout(ui.screen);
    int w = lv_obj_get_width(ui.map), h = lv_obj_get_height(ui.map);
    if (w <= 0 || h <= 0) return;
    if (!ui.bitmap || (int)ui.bitmap->header.w != w || (int)ui.bitmap->header.h != h) {
        lv_draw_buf_t *buf = lv_draw_buf_create(w, h, LV_COLOR_FORMAT_RGB565, 0);
        if (!buf) { lv_label_set_text(ui.detail, "Out of memory drawing board"); return; }
        lv_canvas_set_draw_buf(ui.map, buf);
        if (ui.bitmap) lv_draw_buf_destroy(ui.bitmap);
        ui.bitmap = buf;
    }
    ui.view.width = w; ui.view.height = h;
    draw_ctx_t ctx = {.pixels=ui.bitmap->data, .stride=ui.bitmap->header.stride, .width=w, .height=h};
    int *rows = malloc(2 * h * sizeof(*rows));
    if (rows) { ctx.left = rows; ctx.right = rows + h; }
#if LV_USE_PPA
    lv_canvas_init_layer(ui.map, &ctx.layer);
    lv_draw_rect_dsc_t background;
    lv_draw_rect_dsc_init(&background);
    background.bg_color = lv_color_hex(PCB_COLOR_BOARD);
    const lv_area_t area = {0, 0, w - 1, h - 1};
    lv_draw_rect(&ctx.layer, &background, &area);
    lv_canvas_finish_layer(ui.map, &ctx.layer);
#else
    lv_canvas_fill_bg(ui.map, lv_color_hex(PCB_COLOR_BOARD), LV_OPA_COVER);
#endif
    lv_canvas_init_layer(ui.map, &ctx.layer);
    pcb_painter_t painter = { &ctx, paint_line, paint_text };
    pcb_trace_t *t = ui.trace;
    bool highlight = ui.net_mode == NET_WHOLE || (ui.net_mode == NET_LOCAL && t);
    pcb_view_draw(ui.scene, &ui.view, pcb_nav_current(ui.nav), highlight,
                  t ? t->pads : NULL, t ? t->vias : NULL, t ? t->graphics : NULL, &painter);
    lv_canvas_finish_layer(ui.map, &ctx.layer);
    free(rows);
    lv_obj_invalidate(ui.map);
}

static void drag(lv_event_t *e)
{
    lv_point_t delta;
    lv_indev_t *indev = lv_indev_active();
    if (!indev || !ui.scene) return;
    lv_indev_get_vect(indev, &delta);
    if (!delta.x && !delta.y) return;
    pcb_view_pan(&ui.view, delta.x, delta.y);
    (void)e;
    ui.pan_pending = true;
    lv_obj_invalidate(ui.map);
}

static void prepare_frame(lv_event_t *e)
{
    (void)e;
    if (ui.pan_pending && !lv_obj_has_flag(ui.workspace, LV_OBJ_FLAG_HIDDEN)) render_map();
}

static char *join(const char *dir, const char *name)
{
    size_t n = strlen(dir) + strlen(name) + 2;
    char *path = malloc(n);
    if (path) snprintf(path, n, "%s/%s", dir, name);
    return path;
}

static void load_board(const char *name)
{
    char error[256] = "";
    char *path = join(ui.root, name);
    if (!path) { lv_label_set_text(ui.message, "Out of memory"); return; }
    pcb_file_t file;
    uint32_t load_started = lv_tick_get();
    if (!pcb_file_load(&file, path, ui.state_dir, error, sizeof(error))) {
        printf("PCB open failed (%s)\n", error);
        lv_label_set_text(ui.message, error); free(path); return;
    }
    pcb_nav_t *nav = pcb_nav_open(file.board, file.version, file.base, error, sizeof(error));
    pcb_scene_t *scene = nav ? pcb_scene_create(file.board) : NULL;
    if (!scene) {
        if (nav) snprintf(error, sizeof(error), "Out of memory preparing board geometry");
        printf("PCB navigation failed: %s: %s\n", path, error);
        lv_label_set_text(ui.message, error);
        pcb_nav_free(nav); pcb_file_close(&file); free(path); return;
    }
    pcb_trace_free(ui.trace); ui.trace = NULL;
    pcb_scene_free(ui.scene); pcb_nav_free(ui.nav); pcb_file_close(&ui.file); free(path);
    ui.file = file; ui.nav = nav; ui.scene = scene; ui.net_mode = NET_OFF;
    printf("PCB %s (%s, %lu ms to prepare): %zu components, %zu pads, %zu nets, %zu vias, %zu graphics\n", name,
           file.cache_hit ? "cached" : "parsed", (unsigned long)lv_tick_elaps(load_started), file.board->component_count,
           file.board->pad_count, file.board->net_count, file.board->via_count, file.board->graphic_count);
    memset(ui.copper, 0, sizeof(ui.copper));
    ui.copper[1] = ui.copper[2] = true;
    for (size_t i = 0; i < file.board->graphic_count; ++i) {
        int layer = file.board->graphics[i].layer;
        if (layer >= 21 && layer <= 52) ui.copper[layer] = true;
    }
    for (size_t i = 0; i < file.board->pad_count; ++i) {
        int layer = file.board->pads[i].layer;
        if (layer >= 21 && layer <= 52) ui.copper[layer] = true;
    }
    lv_obj_add_flag(ui.picker, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(ui.workspace, LV_OBJ_FLAG_HIDDEN);
    lv_label_set_text(ui.title, name);
    layout_view(); focus(); refresh(true);
    if (*file.warning || *error) lv_label_set_text(ui.detail, *error ? error : file.warning);
}

static void select_file(lv_event_t *e)
{
    lv_obj_t *b = lv_event_get_target(e);
    load_board(lv_label_get_text(lv_obj_get_child(b, 0)));
}

static void file_button(const char *name)
{
    lv_obj_t *b = lv_button_create(ui.list);
    lv_obj_set_width(b, lv_pct(100));
    color(b, 0x263a44);
    label(b, name, 0xf0f5f7);
    lv_obj_add_event_cb(b, select_file, LV_EVENT_CLICKED, NULL);
}

static bool list_files(void)
{
    lv_obj_add_flag(ui.reset_page, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(ui.workspace, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(ui.picker, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clean(ui.list);
    lv_label_set_text(ui.message, "Choose a PCB source");
    enabled(CANCEL, ui.scene != NULL);
    size_t count = 0;
    bool has_default = false;
    if (*ui.initial) {
        char *path = join(ui.root, ui.initial);
        struct stat st;
        if (path && stat(path, &st) == 0 && S_ISREG(st.st_mode)) {
            file_button(ui.initial);
            ++count;
            has_default = true;
        }
        free(path);
    }
    DIR *dir = opendir(ui.root);
    if (!dir) { lv_label_set_text(ui.message, strerror(errno)); return has_default; }
    struct dirent *ent;
    while ((ent = readdir(dir))) {
        const char *s = ent->d_name, *ext = strrchr(s, '.');
        printf("SD entry: %s%s\n", s, ent->d_type == DT_DIR ? "/" : "");
        if (s[0] == '.' || !ext || (strcasecmp(ext, ".json") && strcasecmp(ext, ".zip")) ||
            !strcmp(s, ui.initial)) continue;
        char *path = join(ui.root, s);
        struct stat st;
        if (path && stat(path, &st) == 0 && S_ISREG(st.st_mode)) { file_button(s); ++count; }
        free(path);
    }
    closedir(dir);
    if (!count) lv_label_set_text(ui.message,
        "Copy an EasyEDA PCB JSON or a Gerber ZIP to the SD card root.");
    return has_default;
}

void pcb_ui_files(void)
{
    list_files();
}

void pcb_ui_open_default(void)
{
    if (list_files()) {
        load_board(ui.initial);
    } else if (*ui.initial && lv_obj_get_child_count(ui.list) == 1) {
        lv_obj_t *only = lv_obj_get_child(ui.list, 0);
        const char *name = lv_label_get_text(lv_obj_get_child(only, 0));
        const char *ext = strrchr(name, '.');
        if (ext && !strcasecmp(ext, ".zip")) load_board(name);
    }
}

static const char *component_name(size_t index)
{
    const pcb_component_t *part = &ui.file.board->components[index];
    return *part->reference ? part->reference : part->id;
}

static void confirm_reset(size_t component)
{
    ui.reset_component = component;
    lv_obj_add_flag(ui.reset_list, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(ui.buttons[RESET_BOARD], LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(ui.buttons[RESET_CONFIRM], LV_OBJ_FLAG_HIDDEN);
    if (component == PCB_NONE) {
        lv_label_set_text_fmt(ui.reset_prompt, "Reset all %zu pads on this board and return to the start?",
                              pcb_nav_total(ui.nav));
        caption(RESET_CONFIRM, "Reset board");
    } else {
        lv_label_set_text_fmt(ui.reset_prompt, "Mark all pads on %s as unfinished and resume at its first pin?",
                              component_name(component));
        caption(RESET_CONFIRM, "Mark unfinished");
    }
}

static void select_reset_component(lv_event_t *e)
{
    confirm_reset((size_t)(uintptr_t)lv_event_get_user_data(e));
}

static void open_reset_menu(void)
{
    lv_obj_clean(ui.reset_list);
    lv_obj_remove_flag(ui.reset_list, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(ui.buttons[RESET_BOARD], LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(ui.buttons[RESET_CONFIRM], LV_OBJ_FLAG_HIDDEN);
    lv_label_set_text(ui.reset_prompt, "Reset progress for a component or the entire board");
    const pcb_board_t *b = ui.file.board;
    size_t total = pcb_nav_total(ui.nav), pos = 0;
    while (pos < total) {
        size_t pad = pcb_nav_pad_at(ui.nav, pos);
        size_t owner = b->pads[pad].component;
        if (owner == PCB_NONE) break; /* Free pads follow components in navigation order. */
        size_t first = pos, done = 0;
        do {
            done += pcb_nav_is_done(ui.nav, pad);
            pad = pcb_nav_pad_at(ui.nav, ++pos);
        } while (pad != PCB_NONE && b->pads[pad].component == owner);
        lv_obj_t *row = lv_button_create(ui.reset_list);
        lv_obj_set_size(row, lv_pct(100), 44);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        color(row, 0x263a44);
        lv_obj_t *name = label(row, component_name(owner), 0xf0f5f7);
        lv_obj_set_flex_grow(name, 1);
        lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
        lv_obj_t *status = label(row, "", 0xb6ccca);
        lv_label_set_text_fmt(status, "%zu / %zu done", done, pos - first);
        lv_obj_add_event_cb(row, select_reset_component, LV_EVENT_CLICKED, (void *)(uintptr_t)owner);
    }
    lv_obj_add_flag(ui.workspace, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(ui.reset_page, LV_OBJ_FLAG_HIDDEN);
    lv_obj_scroll_to_y(ui.reset_list, 0, LV_ANIM_OFF);
}

static void close_reset_menu(void)
{
    lv_obj_add_flag(ui.reset_page, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(ui.workspace, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clean(ui.reset_list);
}

static void on_action(lv_event_t *e)
{
    action_t a = (action_t)(uintptr_t)lv_event_get_user_data(e);
    bool redraw = true;
    if (a == BACK) { if (ui.back) ui.back(); return; }
    if (a == FILES) { pcb_ui_files(); return; }
    if (!ui.scene) return;
    if (a == CANCEL) {
        lv_obj_add_flag(ui.picker, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(ui.workspace, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    switch (a) {
    case RESET_PROGRESS: open_reset_menu(); return;
    case RESET_BOARD: confirm_reset(PCB_NONE); return;
    case RESET_CANCEL: close_reset_menu(); return;
    case RESET_CONFIRM: {
        char error[160];
        if (!pcb_nav_reset(ui.nav, ui.reset_component, error, sizeof(error))) {
            const char *target = ui.reset_component == PCB_NONE ? "Entire board" : component_name(ui.reset_component);
            lv_label_set_text_fmt(ui.reset_prompt, "%s: %s. Retry or cancel.", target, error);
            return;
        }
        close_reset_menu();
        if (ui.reset_component == PCB_NONE) {
            ui.net_mode = NET_OFF;
            layout_view();
        } else focus();
        refresh_trace();
        break;
    }
    case ADVANCE: case SKIP: case UNDO: {
        pcb_nav_action_t action = a == SKIP ? PCB_NAV_SKIP : a == UNDO ? PCB_NAV_UNDO :
                                  pcb_nav_started(ui.nav) ? PCB_NAV_DONE : PCB_NAV_START;
        char error[160];
        size_t previous = pcb_nav_current(ui.nav);
        if (!pcb_nav_apply(ui.nav, action, error, sizeof(error))) { lv_label_set_text(ui.detail, error); return; }
        size_t current = pcb_nav_current(ui.nav);
        const pcb_pad_t *pads = ui.file.board->pads;
        if (current == PCB_NONE) layout_view();
        else if (previous == PCB_NONE || pads[current].component == PCB_NONE ||
                 pads[current].component != pads[previous].component) focus();
        else if (ui.net_mode == NET_OFF) redraw = false;
        refresh_trace();
        break;
    }
    case NETWORK:
        ui.net_mode = (ui.net_mode + 1) % (ui.file.gerber ? 2 : 3);
        refresh_trace();
        break;
    case FLIP: ui.view.bottom = !ui.view.bottom; ui.view.layer = ui.view.bottom ? PCB_BOTTOM : PCB_TOP; break;
    case LAYER:
        do { ui.view.layer = ui.view.layer % 52 + 1; } while (!ui.copper[ui.view.layer]);
        break;
    case FIT: {
        bool bottom = ui.view.bottom;
        int layer = ui.view.layer;
        layout_view(); ui.view.bottom = bottom; ui.view.layer = layer; break;
    }
    case FOCUS: focus(); break;
    case ZOOM_IN: pcb_view_zoom(&ui.view, 1.5); break;
    case ZOOM_OUT: pcb_view_zoom(&ui.view, 1/1.5); break;
    default: return;
    }
    refresh(redraw);
}

bool pcb_ui_create(lv_obj_t *screen, const char *root, const char *initial,
                   const char *state_dir, void (*back)(void))
{
    if (ui.screen) return false;
    ui.screen = screen; ui.root = root; ui.initial = initial; ui.state_dir = state_dir; ui.back = back;
    lv_display_add_event_cb(lv_obj_get_display(screen), prepare_frame, LV_EVENT_REFR_START, NULL);
    color(screen, 0x101b21);
    lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
    ui.workspace = lv_obj_create(screen);
    panel(ui.workspace, LV_FLEX_FLOW_COLUMN, 6);
    lv_obj_set_height(ui.workspace, lv_pct(100));
    lv_obj_set_style_pad_all(ui.workspace, 10, 0);
    lv_obj_t *header = lv_obj_create(ui.workspace);
    panel(header, LV_FLEX_FLOW_ROW, 8);
    lv_obj_set_flex_align(header, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    button(header, FILES, "Files", false);
    ui.title = label(header, "", 0xebf3f4);
    lv_obj_set_flex_grow(ui.title, 1);
    lv_obj_set_style_text_font(ui.title, &lv_font_montserrat_20, 0);
    lv_label_set_long_mode(ui.title, LV_LABEL_LONG_DOT);
    ui.progress = label(header, "", PCB_COLOR_TARGET);
    ui.map = lv_canvas_create(ui.workspace);
    lv_obj_remove_style_all(ui.map);
    lv_obj_set_width(ui.map, lv_pct(100)); lv_obj_set_flex_grow(ui.map, 1);
    color(ui.map, PCB_COLOR_BOARD);
    lv_obj_remove_flag(ui.map, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(ui.map, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(ui.map, drag, LV_EVENT_PRESSING, NULL);
    ui.detail = label(ui.workspace, "", 0xffdd82);
    lv_obj_set_width(ui.detail, lv_pct(100));
    lv_label_set_long_mode(ui.detail, LV_LABEL_LONG_WRAP);
    lv_obj_t *views = lv_obj_create(ui.workspace);
    panel(views, LV_FLEX_FLOW_ROW_WRAP, 5);
    button(views, FLIP, "Side: front", false); button(views, LAYER, "Layer: top", false);
    button(views, NETWORK, "Net: off", false); button(views, FIT, "Fit", false);
    button(views, FOCUS, "Locate", false);
    button(views, ZOOM_OUT, "-", false); button(views, ZOOM_IN, "+", false);
    lv_obj_t *actions = lv_obj_create(ui.workspace);
    panel(actions, LV_FLEX_FLOW_ROW_WRAP, 5);
    button(actions, ADVANCE, "Start soldering", true); button(actions, SKIP, "Skip", false);
    button(actions, UNDO, "Undo", false);
    button(actions, RESET_PROGRESS, "Reset progress", false);

    ui.reset_page = lv_obj_create(screen);
    panel(ui.reset_page, LV_FLEX_FLOW_COLUMN, 10);
    color(ui.reset_page, 0x101b21);
    lv_obj_set_height(ui.reset_page, lv_pct(100));
    lv_obj_set_style_pad_all(ui.reset_page, 16, 0);
    ui.reset_prompt = label(ui.reset_page, "", 0xebf3f4);
    lv_obj_set_width(ui.reset_prompt, lv_pct(100));
    lv_label_set_long_mode(ui.reset_prompt, LV_LABEL_LONG_WRAP);
    ui.reset_list = lv_obj_create(ui.reset_page);
    panel(ui.reset_list, LV_FLEX_FLOW_COLUMN, 5);
    lv_obj_add_flag(ui.reset_list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(ui.reset_list, LV_DIR_VER);
    lv_obj_set_flex_grow(ui.reset_list, 1);
    lv_obj_t *reset_actions = lv_obj_create(ui.reset_page);
    panel(reset_actions, LV_FLEX_FLOW_ROW, 8);
    button(reset_actions, RESET_BOARD, "Entire board", false);
    button(reset_actions, RESET_CONFIRM, "Mark unfinished", true);
    button(reset_actions, RESET_CANCEL, "Cancel", false);
    lv_obj_add_flag(ui.reset_page, LV_OBJ_FLAG_HIDDEN);

    ui.picker = lv_obj_create(screen);
    panel(ui.picker, LV_FLEX_FLOW_COLUMN, 10);
    color(ui.picker, 0x101b21);
    lv_obj_set_height(ui.picker, lv_pct(100));
    lv_obj_set_style_pad_all(ui.picker, 16, 0);
    ui.message = label(ui.picker, "", 0xebf3f4);
    lv_obj_set_width(ui.message, lv_pct(100));
    ui.list = lv_obj_create(ui.picker);
    panel(ui.list, LV_FLEX_FLOW_COLUMN, 7);
    lv_obj_add_flag(ui.list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_grow(ui.list, 1);
    lv_obj_t *row = lv_obj_create(ui.picker);
    panel(row, LV_FLEX_FLOW_ROW, 8);
    button(row, CANCEL, "Resume board", false);
    if (back) button(row, BACK, "Diagnostics", false);
    lv_obj_add_flag(ui.workspace, LV_OBJ_FLAG_HIDDEN);
    return true;
}
