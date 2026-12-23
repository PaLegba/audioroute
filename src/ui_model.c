#include "ui_model.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

UiModel ui_db;

int ui_model_fetch(void)
{
    char resp[65536];
    const char *p;
    ArDevice devs[AR_MAX_DEVICES];
    int ndevs = ui_db.ndevs;

    /* Device descriptions survive a status refresh; the daemon doesn't
     * send them. */
    memcpy(devs, ui_db.devs, sizeof(devs));
    memset(&ui_db, 0, sizeof(ui_db));
    memcpy(ui_db.devs, devs, sizeof(devs));
    ui_db.ndevs = ndevs;
    if (ar_request("status", resp, sizeof(resp)) < 0) {
        ui_db.ok = 0;
        return -1;
    }
    ui_db.ok = 1;

    p = resp;
    while (*p) {
        char line[AR_MAX_LINE];
        size_t n = strcspn(p, "\n");
        snprintf(line, sizeof(line), "%.*s", (int)n, p);
        p += n;
        if (*p == '\n')
            p++;

        if (strncmp(line, "primary ", 8) == 0) {
            sscanf(line, "primary %127s", ui_db.primary);
        } else if (strncmp(line, "latency ", 8) == 0) {
            int period, rate;
            sscanf(line, "latency %d %d %d", &ui_db.latency, &period, &rate);
        } else if (strncmp(line, "group ", 6) == 0 &&
                   ui_db.ngroups < UI_MAX_GROUPS) {
            sscanf(line, "group %31s", ui_db.groups[ui_db.ngroups]);
            if (ui_db.groups[ui_db.ngroups][0])
                ui_db.ngroups++;
        } else if (strncmp(line, "sink ", 5) == 0 &&
                   ui_db.nsinks < AR_MAX_SINKS) {
            UiSink *s = &ui_db.sinks[ui_db.nsinks];
            if (sscanf(line, "sink %127s %255s %d %15s %d %d", s->name,
                       s->pcm, &s->routes, s->state, &s->buffer_ms,
                       &s->primary) == 6)
                ui_db.nsinks++;
        } else if (strncmp(line, "source ", 7) == 0 &&
                   ui_db.nsources < AR_MAX_SOURCES) {
            UiSource *s = &ui_db.sources[ui_db.nsources];
            if (sscanf(line, "source %255s %d %15s %d", s->pcm, &s->routes,
                       s->state, &s->buffer_ms) == 4)
                ui_db.nsources++;
        } else if (strncmp(line, "route ", 6) == 0 &&
                   ui_db.nedges < UI_MAX_EDGES) {
            UiEdge *e = &ui_db.edges[ui_db.nedges];
            if (sscanf(line, "route %255s %127s %f %31s", e->src, e->sink,
                       &e->gain, e->group) >= 3)
                ui_db.nedges++;
        }
    }
    return 0;
}

void ui_model_scan(void)
{
    ui_db.ndevs = ar_scan_devices(ui_db.devs, AR_MAX_DEVICES);
}

const char *ui_dev_desc(const char *pcm)
{
    for (int i = 0; i < ui_db.ndevs; i++)
        if (strcmp(ui_db.devs[i].pcm, pcm) == 0)
            return ui_db.devs[i].desc;
    return NULL;
}

const char *ui_short_pcm(const char *pcm, char *buf, size_t cap)
{
    const char *p = pcm;

    if (strncmp(p, "plughw:CARD=", 12) == 0)
        p += 12;
    else if (strncmp(p, "plughw:", 7) == 0)
        p += 7;
    else if (strncmp(p, "hw:", 3) == 0)
        p += 3;
    snprintf(buf, cap, "%s", p);
    return buf;
}

const char *ui_compact_desc(const char *desc, char *buf, size_t cap)
{
    const char *sep = strstr(desc, " - ");
    const char *after;

    if (!sep) {
        snprintf(buf, cap, "%s", desc);
        return buf;
    }
    after = sep + 3; /* space - space */
    if (strstr(after, "HDMI") || strchr(after, '[') ||
        !(strstr(desc, "USB") || strstr(desc, "Corsair")))
        snprintf(buf, cap, "%s", after);
    else
        snprintf(buf, cap, "%.*s", (int)(sep - desc), desc);
    return buf;
}

int ui_find_in_pcm(const char *pcm)
{
    if (strcmp(pcm, UI_DO_SOURCE) == 0)
        return 0;
    for (int i = 1; i < ui_db.nin; i++)
        if (strcmp(ui_db.in[i].pcm, pcm) == 0)
            return i;
    return -1;
}

int ui_find_out_name(const char *name)
{
    if (strcmp(name, UI_DI_SINK) == 0)
        return 0;
    if (strcmp(name, UI_MON_SINK) == 0)
        return 1;
    for (int i = 0; i < ui_db.nsinks; i++) {
        if (strcmp(ui_db.sinks[i].name, name) != 0)
            continue;
        for (int j = 2; j < ui_db.nout; j++)
            if (strcmp(ui_db.out[j].pcm, ui_db.sinks[i].pcm) == 0)
                return j;
        break;
    }
    for (int i = 2; i < ui_db.nout; i++)
        if (strcmp(ui_db.out[i].name, name) == 0)
            return i;
    return -1;
}

int ui_find_route_group(const char *group)
{
    for (int i = 0; i < ui_db.nroutes; i++)
        if (strcmp(ui_db.routes[i].group, group) == 0)
            return i;
    return -1;
}

int ui_group_exists(const char *name)
{
    for (int i = 0; i < ui_db.ngroups; i++)
        if (strcmp(ui_db.groups[i], name) == 0)
            return 1;
    return 0;
}

int ui_route_has_in(const UiRoute *r, int in)
{
    for (int i = 0; i < r->nins; i++)
        if (r->ins[i] == in)
            return 1;
    return 0;
}

int ui_route_has_out(const UiRoute *r, int out)
{
    for (int i = 0; i < r->nouts; i++)
        if (r->outs[i] == out)
            return 1;
    return 0;
}

static const char *sink_alias(const char *pcm)
{
    for (int i = 0; i < ui_db.nsinks; i++)
        if (strcmp(ui_db.sinks[i].pcm, pcm) == 0)
            return ui_db.sinks[i].name;
    return NULL;
}

static void add_in(const char *pcm, const char *label)
{
    if (ui_db.nin >= UI_MAX_IN)
        return;
    for (int i = 0; i < ui_db.nin; i++)
        if (strcmp(ui_db.in[i].pcm, pcm) == 0)
            return;
    UiIn *d = &ui_db.in[ui_db.nin++];
    memset(d, 0, sizeof(*d));
    snprintf(d->pcm, sizeof(d->pcm), "%s", pcm);
    snprintf(d->label, sizeof(d->label), "%s", label);
}

static void add_out(const char *name, const char *pcm, const char *label)
{
    if (ui_db.nout >= UI_MAX_OUT)
        return;
    for (int i = 0; i < ui_db.nout; i++)
        if (strcmp(ui_db.out[i].name, name) == 0)
            return;
    UiOut *d = &ui_db.out[ui_db.nout++];
    memset(d, 0, sizeof(*d));
    snprintf(d->name, sizeof(d->name), "%s", name);
    snprintf(d->pcm, sizeof(d->pcm), "%s", pcm);
    snprintf(d->label, sizeof(d->label), "%s", label);
}

static void build_inventory(void)
{
    char shortbuf[AR_MAX_PCM];

    ui_db.nin = 0;
    ui_db.nout = 0;

    memset(&ui_db.in[0], 0, sizeof(ui_db.in[0]));
    ui_db.in[0].special = 1;
    snprintf(ui_db.in[0].pcm, sizeof(ui_db.in[0].pcm), "%s", UI_DO_SOURCE);
    snprintf(ui_db.in[0].label, sizeof(ui_db.in[0].label), "apps (DO)");
    ui_db.nin = 1;

    memset(&ui_db.out[0], 0, sizeof(ui_db.out[0]));
    ui_db.out[0].special = 1;
    snprintf(ui_db.out[0].name, sizeof(ui_db.out[0].name), "%s", UI_DI_SINK);
    snprintf(ui_db.out[0].label, sizeof(ui_db.out[0].label), "apps (DI)");

    memset(&ui_db.out[1], 0, sizeof(ui_db.out[1]));
    ui_db.out[1].special = 2;
    snprintf(ui_db.out[1].name, sizeof(ui_db.out[1].name), "%s", UI_MON_SINK);
    snprintf(ui_db.out[1].pcm, sizeof(ui_db.out[1].pcm), "%s", UI_MON_PCM);
    snprintf(ui_db.out[1].label, sizeof(ui_db.out[1].label),
             "monitor tap (cava)");
    ui_db.nout = 2;

    /* Hardware devices first: stable numbering. */
    for (int i = 0; i < ui_db.ndevs; i++) {
        if (!ui_db.devs[i].capture)
            continue;
        if (strcmp(ui_db.devs[i].pcm, UI_DO_SOURCE) == 0)
            continue;
        add_in(ui_db.devs[i].pcm, ui_db.devs[i].desc);
    }
    for (int i = 0; i < ui_db.nsources; i++) {
        const char *pcm = ui_db.sources[i].pcm;
        const char *desc = ui_dev_desc(pcm);
        if (strcmp(pcm, UI_DO_SOURCE) == 0)
            continue;
        add_in(pcm, desc ? desc : ui_short_pcm(pcm, shortbuf,
                                              sizeof(shortbuf)));
    }

    for (int i = 0; i < ui_db.ndevs; i++) {
        const char *alias;

        if (ui_db.devs[i].capture)
            continue;
        if (strcmp(ui_db.devs[i].pcm, UI_MON_PCM) == 0)
            continue;
        alias = sink_alias(ui_db.devs[i].pcm);
        add_out(alias ? alias : ui_db.devs[i].pcm, ui_db.devs[i].pcm,
                ui_db.devs[i].desc);
    }
    for (int i = 0; i < ui_db.nsinks; i++) {
        const char *name = ui_db.sinks[i].name;
        const char *pcm = ui_db.sinks[i].pcm;
        const char *desc = ui_dev_desc(pcm);
        char label[AR_MAX_PCM];
        int present = 0;

        if (strcmp(name, UI_DI_SINK) == 0 || strcmp(name, UI_MON_SINK) == 0)
            continue;
        for (int j = 2; j < ui_db.nout; j++)
            if (strcmp(ui_db.out[j].pcm, pcm) == 0) {
                present = 1;
                break;
            }
        if (present)
            continue;
        if (desc)
            snprintf(label, sizeof(label), "%s", desc);
        else if (strcmp(name, pcm) != 0)
            snprintf(label, sizeof(label), "%s", name);
        else
            snprintf(label, sizeof(label), "%s",
                     ui_short_pcm(pcm, shortbuf, sizeof(shortbuf)));
        add_out(name, pcm, label);
    }
}

static UiRoute *new_route(const char *group, int is_do, int is_di)
{
    UiRoute *r;

    if (ui_db.nroutes >= UI_MAX_ROUTES)
        return NULL;
    r = &ui_db.routes[ui_db.nroutes++];
    memset(r, 0, sizeof(*r));
    r->id = ui_db.nroutes;
    r->is_do = is_do;
    r->is_di = is_di;
    snprintf(r->group, sizeof(r->group), "%s", group);
    return r;
}

static void build_routes(void)
{
    UiRoute *do_r, *di_r;
    int i, j;

    memset(ui_db.routes, 0, sizeof(ui_db.routes));
    ui_db.nroutes = 0;

    do_r = new_route("DO", 1, 0);
    di_r = new_route("DI", 0, 1);
    if (do_r) {
        do_r->nins = 1;
        do_r->ins[0] = 0;
    }
    if (di_r) {
        di_r->nouts = 1;
        di_r->outs[0] = 0;
    }

    for (i = 0; i < ui_db.ngroups; i++) {
        if (strcmp(ui_db.groups[i], "DO") == 0 ||
            strcmp(ui_db.groups[i], "DI") == 0)
            continue;
        new_route(ui_db.groups[i], 0, 0);
    }

    for (i = 0; i < ui_db.nedges; i++) {
        UiEdge *e = &ui_db.edges[i];
        int in = ui_find_in_pcm(e->src);
        int out = ui_find_out_name(e->sink);
        int ri;
        UiRoute *r;

        if (in < 0 || out < 0)
            continue;
        ri = e->group[0] ? ui_find_route_group(e->group) : -1;
        if (ri < 0) {
            if (e->group[0]) {
                r = new_route(e->group, 0, 0);
                if (!r)
                    continue;
            } else if (out == 0) {
                r = di_r;
            } else if (in == 0) {
                r = do_r;
            } else {
                char name[32];
                snprintf(name, sizeof(name), "A%d", ui_db.nroutes + 1);
                r = new_route(name, 0, 0);
                if (!r)
                    continue;
            }
        } else {
            r = &ui_db.routes[ri];
        }
        if (!ui_route_has_in(r, in) && r->nins < UI_MAX_IN)
            r->ins[r->nins++] = in;
        if (!ui_route_has_out(r, out) && r->nouts < UI_MAX_OUT)
            r->outs[r->nouts++] = out;
        for (j = 0; j < r->nins; j++)
            if (r->ins[j] == in)
                r->gain[j] = e->gain;
    }

    for (i = 0; i < ui_db.nroutes; i++) {
        UiRoute *r = &ui_db.routes[i];
        if (r->is_do && !ui_route_has_in(r, 0) && r->nins < UI_MAX_IN) {
            memmove(&r->ins[1], &r->ins[0],
                    (size_t)r->nins * sizeof(r->ins[0]));
            r->ins[0] = 0;
            r->gain[0] = 0.0f;
            r->nins++;
        }
        if (r->is_di && !ui_route_has_out(r, 0) && r->nouts < UI_MAX_OUT) {
            memmove(&r->outs[1], &r->outs[0],
                    (size_t)r->nouts * sizeof(r->outs[0]));
            r->outs[0] = 0;
            r->nouts++;
        }
    }
}

void ui_model_build(void)
{
    build_inventory();
    build_routes();
}

int ui_model_refresh(int scan)
{
    int rc = ui_model_fetch();

    if (scan)
        ui_model_scan();
    ui_model_build();
    return rc;
}
