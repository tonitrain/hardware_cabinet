#include "pcb_view.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    int width, height;
    size_t net, target, silk, total;
    unsigned long checksum;
    int target_left, target_top, target_right, target_bottom;
    unsigned long target_checksum;
    uint32_t last;
} capture_t;

static void line(void *ctx, int x, int y, int x2, int y2, int stroke, uint32_t rgb)
{
    capture_t *c = ctx;
    assert(x >= 0 && x < c->width && x2 >= 0 && x2 < c->width);
    assert(y >= 0 && y < c->height && y2 >= 0 && y2 < c->height && stroke > 0);
    c->net += rgb == PCB_COLOR_NET;
    if (rgb == PCB_COLOR_TARGET) {
        int left = x < x2 ? x : x2, right = x > x2 ? x : x2;
        int top = y < y2 ? y : y2, bottom = y > y2 ? y : y2;
        if (!c->target || left < c->target_left) c->target_left = left;
        if (!c->target || right > c->target_right) c->target_right = right;
        if (!c->target || top < c->target_top) c->target_top = top;
        if (!c->target || bottom > c->target_bottom) c->target_bottom = bottom;
        c->target_checksum = c->target_checksum*31 + (unsigned long)(x+2*x2+3*y+5*y2);
        ++c->target;
    }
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

static void test_hole_visibility(void)
{
    pcb_pad_t pad = { .shape="RECT", .layer=PCB_MULTILAYER, .center={0,0}, .width=16,
                      .height=16, .hole_radius=1, .net=0, .component=PCB_NONE };
    pcb_via_t via = { .center={20,0}, .diameter=2, .hole_radius=0.5, .net=0 };
    pcb_graphic_t mount = { .kind=PCB_HOLE, .layer=PCB_MULTILAYER, .net=PCB_NONE,
                            .data.hole={.center={40,0}, .radius=1} };
    pcb_board_t board = { .pads=&pad, .pad_count=1, .vias=&via, .via_count=1,
                          .graphics=&mount, .graphic_count=1 };
    pcb_scene_t *scene = pcb_scene_create(&board);
    assert(scene);
    pcb_view_t view = { .width=40, .height=40, .scale=8, .layer=PCB_TOP, .center=via.center };
    uint8_t connected = 1;
    assert(render(scene,&view,PCB_NONE,false,NULL,NULL,NULL).total == 0);
    assert(render(scene,&view,0,true,NULL,NULL,NULL).total == 0);
    assert(render(scene,&view,0,true,&connected,&connected,&connected).total == 0);
    view.center = mount.data.hole.center;
    assert(render(scene,&view,PCB_NONE,false,NULL,NULL,NULL).total > 0);
    /* Only the drilled centre of the through-hole pad lies in this viewport. */
    view.center = pad.center;
    assert(render(scene,&view,PCB_NONE,false,NULL,NULL,NULL).total > 0);
    pcb_scene_free(scene);
}

static void test_package_target(void)
{
    pcb_component_t part = {.layer=PCB_TOP};
    pcb_pad_t pads[] = {
        {.component=0, .shape="RECT", .center={-5,0}, .width=2, .height=2, .layer=PCB_TOP},
        {.component=0, .shape="RECT", .center={5,0}, .width=2, .height=2, .layer=PCB_TOP},
        {.component=PCB_NONE, .shape="RECT", .center={40,20}, .width=3, .height=3, .layer=PCB_TOP}
    };
    pcb_graphic_t graphics[] = {
        {.component=0, .kind=PCB_RECT, .layer=3, .net=PCB_NONE,
         .data.rect={.origin={-12,-7}, .width=24, .height=14}},
        {.component=0, .kind=PCB_TEXT, .layer=3, .net=PCB_NONE,
         .data.text={.type="P", .value="J1", .display="", .origin={-20,-35}}}
    };
    pcb_board_t board = {.components=&part, .component_count=1, .pads=pads, .pad_count=3,
                         .graphics=graphics, .graphic_count=2};
    pcb_scene_t *scene = pcb_scene_create(&board);
    assert(scene);
    pcb_view_t view = {.width=481, .height=281, .layer=PCB_TOP, .scale=4};
    capture_t a = render(scene,&view,0,false,NULL,NULL,NULL);
    capture_t b = render(scene,&view,1,false,NULL,NULL,NULL);
    assert(a.target && a.target == b.target && a.target_checksum == b.target_checksum);
    /* Fixed projection at four pixels per board unit. The body extends well
     * beyond the two leads. Its remote reference and the test pad are outside. */
    assert(a.target_left <= 192 && a.target_right >= 288);
    assert(a.target_top <= 112 && a.target_bottom >= 168);
    assert(a.target_top > 12 && a.target_right < 390);
    capture_t free_pad = render(scene,&view,2,false,NULL,NULL,NULL);
    assert(free_pad.target && free_pad.target_left > a.target_right);
    assert(free_pad.target_left <= 394 && free_pad.target_right >= 406);
    pcb_view_focus(&view,scene,0);
    a = render(scene,&view,0,false,NULL,NULL,NULL);
    assert(a.target && a.target_left > 0 && a.target_top > 0);
    assert(a.target_right < view.width-1 && a.target_bottom < view.height-1);
    pcb_view_t first = view;
    pcb_view_focus(&view,scene,1);
    assert(fabs(first.center.x-view.center.x) < 1e-9 && fabs(first.center.y-view.center.y) < 1e-9);
    assert(fabs(first.scale-view.scale) < 1e-9);
    pcb_scene_free(scene);
}

int main(void)
{
    test_hole_visibility();
    test_package_target();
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
    assert(fabs(v.center.x-100) < 1e-6 && fabs(v.center.y-80) < 1e-6);
    capture_t net = render(s,&v,1,true,NULL,NULL,NULL);
    assert(net.net && net.target && net.last == PCB_COLOR_TARGET);
    capture_t off = render(s,&v,1,false,NULL,NULL,NULL);
    assert(!off.net && off.target == net.target);
    uint8_t pads[5] = {0}, vias[1]={0}, graphics[32]={0};
    assert(b->graphic_count <= sizeof(graphics));
    capture_t local = render(s,&v,1,true,pads,vias,graphics);
    assert(!local.net && local.target);
    vias[0] = 1;
    assert(render(s,&v,1,true,pads,vias,graphics).net == 0);

    v.layer = 21;
    assert(render(s,&v,1,true,NULL,NULL,NULL).checksum != net.checksum);
    pcb_view_focus(&v,s,2);
    assert(v.bottom && v.layer == PCB_BOTTOM && v.center.x > 117 && v.center.x < 123);
    capture_t bottom = render(s,&v,2,true,NULL,NULL,NULL);
    v.bottom = false;
    assert(render(s,&v,2,true,NULL,NULL,NULL).checksum != bottom.checksum);
    v.bottom = true;
    pcb_point_t center = v.center;
    pcb_view_pan(&v,8,16);
    assert(v.center.x > center.x && v.center.y < center.y);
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
