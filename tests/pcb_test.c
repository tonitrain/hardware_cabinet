#include "pcb.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static const pcb_graphic_t *graphic(const pcb_board_t *board, const char *id)
{
    for (size_t i = 0; i < board->graphic_count; ++i) {
        if (strcmp(board->graphics[i].id, id) == 0) return &board->graphics[i];
    }
    assert(0 && "missing expected graphic");
    return NULL;
}

static void navigation_fixture(void)
{
    char error[160];
    pcb_board_t *board = pcb_open("tests/fixtures/navigation.json", error, sizeof(error));
    if (!board) fprintf(stderr, "navigation fixture: %s\n", error);
    assert(board);
    assert(board->component_count == 2 && board->pad_count == 5);
    assert(board->via_count == 0 && board->vias == NULL);
    assert(board->net_count == 2 && board->skipped_shapes == 1);
    assert(board->layer_count == 7);
    assert(board->layers[6].id == 21 && strcmp(board->layers[6].name, "Inner1") == 0);

    const pcb_component_t *r = &board->components[0], *diode = &board->components[1];
    assert(strcmp(r->reference, "R12") == 0 && strcmp(r->package, "RES-0603") == 0);
    assert(r->layer == PCB_TOP && r->rotation == 90 && r->origin.x == 100 && r->origin.y == 80);
    assert(strcmp(diode->reference, "D1") == 0 && strcmp(diode->id, "gge20") == 0);
    assert(diode->layer == PCB_BOTTOM && diode->rotation == 180);

    const pcb_pad_t *p = board->pads;
    assert(p[0].component == 0 && p[1].component == 0);
    assert(p[0].center.x == 100 && p[0].center.y == 77 && p[0].rotation == 90);
    assert(p[0].width == 5 && p[0].height == 3 && p[0].layer == PCB_TOP);
    assert(p[0].net < board->net_count && p[1].net < board->net_count);
    assert(strcmp(board->nets[p[0].net], "3V3") == 0 && strcmp(board->nets[p[1].net], "LED_A") == 0);
    assert(p[2].component == 1 && p[3].component == 1 && p[2].net == p[1].net);
    assert(strcmp(p[2].pin, "A") == 0 && strcmp(p[2].pin, p[3].pin) == 0);
    assert(strcmp(p[2].id, "gge21") == 0 && strcmp(p[3].id, "gge22") == 0);
    assert(p[2].layer == PCB_BOTTOM && p[2].center.x == 117 && p[2].center.y == 80);
    assert(p[2].outline.count == 4 && p[2].outline.items[0].x == 115);
    assert(p[3].net == PCB_NONE && p[3].layer == PCB_MULTILAYER && p[3].plated == 'Y');
    assert(p[3].hole_radius == 1 && p[3].slot_length == 4 && p[3].slot.count == 2);
    assert(p[3].slot.items[1].x == 124);
    assert(p[4].component == PCB_NONE && p[4].net == PCB_NONE && strcmp(p[4].pin, "TP") == 0);

    const pcb_graphic_t *track = graphic(board, "gge40"), *inner = graphic(board, "gge42");
    assert(track->kind == PCB_TRACK && track->layer == PCB_TOP && track->net == p[1].net);
    assert(track->data.track.points.count == 3 && track->data.track.width == 0.6);
    assert(track->data.track.points.items[1].x == 105 && track->data.track.points.items[1].y == 83);
    assert(inner->layer == 21 && inner->net == track->net);
    assert(inner->data.track.points.items[0].x == 108 && inner->data.track.points.items[0].y == 86);
    const pcb_graphic_t *arc = graphic(board, "gge44");
    assert(arc->kind == PCB_ARC && arc->layer == PCB_OUTLINE && arc->net == PCB_NONE);
    assert(strcmp(arc->data.arc.path, "M96 92A4 4 0 0 1 92 88") == 0);
    assert(arc->data.arc.start.x == 96 && arc->data.arc.start.y == 92);
    assert(arc->data.arc.end.x == 92 && arc->data.arc.end.y == 88);
    assert(arc->data.arc.radii.x == 4 && arc->data.arc.radii.y == 4);
    assert(arc->data.arc.axis_rotation == 0 && !arc->data.arc.large_arc && arc->data.arc.sweep);
    const pcb_graphic_t *copper = graphic(board, "gge50"), *empty = graphic(board, "gge51");
    assert(copper->kind == PCB_COPPERAREA && copper->layer == PCB_BOTTOM && copper->net == track->net);
    assert(strcmp(copper->data.region.fill_contours,
                  "[[\"M111 75L127 75 127 87 111 87Z\",\"M112 76L112 77 113 77 113 76Z\"]]") == 0);
    assert(empty->net == p[0].net && strcmp(empty->data.region.fill_contours, "[]") == 0);
    pcb_free(board);
}

static pcb_board_t *parse_text(const char *text, char *error, size_t error_size)
{
    FILE *stream = tmpfile();
    assert(stream);
    int written = fputs(text, stream);
    assert(written >= 0);
    rewind(stream);
    pcb_board_t *board = pcb_read(stream, error, error_size);
    fclose(stream);
    return board;
}

static void document_formats(void)
{
    char error[160];
    const char *old = "{\"head\":\"3~1.11.3~\",\"shape\":[\"VIA~2~4~1~0~0.3~oldVia\"]}";
    pcb_board_t *board = parse_text(old, error, sizeof(error));
    if (!board) fprintf(stderr, "legacy fixture: %s\n", error);
    assert(board && board->net_count == 0 && board->via_count == 0 && board->vias == NULL);
    pcb_free(board);

    const char *escaped =
        "\xef\xbb\xbf{\"metadata\":[{\"nested\":[null,false,true,1.5e2]}],"
        "\"shape\":[\"TRACK~1~1~\\u7535\\u6e90~0 0 1 1~one\","
        "\"TRACK~1~1~电源~1 1 2 2~two\"],\"head\":{\"docType\":3}}";
    board = parse_text(escaped, error, sizeof(error));
    assert(board && board->graphic_count == 2 && board->net_count == 1);
    assert(strcmp(board->nets[0], "电源") == 0 && board->graphics[0].net == board->graphics[1].net);
    pcb_free(board);

    const char *invalid[] = {
        "{\"head\":{\"docType\":4},\"shape\":[]}",
        "{\"head\":\"30~1.11.3~\",\"shape\":[]}",
        "{\"head\":{\"docType\":\"3\"}}",
        "{\"shape\":[\"VIA~2~4~1~0~0.3~valid\"],\"head\":{\"docType\":1}}",
        "{\"head\":{\"docType\":3},\"shape\":[\"TRACK~1~1~A~1 2 3~bad\"]}",
        "{\"head\":{\"docType\":3},\"shape\":[\"PAD~RECT~1~2~3~4~1~A~1~0~~0\"]}",
        "{\"head\":{\"docType\":3},\"shape\":[\"VIA~2~4~1~0~0.3~ok\",\"truncated",
        "{\"head\":{\"docType\":3},\"shape\":[\"TRACK~nan~1~A~0 0 1 1~bad\"]}",
        "{\"head\":{\"docType\":3},\"shape\":[],\"layers\":[7]}",
        "{\"head\":{\"docType\":3},\"shape\":[\"VIA~2~4~1~\\udc00~0.3~bad\"]}",
        "{\"head\":{\"docType\":3},\"shape\":[]} trailing"
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        error[0] = '\0';
        board = parse_text(invalid[i], error, sizeof(error));
        if (board || !error[0]) fprintf(stderr, "unexpected result for %s\n", invalid[i]);
        assert(!board && error[0]);
    }
}

static void ignored_vias(void)
{
    char error[160];
    FILE *stream = tmpfile();
    assert(stream);
    /* More than the 2 MiB shape buffer limit. The via payload must be streamed past. */
    assert(fputs("{\"head\":{\"docType\":3},\"shape\":[\"\\u0056IA\\u007e", stream) >= 0);
    char block[4096];
    memset(block, 'x', sizeof(block));
    for (size_t i = 0; i < 513; ++i) assert(fwrite(block, 1, sizeof(block), stream) == sizeof(block));
    assert(fputs("\",\"VIA\",\"VIAL~unrecognized\",\"LIB~0~0~pkg~0~~owner~1"
                 "#@$VIA~invalid~numbers~onlyViaNet#@$PAD~RECT~2~3~1~1~1~GND~1~0~~0~pad\"]}", stream) >= 0);
    rewind(stream);
    pcb_board_t *board = pcb_read(stream, error, sizeof(error));
    fclose(stream);
    if (!board) fprintf(stderr, "via filtering: %s\n", error);
    assert(board && !board->vias && board->via_count == 0 && board->skipped_shapes == 1);
    assert(board->component_count == 1 && board->pad_count == 1 && board->pads[0].component == 0);
    assert(board->net_count == 1 && !strcmp(board->nets[0], "GND"));
    pcb_free(board);
}

int main(void)
{
    navigation_fixture();
    document_formats();
    ignored_vias();
    puts("PCB parser tests passed.");
    return 0;
}
