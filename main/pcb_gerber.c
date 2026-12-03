#include "pcb_gerber.h"
#include "pcb_private.h"
#include "pcb_probe.h"
#include "pcb_zip.h"
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define PI 3.14159265358979323846
typedef struct { double width, height; char shape; } aperture_t;
typedef struct {
    pcb_board_t *board;
    size_t pad_cap, graphic_cap;
    pcb_drill_t *drills; size_t drill_count, drill_cap;
    char *error; size_t error_size;
} import_t;
typedef struct {
    aperture_t *ap; int tool, digits, layer, interpolation, operation;
    double units;
    pcb_point_t at; bool region;
    bool pads, silk_model;
    pcb_points_t path; size_t path_cap;
} layer_t;

static void *extend(void *items, size_t n, size_t *cap, size_t item_size)
{
    if (n < *cap) return items;
    size_t next = *cap ? *cap * 2 : 16;
    if (next < *cap || next > SIZE_MAX / item_size) return NULL;
    void *more = realloc(items, next * item_size);
    if (more) *cap = next;
    return more;
}

static bool same_position(pcb_point_t a, pcb_point_t b)
{
    return fabs(a.x - b.x) < 0.001 / PCB_UNIT_MM && fabs(a.y - b.y) < 0.001 / PCB_UNIT_MM;
}

static bool coord(const char *token, char name, unsigned digits, double unit, double *v)
{
    const char *p = strchr(token, name);
    if (!p) return true;
    ++p;
    char *end;
    errno = 0;
    double n = strtod(p, &end);
    if (p == end || errno || !isfinite(n)) return false;
    bool integral = !memchr(p, '.', (size_t)(end-p));
    if (integral) for (unsigned i = 0; i < digits; ++i) n *= 0.1;
    *v = n * unit / PCB_UNIT_MM;
    return isfinite(*v) && fabs(*v) < 1e7;
}

static bool parse_drill(import_t *imp, char *data)
{
    double tools[128] = {0};
    unsigned tool = 0, digits = 0;
    double unit = 0;
    char *line = data;
    while (*line) {
        char *next = strchr(line,'\n');
        if (next) *next++ = 0;
        else next = line + strlen(line);
        if (!strncmp(line,"METRIC",6) || !strncmp(line,"INCH",4)) {
            unit = *line == 'M' ? 1 : 25.4;
            const char *point = strchr(line, '.');
            digits = 0;
            if (point) while (point[1+digits] == '0' && digits < 8) ++digits;
        } else if (*line == 'T') {
            char *end;
            unsigned long index = strtoul(line+1,&end,10);
            if (index >= 128 || end == line + 1) return false;
            if (*end == 'C') {
                double diameter = strtod(end+1, NULL);
                if (!unit || !isfinite(diameter) || diameter <= 0) return false;
                tools[index] = diameter * unit / PCB_UNIT_MM;
            } else tool = (unsigned)index;
        } else if (*line == 'X' || *line == 'Y') {
            if (!tools[tool] || !strchr(line, 'X') || !strchr(line, 'Y')) return false;
            pcb_drill_t d = {.diameter=tools[tool]};
            if (!coord(line, 'X', digits, unit, &d.center.x) ||
                !coord(line, 'Y', digits, -unit, &d.center.y)) return false;
            pcb_drill_t *items = extend(imp->drills, imp->drill_count, &imp->drill_cap, sizeof(*items));
            if (!items) return false;
            imp->drills = items; items[imp->drill_count++] = d;
        }
        line = next;
    }
    return unit > 0;
}

static const char *make_id(pcb_board_t *b, const char *kind, size_t index)
{
    char local[48];
    size_t n = (size_t)snprintf(local, sizeof(local), "%s%zu", kind, index+1)+1;
    char *id = pcb_alloc_string(b, n);
    return id ? memcpy(id, local, n) : NULL;
}

static bool add_graphic(import_t *imp, pcb_graphic_t g)
{
    pcb_board_t *b = imp->board;
    pcb_graphic_t *items = extend(b->graphics, b->graphic_count, &imp->graphic_cap, sizeof(*items));
    if (!items) return false;
    b->graphics = items; g.component=PCB_NONE; g.net=PCB_NONE; if (!g.id) g.id="";
    items[b->graphic_count++] = g;
    return true;
}

static bool flash(import_t *imp, const layer_t *s, pcb_point_t at)
{
    pcb_board_t *b = imp->board;
    aperture_t ap = s->ap[s->tool];
    if (!ap.width) return false;
    pcb_drill_t *hole = NULL;
    for (size_t i=0; i<imp->drill_count; ++i) {
        if (same_position(imp->drills[i].center, at)) {
            hole = &imp->drills[i];
            break;
        }
    }
    bool copper = s->layer == PCB_TOP || s->layer == PCB_BOTTOM;
    if (copper && (s->pads || hole)) {
        int side = hole ? PCB_MULTILAYER : s->layer;
        for (size_t i=0; i<b->pad_count; ++i)
            if (b->pads[i].layer == side && same_position(b->pads[i].center, at)) return true;
        if (hole && hole->diameter + 0.001 / PCB_UNIT_MM >= fmax(ap.width,ap.height)) {
            /* A drill with zero copper annulus is a mechanical hole. */
            if (s->layer == PCB_BOTTOM) return true;
            return add_graphic(imp,(pcb_graphic_t){.kind=PCB_HOLE, .layer=PCB_MULTILAYER,
                 .data.hole={.center=at,.radius=hole->diameter/2}});
        }
        pcb_pad_t *items = extend(b->pads, b->pad_count, &imp->pad_cap, sizeof(*items));
        if (!items) return false;
        b->pads = items;
        const char *id = make_id(b, "G", b->pad_count);
        if (!id) return false;
        items[b->pad_count++] = (pcb_pad_t){.id=id, .pin="", .component=PCB_NONE, .net=PCB_NONE,
            .layer=side, .center=at, .width=ap.width, .height=ap.height,
            .shape=ap.shape=='R' ? "RECT" : ap.shape=='O' ? "OVAL" : "ELLIPSE",
            .hole_radius=hole ? hole->diameter/2 : 0, .plated=hole ? 'Y' : 0};
        return true;
    }
    /* An anonymous copper flash may be a fiducial or drawing feature. */
    if (ap.shape == 'C') return add_graphic(imp,(pcb_graphic_t){.kind=PCB_CIRCLE, .layer=s->layer,
        .data.circle={.center=at,.radius=ap.width/2}});
    return add_graphic(imp,(pcb_graphic_t){.kind=PCB_RECT, .layer=s->layer,
        .data.rect={.origin={at.x-ap.width/2,at.y-ap.height/2},
                    .width=ap.width,.height=ap.height,.fill=""}});
}

static bool add_point(layer_t *s, pcb_point_t p)
{
    pcb_point_t *items = extend(s->path.items, s->path.count, &s->path_cap, sizeof(*items));
    if (!items) return false;
    s->path.items = items; items[s->path.count++] = p;
    return true;
}

/* Temporary tag, cleared after matching or before writing a cache. */
static const char model_stroke[] = "Gerber silkscreen model";

static bool finish_path(import_t *imp, layer_t *s)
{
    if (s->path.count >= 2) {
        if (!add_graphic(imp,(pcb_graphic_t){.kind=PCB_TRACK,.layer=s->layer,.id=s->silk_model?model_stroke:NULL,
              .data.track={.width=s->region?0:s->ap[s->tool].width,.points=s->path}})) return false;
        s->path = (pcb_points_t){0}; s->path_cap = 0;
    } else s->path.count = 0;
    return true;
}

static bool draw_to(layer_t *s, pcb_point_t end, const char *command)
{
    if (!s->path.count && !add_point(s,s->at)) return false;
    if (s->interpolation != 1) {
        double i = 0, j = 0;
        if (!coord(command, 'I', s->digits, s->units, &i) ||
            !coord(command, 'J', s->digits, -s->units, &j)) return false;
        pcb_point_t center = {s->at.x+i,s->at.y+j};
        double radius = hypot(i,j);
        if (radius == 0) return false;
        double start = atan2(-j,-i);
        double sweep = atan2(end.y-center.y,end.x-center.x)-start;
        /* Reflecting Y makes a Gerber clockwise arc increase atan2. */
        if (s->interpolation == 2 && sweep <= 1e-10) sweep += 2*PI;
        if (s->interpolation == 3 && sweep >= -1e-10) sweep -= 2*PI;
        unsigned steps = (unsigned)ceil(fabs(sweep)/(PI/36));
        for (unsigned k=1;k<steps;++k) {
            double a = start + sweep*k/steps;
            if (!add_point(s,(pcb_point_t){center.x+radius*cos(a),center.y+radius*sin(a)})) return false;
        }
    }
    return add_point(s,end);
}

static bool read_command(import_t *imp, layer_t *s, char *cmd)
{
    if (!strncmp(cmd,"G04",3)) {
        if (!strcmp(cmd,"G04 Pad Start")) s->pads=true;
        else if (!strcmp(cmd,"G04 Pad End")) s->pads=false;
        if ((s->layer == 3 || s->layer == 4) &&
            (strstr(cmd, " Start") || strstr(cmd, " End"))) {
            if (!finish_path(imp, s)) return false;
            s->silk_model = !strcmp(cmd, "G04 PolygonModel Start") ||
                            !strcmp(cmd, "G04 ComponentSilkscreen Start") || !strcmp(cmd, "G04 Circle Start");
        }
        return true;
    }
    if (!strncmp(cmd,"FS",2)) {
        const char *x=strchr(cmd,'X'), *y=strchr(cmd,'Y');
        if (strncmp(cmd,"FSLAX",5) || !x || !y || strlen(x)<3 || strlen(y)<3 ||
            !isdigit((unsigned char)x[2]) || x[2]!=y[2]) return false;
        s->digits=x[2]-'0';
        return true;
    }
    if (!strcmp(cmd,"MOMM") || !strcmp(cmd,"MOIN")) { s->units=cmd[2]=='M'?1:25.4; return true; }
    if (!strncmp(cmd,"ADD",3)) {
        char *end;
        long index=strtol(cmd+3,&end,10);
        if (index<10 || index>=1024 || !strchr("CRO",*end) || !*end || end[1]!=',') return false;
        aperture_t ap={.shape=*end}; char *numeric=end+2;
        ap.width=strtod(numeric,&end);
        if (end==numeric || !isfinite(ap.width) || ap.width<=0) return false;
        ap.height=ap.width;
        if (ap.shape!='C') {
            if (*end!='X') return false;
            numeric=end+1; ap.height=strtod(numeric,&end);
            if (end==numeric || !isfinite(ap.height) || ap.height<=0) return false;
        }
        if (*end) return false; /* Macro/hole geometries require a different aperture model. */
        ap.width*=s->units/PCB_UNIT_MM; ap.height*=s->units/PCB_UNIT_MM; s->ap[index]=ap;
        return true;
    }
    if (!strcmp(cmd,"G36") || !strcmp(cmd,"G37")) {
        if (!finish_path(imp,s)) return false;
        s->region=cmd[2]=='6'; return true;
    }
    if (!strncmp(cmd,"TF",2) || !strncmp(cmd,"TA",2) || !strncmp(cmd,"TO",2) ||
        !strncmp(cmd,"TD",2) || !strcmp(cmd,"LPD") || !strcmp(cmd,"M02") || !strcmp(cmd,"G75")) return true;
    if (!strncmp(cmd,"G54",3)) cmd+=3;
    if (!strncmp(cmd,"G01",3) || !strncmp(cmd,"G02",3) || !strncmp(cmd,"G03",3)) {
        s->interpolation=cmd[2]-'0'; cmd+=3;
    }
    if (!*cmd) return true;
    const char *d=strchr(cmd,'D');
    if (d) {
        char *end;
        long op=strtol(d+1,&end,10);
        if (end==d+1 || *end) return false;
        if (op>=10 && op<1024 && cmd==d) {
            if (!finish_path(imp,s) || !s->ap[op].width) return false;
            s->tool=(int)op; return true;
        }
        if (op<1 || op>3) return false;
        s->operation=(int)op;
    }
    if ((*cmd!='X' && *cmd!='Y' && *cmd!='I' && *cmd!='J' && *cmd!='D') || !s->units || s->digits<0)
        return false;
    pcb_point_t at=s->at;
    if (!coord(cmd,'X',s->digits,s->units,&at.x) || !coord(cmd,'Y',s->digits,-s->units,&at.y)) return false;
    if (s->operation==1) {
        if (!draw_to(s,at,cmd)) return false;
    } else {
        if (!finish_path(imp,s)) return false;
        if (s->operation==3 && !flash(imp,s,at)) return false;
    }
    s->at=at; return true;
}

static bool read_art(import_t *imp, char *data, int id)
{
    layer_t s={.layer=id,.digits=-1,.interpolation=1,.operation=2};
    s.ap=calloc(1024,sizeof(*s.ap));
    if (!s.ap) return false;
    bool ok=true;
    char *p=data;
    while (ok && *p) {
        while (isspace((unsigned char)*p) || *p=='%') ++p;
        if (!*p) break;
        /* EasyEDA emits via flashes as a self-contained block. Subsequent
         * artwork selects its aperture and starts a fresh absolute path. */
        if (!strncmp(p, "G04 Via Start*", sizeof("G04 Via Start*")-1)) {
            char *after = strstr(p + sizeof("G04 Via Start*")-1, "G04 Via End*");
            if (!after) { ok=false; break; }
            if (!finish_path(imp,&s)) { ok=false; break; }
            p = after + sizeof("G04 Via End*")-1;
            continue;
        }
        char *end=strchr(p,'*');
        if (!end) { ok=false; break; }
        *end=0;
        ok=read_command(imp,&s,p);
        if (!ok && imp->error && imp->error_size)
            snprintf(imp->error,imp->error_size,"Unsupported or invalid Gerber command %.40s",p);
        p=end+1;
    }
    if (ok) ok=finish_path(imp,&s);
    free(s.ap); free(s.path.items);
    return ok;
}

static int layer_id(const char *name)
{
    const char *ext=strrchr(name,'.');
    if (!ext) return 0;
    if (!strcasecmp(ext,".GKO") || !strcasecmp(ext,".GM1")) return PCB_OUTLINE;
    if (!strcasecmp(ext,".GTL")) return PCB_TOP;
    if (!strcasecmp(ext,".GBL")) return PCB_BOTTOM;
    if (!strcasecmp(ext,".GTO")) return 3;
    if (!strcasecmp(ext,".GBO")) return 4;
    return 0;
}

typedef struct {
    size_t graphic, parent, owner;
    pcb_point_t min, max;
} silk_group_t;

typedef struct { pcb_point_t point; size_t group; int layer; } silk_end_t;

static int compare_end(const void *av, const void *bv)
{
    const silk_end_t *a = av, *b = bv;
    if (a->layer != b->layer) return a->layer - b->layer;
    if (a->point.x != b->point.x) return a->point.x < b->point.x ? -1 : 1;
    if (a->point.y != b->point.y) return a->point.y < b->point.y ? -1 : 1;
    return 0;
}

static size_t group_root(silk_group_t *groups, size_t i)
{
    while (groups[i].parent != i) {
        groups[i].parent = groups[groups[i].parent].parent;
        i = groups[i].parent;
    }
    return i;
}

static void extend_group(silk_group_t *group, pcb_point_t point)
{
    group->min.x = fmin(group->min.x, point.x);
    group->min.y = fmin(group->min.y, point.y);
    group->max.x = fmax(group->max.x, point.x);
    group->max.y = fmax(group->max.y, point.y);
}

/* EasyEDA flattens placement identities on these films. Match connected
 * model strokes together; an individual edge can lie closer to another part.
 * Leave ambiguous, remote or board-wide artwork unowned. */
bool pcb_gerber_match_outlines(pcb_board_t *b)
{
    size_t count = 0;
    for (size_t i = 0; i < b->graphic_count; ++i)
        if (b->graphics[i].id == model_stroke) ++count;
    if (!count) return true;
    if (!b->component_count) {
        for (size_t i = 0; i < b->graphic_count; ++i)
            if (b->graphics[i].id == model_stroke) b->graphics[i].id = "";
        return true;
    }
    if (count > SIZE_MAX / (2 * sizeof(silk_end_t))) return false;
    silk_group_t *groups = calloc(count, sizeof(*groups));
    silk_end_t *ends = malloc(2 * count * sizeof(*ends));
    double *reach = calloc(b->component_count, sizeof(*reach));
    if (!groups || !ends || !reach) { free(groups); free(ends); free(reach); return false; }

    /* Bound proximity by the size of this actual footprint's land pattern.
     * This still permits silk overhanging the end pins of a connector. */
    for (size_t i = 0; i < b->pad_count; ++i) {
        const pcb_pad_t *p = &b->pads[i];
        if (p->component >= b->component_count) continue;
        pcb_point_t origin = b->components[p->component].origin;
        double radius = hypot(p->center.x - origin.x, p->center.y - origin.y) +
                        0.5 * hypot(p->width, p->height);
        reach[p->component] = fmax(reach[p->component], radius);
    }
    size_t n = 0;
    for (size_t i = 0; i < b->graphic_count; ++i) {
        pcb_graphic_t *g = &b->graphics[i];
        if (g->id != model_stroke) continue;
        g->id = "";
        pcb_points_t path = g->data.track.points;
        groups[n] = (silk_group_t){.graphic=i, .parent=n, .owner=PCB_NONE,
                                   .min=path.items[0], .max=path.items[0]};
        for (size_t j = 1; j < path.count; ++j) extend_group(&groups[n], path.items[j]);
        ends[2*n] = (silk_end_t){path.items[0], n, g->layer};
        ends[2*n+1] = (silk_end_t){path.items[path.count-1], n, g->layer};
        ++n;
    }
    qsort(ends, 2*n, sizeof(*ends), compare_end);
    for (size_t i = 1; i < 2*n; ++i) {
        if (compare_end(&ends[i-1], &ends[i]) == 0)
            groups[group_root(groups, ends[i].group)].parent = group_root(groups, ends[i-1].group);
    }
    free(ends);
    for (size_t i = 0; i < n; ++i) {
        silk_group_t *root = &groups[group_root(groups, i)];
        extend_group(root, groups[i].min);
        extend_group(root, groups[i].max);
    }
    for (size_t i = 0; i < n; ++i) {
        silk_group_t *g = &groups[i];
        if (g->parent != i) continue;
        int side = b->graphics[g->graphic].layer == 3 ? PCB_TOP : PCB_BOTTOM;
        pcb_point_t mid = {(g->min.x + g->max.x)/2, (g->min.y + g->max.y)/2};
        double best = INFINITY, runner_up = INFINITY;
        size_t owner = PCB_NONE;
        for (size_t j = 0; j < b->component_count; ++j) {
            if (b->components[j].layer != side) continue;
            pcb_point_t center = b->components[j].origin;
            double d = hypot(mid.x-center.x, mid.y-center.y);
            if (d < best) { runner_up = best; best = d; owner = j; }
            else if (d < runner_up) runner_up = d;
        }
        if (owner == PCB_NONE || !(best < 0.8 * runner_up) || !reach[owner]) continue;
        pcb_point_t center = b->components[owner].origin;
        double dx = fmax(fabs(g->min.x-center.x), fabs(g->max.x-center.x));
        double dy = fmax(fabs(g->min.y-center.y), fabs(g->max.y-center.y));
        if (hypot(dx,dy) <= 2.0 * reach[owner] + 0.5 / PCB_UNIT_MM) g->owner = owner;
    }
    size_t matched_parts = 0, solderable_parts = 0;
    for (size_t i = 0; i < b->component_count; ++i) solderable_parts += reach[i] > 0;
    for (size_t i = 0; i < n; ++i) {
        size_t owner = groups[group_root(groups, i)].owner;
        b->graphics[groups[i].graphic].component = owner;
        if (owner != PCB_NONE && reach[owner] > 0) {
            ++matched_parts;
            reach[owner] = 0;
        }
    }
    printf("Footprint silkscreen matched for %zu of %zu solderable components\n",
           matched_parts, solderable_parts);
    free(reach);
    free(groups);
    return true;
}

pcb_board_t *pcb_gerber_read(const char *path, char *error, size_t size)
{
    if (error && size) error[0]=0;
    pcb_zip_t *zip=pcb_zip_open(path,error,size);
    if (!zip) return NULL;
    import_t imp={.board=pcb_alloc_board(),.error=error,.error_size=size};
    bool ok=imp.board!=NULL;
    unsigned art_count=0;
    /* The EasyEDA pin table supplies both mounting holes and component holes.
     * It lets us skip the mixed Excellon file, whose dominant tool may be vias. */
    bool holes_from_pins = ok && pcb_probe_holes(zip, &imp.drills, &imp.drill_count);
    for (int pass=holes_from_pins ? 1 : 0; pass<2 && ok; ++pass) {
        for (size_t i=0;i<pcb_zip_count(zip)&&ok;++i) {
            const char *full=pcb_zip_name(zip,i), *base=strrchr(full,'/');
            const char *name=base?base+1:full;
            int layer=layer_id(name);
            if (pass==0 && strcasecmp(name,"Drill_PTH_Through.DRL")) continue;
            if (pass==1 && !layer) continue;
            size_t length;
            unsigned char *data=pcb_zip_extract(zip,i,&length,error,size);
            if (!data) { ok=false; break; }
            if (memchr(data,0,length)) ok=false;
            else if (pass==0) ok=parse_drill(&imp,(char*)data);
            else { ++art_count; ok=read_art(&imp,(char*)data,layer); }
            free(data);
            if (!ok && error && size && !error[0]) snprintf(error,size,"Invalid manufacturing layer %.80s",name);
        }
    }
    if (ok && !art_count) { ok=false; if (error && size) snprintf(error,size,"No supported Gerber artwork found"); }
    free(imp.drills); pcb_zip_close(zip);
    if (!ok) { pcb_free(imp.board); return NULL; }
    return imp.board;
}
