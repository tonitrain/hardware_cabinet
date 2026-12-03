#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#endif
#define _POSIX_C_SOURCE 200809L
#include "pcb_nav.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char error[128];

static void act(pcb_nav_t *nav, pcb_nav_action_t action)
{
    if (!pcb_nav_apply(nav, action, error, sizeof(error))) {
        fprintf(stderr, "navigation failed: %s\n", error);
        abort();
    }
}

static pcb_nav_t *open_nav(const pcb_board_t *b, uint64_t fingerprint, const char *base)
{
    pcb_nav_t *n = pcb_nav_open(b, fingerprint, base, error, sizeof(error));
    if (!n) fprintf(stderr, "open failed: %s\n", error);
    assert(n);
    return n;
}

static void run_nav(void)
{
    pcb_component_t parts[] = {
        {.id = "10", .reference = "U10"}, {.id = "2", .reference = "U2"},
        {.id = "3", .reference = "Mount"}
    };
    pcb_pad_t pads[] = {
        {.component = 1, .pin = "12", .id = "P1"},
        {.component = 0, .pin = "1", .id = "P5"},
        {.component = PCB_NONE, .pin = "", .id = "free"},
        {.component = 1, .pin = "2", .id = "P11"},
        {.component = 1, .pin = "2", .id = "P3"}
    };
    pcb_board_t board = {.components = parts, .component_count = 3, .pads = pads, .pad_count = 5,
                         .via_count = 1};
    pcb_nav_t *nav = open_nav(&board, 10, NULL);
    assert(pcb_nav_total(nav) == 5 && !pcb_nav_started(nav) && pcb_nav_current(nav) == PCB_NONE);
    assert(!pcb_nav_apply(nav, PCB_NAV_DONE, error, sizeof(error)) && error[0]);
    act(nav, PCB_NAV_START);
    assert(pcb_nav_current(nav) == 4);
    act(nav, PCB_NAV_UNDO);
    assert(!pcb_nav_started(nav) && !pcb_nav_can_undo(nav));
    act(nav, PCB_NAV_START);
    act(nav, PCB_NAV_SKIP);
    assert(pcb_nav_current(nav) == 3 && !pcb_nav_is_done(nav, 4));
    act(nav, PCB_NAV_UNDO);
    assert(pcb_nav_current(nav) == 4);
    act(nav, PCB_NAV_SKIP);
    const size_t expected[] = {3, 0, 1, 2, 4};
    for (size_t i = 0; i < 5; ++i) {
        assert(pcb_nav_current(nav) == expected[i]);
        act(nav, PCB_NAV_DONE);
        assert(pcb_nav_completed(nav) == i + 1 && pcb_nav_is_done(nav, expected[i]));
    }
    assert(pcb_nav_current(nav) == PCB_NONE && pcb_nav_started(nav));
    act(nav, PCB_NAV_UNDO);
    assert(pcb_nav_current(nav) == 4 && !pcb_nav_is_done(nav, 4));
    act(nav, PCB_NAV_SKIP);
    assert(pcb_nav_current(nav) == 4 && pcb_nav_completed(nav) == 4);
    assert(!pcb_nav_reset(nav, 2, error, sizeof(error)) && error[0]);
    assert(!pcb_nav_reset(nav, 3, error, sizeof(error)) && error[0]);
    assert(pcb_nav_completed(nav) == 4 && pcb_nav_current(nav) == 4 && pcb_nav_can_undo(nav));
    pcb_nav_free(nav);

    pcb_board_t empty = {0};
    nav = open_nav(&empty, 0, NULL);
    assert(!pcb_nav_apply(nav, PCB_NAV_START, NULL, 0) && !pcb_nav_started(nav));
    assert(pcb_nav_reset(nav, PCB_NONE, error, sizeof(error)) && !pcb_nav_started(nav));
    pcb_nav_free(nav);
}

static void test_storage(void)
{
    char dir[] = "/tmp/hw-nav-XXXXXX", base[96], slot0[100], slot1[100];
    assert(mkdtemp(dir));
    snprintf(base, sizeof(base), "%s/BOARD", dir);
    snprintf(slot0, sizeof(slot0), "%s.P0", base);
    snprintf(slot1, sizeof(slot1), "%s.P1", base);
    pcb_board_t *b = pcb_open("tests/fixtures/navigation.json", error, sizeof(error));
    assert(b);
    pcb_nav_t *n = open_nav(b, 300, base);
    act(n, PCB_NAV_START);     /* P0: overview -> D1.A */
    assert(pcb_nav_current(n) == 2);
    act(n, PCB_NAV_DONE);      /* P1: D1.A#1 completed */
    assert(pcb_nav_current(n) == 3);
    act(n, PCB_NAV_SKIP);      /* P0: now at R12.1 */
    assert(pcb_nav_current(n) == 0 && pcb_nav_completed(n) == 1);
    pcb_nav_free(n);
    n = open_nav(b, 301, base);
    assert(!pcb_nav_started(n) && !pcb_nav_completed(n));
    pcb_nav_free(n);
    n = open_nav(b, 300, base);
    assert(!error[0] && pcb_nav_current(n) == 0 && pcb_nav_completed(n) == 1);
    act(n, PCB_NAV_UNDO);      /* P1: undo skip */
    assert(pcb_nav_current(n) == 3);
    pcb_nav_free(n);

    /* Simulate a torn update to the newest slot. */
    assert(truncate(slot1, 17) == 0);
    n = open_nav(b, 300, base);
    assert(error[0] && pcb_nav_current(n) == 0 && pcb_nav_completed(n) == 1);
    assert(pcb_nav_can_undo(n) && pcb_nav_is_done(n, 2));
    act(n, PCB_NAV_DONE);
    assert(pcb_nav_current(n) == 1 && pcb_nav_completed(n) == 2);
    pcb_nav_free(n);
    n = open_nav(b, 300, base);
    assert(pcb_nav_completed(n) == 2 && pcb_nav_current(n) == 1);
    act(n, PCB_NAV_UNDO);
    assert(!pcb_nav_is_done(n, 0) && pcb_nav_current(n) == 0);
    pcb_nav_free(n);

    /* Corrupt the payload while leaving the header and length intact. */
    FILE *file = fopen(slot0, "rb+");
    assert(file && fseek(file, -5, SEEK_END) == 0);
    int previous = fgetc(file);
    assert(previous != EOF && fseek(file, -1, SEEK_CUR) == 0);
    assert(fputc(previous ^ 1, file) != EOF && fclose(file) == 0);
    n = open_nav(b, 300, base);
    assert(error[0] && pcb_nav_completed(n) == 2 && pcb_nav_current(n) == 1);
    /* Force the next save to fail without relying on Unix permission bits. */
    assert(unlink(slot0) == 0 && mkdir(slot0, 0700) == 0);
    assert(!pcb_nav_apply(n, PCB_NAV_DONE, error, sizeof(error)) && error[0]);
    assert(pcb_nav_completed(n) == 2 && pcb_nav_current(n) == 1 && !pcb_nav_is_done(n, 1));
    assert(!pcb_nav_reset(n, 1, error, sizeof(error)) && error[0]);
    assert(!pcb_nav_reset(n, PCB_NONE, error, sizeof(error)) && error[0]);
    assert(pcb_nav_completed(n) == 2 && pcb_nav_current(n) == 1 && pcb_nav_can_undo(n));
    assert(pcb_nav_is_done(n, 0) && pcb_nav_is_done(n, 2));
    assert(rmdir(slot0) == 0);
    act(n, PCB_NAV_UNDO);
    assert(pcb_nav_current(n) == 0 && pcb_nav_completed(n) == 1);
    pcb_nav_free(n);
    n = open_nav(b, 300, base);
    assert(!pcb_nav_can_undo(n) && pcb_nav_current(n) == 0);
    pcb_nav_free(n);
    assert(unlink(slot0) == 0 && unlink(slot1) == 0 && rmdir(dir) == 0);
    pcb_free(b);
}

static void reset_progress(void)
{
    char dir[] = "/tmp/hw-nav-reset-XXXXXX", base[96], slot0[100], slot1[100];
    assert(mkdtemp(dir));
    snprintf(base, sizeof(base), "%s/BOARD", dir);
    snprintf(slot0, sizeof(slot0), "%s.P0", base);
    snprintf(slot1, sizeof(slot1), "%s.P1", base);
    pcb_board_t *board = pcb_open("tests/fixtures/navigation.json", error, sizeof(error));
    assert(board);
    pcb_nav_t *n = open_nav(board, 300, base);
    act(n, PCB_NAV_START);
    while (pcb_nav_current(n) != PCB_NONE) act(n, PCB_NAV_DONE);
    assert(pcb_nav_completed(n) == 5);

    /* Reopen a completed component while the rest of the board stays done. */
    assert(pcb_nav_reset(n, 1, error, sizeof(error)) && !error[0]);
    pcb_nav_free(n);
    n = open_nav(board, 300, base);
    assert(!error[0] && !pcb_nav_can_undo(n) && pcb_nav_current(n) == 2);
    assert(pcb_nav_completed(n) == 3 && !pcb_nav_is_done(n, 2) && !pcb_nav_is_done(n, 3));
    assert(pcb_nav_is_done(n, 0) && pcb_nav_is_done(n, 1) && pcb_nav_is_done(n, 4));
    act(n, PCB_NAV_SKIP);
    act(n, PCB_NAV_DONE);
    assert(pcb_nav_completed(n) == 4 && pcb_nav_is_done(n, 3));
    assert(pcb_nav_reset(n, 1, error, sizeof(error)));
    assert(pcb_nav_completed(n) == 3 && pcb_nav_current(n) == 2 && !pcb_nav_is_done(n, 3));
    act(n, PCB_NAV_DONE);
    act(n, PCB_NAV_DONE);
    assert(pcb_nav_current(n) == PCB_NONE && pcb_nav_completed(n) == 5);

    assert(pcb_nav_reset(n, PCB_NONE, error, sizeof(error)));
    pcb_nav_free(n);
    n = open_nav(board, 300, base);
    assert(!error[0] && !pcb_nav_started(n) && !pcb_nav_can_undo(n));
    assert(!pcb_nav_completed(n) && pcb_nav_current(n) == PCB_NONE);
    for (size_t i = 0; i < board->pad_count; ++i) assert(!pcb_nav_is_done(n, i));
    /* An untouched component can also be selected to start at either end of the queue. */
    assert(pcb_nav_reset(n, 0, error, sizeof(error)) && pcb_nav_current(n) == 0);
    assert(!pcb_nav_completed(n) && pcb_nav_started(n));
    pcb_nav_free(n);
    pcb_free(board);
    assert(unlink(slot0) == 0 && unlink(slot1) == 0 && rmdir(dir) == 0);
}

int main(void)
{
    run_nav();
    test_storage();
    reset_progress();
    puts("PCB navigation tests passed.");
    return 0;
}
