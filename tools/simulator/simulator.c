#include "pcb_ui.h"
#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *source_directory(const char *path)
{
    const char *slash = strrchr(path, '/');
    size_t len = !slash || slash == path ? 1 : (size_t)(slash-path);
    char *dir = malloc(len+1);
    if (dir) {
        memcpy(dir, slash ? path : ".", len);
        dir[len] = 0;
    }
    return dir;
}

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "Usage: %s BOARD.json EXISTING_STATE_DIRECTORY\n", argv[0]);
        return 2;
    }
    char *root = source_directory(argv[1]);
    if (!root) return 1;
    const char *name = strrchr(argv[1], '/');
    lv_init();
    lv_display_t *display = lv_sdl_window_create(800, 480);
    if (!display) return 1;
    lv_sdl_window_set_title(display, "PCB soldering navigator");
    lv_sdl_mouse_create();
    pcb_ui_create(lv_screen_active(), root, name ? name+1 : argv[1], argv[2], NULL);
    pcb_ui_open_default();
    while (lv_display_get_default()) {
        uint32_t delay = lv_timer_handler();
        SDL_Delay(delay < 20 ? delay : 20);
    }
    free(root);
    return 0;
}
