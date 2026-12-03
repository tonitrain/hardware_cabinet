#include "pcb_view.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    int width, height;
    size_t net, target, silk, total;
    unsigned long checksum;
    uint32_t last;
} capture_t;

static void line(void *ctx, int x, int y, int x2, int y2, int stroke, uint32_t rgb)
{
    capture_t *c = ctx;
    assert(x >= 0 && x < c->width && x2 >= 0 && x2 < c->width);
    assert(y >= 0 && y < c->height && y2 >= 0 && y2 < c->height && stroke > 0);
    c->net += rgb == PCB_COLOR_NET;
    c->target += rgb == PCB_COLOR_TARGET;
    c->last = rgb;
    c->total++;
    c->checksum = c->checksum*31 + (unsigned long)(x+2*x2+3*y+5*y2);
}

static void text(void *ctx, int x, int y, const char *value, uint32_t color)
{
    capture_t *c = ctx;
    assert(x >= 0 && x < c->width && y >= 0 && y < c->height && value[0] && color);
    ++c->silk;
}

static capture_t render(const pcb_scene_t *s, const pcb_view_t *v, size_t pad, bool net,
                        const uint8_t *pads, const uint8_t *vias, const uint8_t *graphics)
{
    capture_t c = {.width=v->width,.height=v->height};
    pcb_painter_t p = { .ctx=&c,.line=line,.text=text };
    pcb_view_draw(s,v,pad,net,pads,vias,graphics,&p);
    return c;
}

int main(void)
{
    char error[128];
    pcb_board_t *b = pcb_open("tests/fixtures/navigation.json",error,sizeof(error));
    assert(b);
    pcb_scene_t *s = pcb_scene_create(b);
    assert(s);
    pcb_view_t v;
    pcb_view_fit(&v,s,480,280);
    assert(v.layer == PCB_TOP && !v.bottom);
    assert(fabs(v.center.x-111.) < 0.05 && fabs(v.center.y-80.) < 0.05);
    capture_t overview = render(s,&v,PCB_NONE,false,NULL,NULL,NULL);
    assert(overview.total > 50 && overview.silk == 1 && !overview.target && !overview.net);

    pcb_view_focus(&v,s,1);
    assert(v.center.x == 100 && v.center.y == 83);
    capture_t net = render(s,&v,1,true,NULL,NULL,NULL);
    assert(net.net && net.target && net.last == PCB_COLOR_TARGET);
    capture_t off = render(s,&v,1,false,NULL,NULL,NULL);
    assert(!off.net && off.target == net.target);
    uint8_t pads[5] = {0}, vias[1]={0}, graphics[32]={0};
    assert(b->graphic_count <= sizeof(graphics));
    capture_t local = render(s,&v,1,true,pads,vias,graphics);
    assert(!local.net && local.target);
    vias[0] = 1;
    assert(render(s,&v,1,true,pads,vias,graphics).net > 0);

    v.layer = 21;
    assert(render(s,&v,1,true,NULL,NULL,NULL).checksum != net.checksum);
    pcb_view_focus(&v,s,2);
    assert(v.bottom && v.layer == PCB_BOTTOM && v.center.x == 117);
    capture_t bottom = render(s,&v,2,true,NULL,NULL,NULL);
    v.bottom = false;
    assert(render(s,&v,2,true,NULL,NULL,NULL).checksum != bottom.checksum);
    v.bottom = true;
    pcb_view_pan(&v,8,16);
    assert(v.center.x > 117 && v.center.y < 80);
    double before = v.scale;
    pcb_view_zoom(&v,2);
    assert(v.scale == 2*before);
    pcb_view_focus(&v,s,3);
    capture_t unassigned = render(s,&v,3,true,NULL,NULL,NULL);
    assert(!unassigned.net && unassigned.target);
    pcb_view_pan(&v,100000,100000);
    assert(render(s,&v,3,true,NULL,NULL,NULL).total == 0);
    pcb_scene_free(s);
    pcb_free(b);
    puts("PCB view tests passed.");
    return 0;
}
