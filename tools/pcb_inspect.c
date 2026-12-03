#include "pcb.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

static const char *layer_name(const pcb_board_t *board, int id)
{
    for (size_t i = 0; i < board->layer_count; ++i) {
        if (board->layers[i].id == id && board->layers[i].name[0]) {
            return board->layers[i].name;
        }
    }
    switch (id) {
    case PCB_TOP: return "TopLayer";
    case PCB_BOTTOM: return "BottomLayer";
    case PCB_MULTILAYER: return "Multi-Layer";
    default: return "(unnamed)";
    }
}

static void print_pads(const pcb_board_t *board)
{
    puts("pad_id\tcomponent_id\treference\tpin\tnet\tlayer_id\tlayer\tx_mm\ty_mm");
    for (size_t i = 0; i < board->pad_count; ++i) {
        const pcb_pad_t *pad = &board->pads[i];
        const pcb_component_t *owner = pad->component == PCB_NONE
                                           ? NULL : &board->components[pad->component];
        const char *reference = "(free pad)";
        if (owner) {
            reference = owner->reference[0] ? owner->reference : "(no reference)";
        }
        printf("%s\t%s\t%s\t%s\t%s\t%d\t%s\t%.4f\t%.4f\n",
               pad->id, owner ? owner->id : "-", reference,
               pad->pin[0] ? pad->pin : "(unnumbered)",
               pad->net == PCB_NONE ? "(unassigned)" : board->nets[pad->net],
               pad->layer, layer_name(board, pad->layer),
               pad->center.x * PCB_UNIT_MM, pad->center.y * PCB_UNIT_MM);
    }
}

int main(int argc, char **argv)
{
    bool pads = argc == 3 && !strcmp(argv[1], "--pads");
    if ((!pads && argc != 2) || argv[argc - 1][0] == '-') {
        fprintf(stderr, "Usage: %s [--pads] FILE\n", argv[0]);
        return 2;
    }

    char error[256];
    pcb_board_t *board = pcb_open(argv[argc - 1], error, sizeof(error));
    if (!board) {
        fprintf(stderr, "%s\n", error);
        return 1;
    }

    printf("%zu components, %zu pads, %zu nets, %zu vias, %zu layers, "
           "%zu graphics, %zu unsupported shapes\n",
           board->component_count, board->pad_count, board->net_count,
           board->via_count, board->layer_count, board->graphic_count, board->skipped_shapes);
    if (pads) print_pads(board);
    pcb_free(board);
    return 0;
}
