#define TB_IMPL
#include "common.h"
#include "termbox2.h"

#include <ctype.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ui_model.h"

typedef UiSink TSink;
typedef UiSource TSource;
typedef UiEdge TEdge;
typedef UiIn InDev;
typedef UiOut OutDev;
typedef UiRoute RView;

typedef struct {
    const char *name;
    int transparent;
    uint32_t fg, bg, accent, route, input, output, dim, error, border;
} Theme;

#define MAX_IN UI_MAX_IN
#define MAX_OUT UI_MAX_OUT
#define MAX_ROUTES UI_MAX_ROUTES

#define DI_SINK UI_DI_SINK
#define DO_SOURCE UI_DO_SOURCE
#define MON_SINK UI_MON_SINK
#define MON_PCM UI_MON_PCM

/* The shared model owns the data; TUI-local code keeps its old names. */
#define g_v ui_db
#define g_devs ui_db.devs
#define g_ndevs ui_db.ndevs
#define g_in ui_db.in
#define g_nin ui_db.nin
#define g_out ui_db.out
#define g_nout ui_db.nout
#define g_rv ui_db.routes
#define g_nrv ui_db.nroutes

#define dev_desc ui_dev_desc
#define short_pcm ui_short_pcm
#define compact_desc ui_compact_desc
#define find_in_pcm ui_find_in_pcm
#define find_out_name ui_find_out_name
#define find_rv_group ui_find_route_group
#define route_has_in ui_route_has_in
#define route_has_out ui_route_has_out
#define group_exists ui_group_exists

static int g_route_sel;
static int g_in_sel, g_out_sel;
static int g_focus; /* 0 = inputs, 1 = routes, 2 = outputs */
static int g_route_top, g_in_top, g_out_top;

static char g_pending_group[32];
static int g_pending_in[MAX_IN], g_pending_nin;
static int g_pending_out[MAX_OUT], g_pending_nout;

static char g_msg[512];
static int g_msg_err;

static int g_health;
static int g_health_err;

static const Theme g_themes[] = {
    { "terminal", 1, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
    { "gruvbox", 0, 0xEBDBB2, 0x282828, 0xFABD2F, 0x83A598, 0x8EC07C,
      0xB8BB26, 0x928374, 0xFB4934, 0x504945 },
    { "nord", 0, 0xD8DEE9, 0x2E3440, 0xEBCB8B, 0x88C0D0, 0x8FBCBB,
      0xA3BE8C, 0x4C566A, 0xBF616A, 0x434C5E },
    { "dracula", 0, 0xF8F8F2, 0x282A36, 0xF1FA8C, 0x8BE9FD, 0x50FA7B,
      0xBD93F9, 0x6272A4, 0xFF5555, 0x44475A },
    { "solarized", 0, 0x839496, 0x002B36, 0xB58900, 0x2AA198, 0x859900,
      0x268BD2, 0x586E75, 0xDC322F, 0x073642 },
    { "light", 0, 0x000000, 0xEEEEEE, 0xAF8700, 0x005FAF, 0x008700,
      0x8700AF, 0x808080, 0xD70000, 0xC0C0C0 },
};

static int g_theme;
static int g_color = 1;
static uintattr_t C_FG, C_BG, C_ACCENT, C_ROUTE, C_INPUT, C_OUTPUT, C_DIM,
    C_ERROR, C_BORDER;

static int rgb_to_256(uint32_t rgb)
{
    int r = (rgb >> 16) & 0xff, g = (rgb >> 8) & 0xff, b = rgb & 0xff;
    int ri = (r * 5 + 127) / 255, gi = (g * 5 + 127) / 255;
    int bi = (b * 5 + 127) / 255;
    int cr = ri * 255 / 5, cg = gi * 255 / 5, cb = bi * 255 / 5;
    int cube = 16 + 36 * ri + 6 * gi + bi;
    int dc = (r - cr) * (r - cr) + (g - cg) * (g - cg) + (b - cb) * (b - cb);
    int gray = (r + g + b) / 3;
    int gidx = (gray * 23 + 127) / 255;
    int gv = 8 + gidx * 10;
    int dg = (r - gv) * (r - gv) + (g - gv) * (g - gv) + (b - gv) * (b - gv);

    return dc <= dg ? cube : 232 + gidx;
}

static uintattr_t col(uint32_t rgb)
{
    if (!g_color)
        return TB_DEFAULT;
    return (uintattr_t)rgb_to_256(rgb);
}

static void theme_apply(void)
{
    const Theme *t = &g_themes[g_theme];

    if (!g_color || t->transparent) {
        C_FG = C_BG = TB_DEFAULT;
        C_ACCENT = TB_YELLOW | TB_BOLD;
        C_ROUTE = TB_CYAN | TB_BOLD;
        C_INPUT = TB_BLUE;
        C_OUTPUT = TB_GREEN;
        C_DIM = TB_BLACK | TB_BOLD;
        C_ERROR = TB_RED | TB_BOLD;
        C_BORDER = TB_DEFAULT;
    } else {
        C_FG = col(t->fg);
        C_BG = col(t->bg);
        C_ACCENT = col(t->accent) | TB_BOLD;
        C_ROUTE = col(t->route) | TB_BOLD;
        C_INPUT = col(t->input);
        C_OUTPUT = col(t->output);
        C_DIM = col(t->dim);
        C_ERROR = col(t->error) | TB_BOLD;
        C_BORDER = col(t->border);
    }
    tb_set_clear_attrs(C_FG, C_BG);
}

static void theme_next(void)
{
    g_theme = (g_theme + 1) % (int)(sizeof(g_themes) / sizeof(g_themes[0]));
    theme_apply();
}

/* ---------- drawing helpers ---------- */

static int text_width(const char *s)
{
    int w = 0;

    while (*s) {
        uint32_t cp;
        int n = tb_utf8_char_to_unicode(&cp, s);
        if (n <= 0)
            break;
        s += n;
        if (cp < 0x20 || cp == 0x7f)
            cp = ' ';
        w += tb_wcwidth(cp) > 0 ? tb_wcwidth(cp) : 0;
    }
    return w;
}

/* UTF-8 aware clip; returns the x after the text. */
static int draw_clip(int x, int y, int maxw, uintattr_t fg, uintattr_t bg,
                     const char *s, int ellipsis)
{
    int start = x;
    int cut = 0;

    while (*s && x - start < maxw) {
        uint32_t cp;
        int n = tb_utf8_char_to_unicode(&cp, s);
        int cw;
        if (n <= 0)
            break;
        s += n;
        if (cp < 0x20 || cp == 0x7f)
            cp = ' ';
        cw = tb_wcwidth(cp);
        if (cw <= 0)
            cw = 1;
        if (cw > 1 && x - start + cw > maxw) {
            cut = 1;
            break;
        }
        tb_set_cell(x, y, cp, fg, bg);
        x += cw;
    }
    if ((cut || *s) && ellipsis && x - start < maxw) {
        tb_set_cell(x, y, 0x2026, fg, bg);
        x++;
    }
    return x;
}

static void draw_pad(int x, int y, int w, uintattr_t fg, uintattr_t bg,
                     const char *s)
{
    int i;

    for (i = 0; i < w; i++)
        tb_set_cell(x + i, y, ' ', fg, bg);
    draw_clip(x, y, w, fg, bg, s, 1);
}

static void box_draw(int x, int y, int w, int h, const char *title,
                     uintattr_t border, uintattr_t title_fg)
{
    int i;

    if (w < 4 || h < 3)
        return;
    for (i = 0; i < w; i++) {
        tb_set_cell(x + i, y, i == 0 ? 0x250C : i == w - 1 ? 0x2510 : 0x2500,
                    border, C_BG);
        tb_set_cell(x + i, y + h - 1,
                    i == 0 ? 0x2514 : i == w - 1 ? 0x2518 : 0x2500, border,
                    C_BG);
    }
    for (i = 1; i < h - 1; i++) {
        tb_set_cell(x, y + i, 0x2502, border, C_BG);
        tb_set_cell(x + w - 1, y + i, 0x2502, border, C_BG);
        for (int j = 1; j < w - 1; j++)
            tb_set_cell(x + j, y + i, ' ', C_FG, C_BG);
    }
    if (title && *title)
        draw_clip(x + 2, y, w - 4, title_fg, C_BG, title, 1);
}

static void set_msg(int err, const char *fmt, ...)
{
    va_list ap;

    g_msg_err = err;
    va_start(ap, fmt);
    vsnprintf(g_msg, sizeof(g_msg), fmt, ap);
    va_end(ap);
}

static void strip_reply(const char *resp, char *dst, size_t cap)
{
    const char *p = resp;

    if (strncmp(p, "ok", 2) == 0) {
        p += 2;
        while (*p == ' ')
            p++;
    } else if (strncmp(p, "err ", 4) == 0) {
        p += 4;
    }
    snprintf(dst, cap, "%.500s", p);
    {
        char *nl = strchr(dst, '\n');
        if (nl)
            *nl = '\0';
    }
}

/* ---------- daemon/status ---------- */

static void fetch(void)
{
    static int fails;

    if (ui_model_fetch() < 0) {
        if ((fails++ % 10) != 0 || ar_ensure_daemon() < 0 ||
            ui_model_fetch() < 0) {
            g_health = 0;
            g_health_err = 1;
            set_msg(1, "daemon unavailable");
            return;
        }
    }
    fails = 0;
    g_health = 1;
    g_health_err = 0;
    for (int i = 0; i < ui_db.nsinks; i++)
        if (strstr(ui_db.sinks[i].state, "error"))
            g_health_err = 1;
    for (int i = 0; i < ui_db.nsources; i++)
        if (strstr(ui_db.sources[i].state, "error"))
            g_health_err = 1;
}

static int tui_cmd(const char *fmt, ...)
{
    char cmd[AR_MAX_LINE], resp[65536], msg[512];
    va_list ap;
    int rc;

    va_start(ap, fmt);
    vsnprintf(cmd, sizeof(cmd), fmt, ap);
    va_end(ap);
    if (!g_v.ok && ar_ensure_daemon() < 0) {
        set_msg(1, "failed to start arouted");
        return -1;
    }
    rc = ar_request(cmd, resp, sizeof(resp));
    strip_reply(resp, msg, sizeof(msg));
    set_msg(rc < 0, "%s", msg);
    return rc;
}

static void reload_devices(void)
{
    ui_model_scan();
}

static void clamp_selection(void)
{
    if (g_nrv <= 0) {
        g_route_sel = 0;
    } else {
        if (g_route_sel >= g_nrv)
            g_route_sel = g_nrv - 1;
        if (g_route_sel < 0)
            g_route_sel = 0;
    }
    if (g_nin <= 0) {
        g_in_sel = 0;
    } else {
        if (g_in_sel >= g_nin)
            g_in_sel = g_nin - 1;
        if (g_in_sel < 0)
            g_in_sel = 0;
    }
    if (g_nout <= 0) {
        g_out_sel = 0;
    } else {
        if (g_out_sel >= g_nout)
            g_out_sel = g_nout - 1;
        if (g_out_sel < 0)
            g_out_sel = 0;
    }
    if (g_focus < 0 || g_focus > 2)
        g_focus = 1;
}

static void refresh(void)
{
    fetch();
    ui_model_build();
    clamp_selection();
}

static int route_in_pos(RView *r, int in)
{
    for (int i = 0; i < r->nins; i++)
        if (r->ins[i] == in)
            return i;
    return -1;
}

static int route_out_pos(RView *r, int out)
{
    for (int i = 0; i < r->nouts; i++)
        if (r->outs[i] == out)
            return i;
    return -1;
}

static void pending_clear(void)
{
    g_pending_nin = 0;
    g_pending_nout = 0;
    g_pending_group[0] = '\0';
}

static int pending_has_in(int in)
{
    for (int i = 0; i < g_pending_nin; i++)
        if (g_pending_in[i] == in)
            return 1;
    return 0;
}

static int pending_has_out(int out)
{
    for (int i = 0; i < g_pending_nout; i++)
        if (g_pending_out[i] == out)
            return 1;
    return 0;
}

static int is_empty_extra(RView *r)
{
    return r && !r->is_do && !r->is_di && r->nins == 0 && r->nouts == 0;
}

static int member_in(RView *r, int in)
{
    if (!r)
        return 0;
    if (route_in_pos(r, in) >= 0)
        return 1;
    return is_empty_extra(r) && strcmp(g_pending_group, r->group) == 0 &&
           pending_has_in(in);
}

static int member_out(RView *r, int out)
{
    if (!r)
        return 0;
    if (route_out_pos(r, out) >= 0)
        return 1;
    return is_empty_extra(r) && strcmp(g_pending_group, r->group) == 0 &&
           pending_has_out(out);
}

static void pending_sync(RView *r)
{
    if (!r || strcmp(g_pending_group, r->group) != 0) {
        pending_clear();
        if (r)
            snprintf(g_pending_group, sizeof(g_pending_group), "%s",
                     r->group);
    }
}

static void restore_group(const char *group, int focus, int in_sel,
                          int out_sel)
{
    refresh();
    {
        int idx = find_rv_group(group);
        if (idx >= 0)
            g_route_sel = idx;
    }
    g_focus = focus;
    g_in_sel = in_sel;
    g_out_sel = out_sel;
    clamp_selection();
}

/* ---------- actions ---------- */

static int ensure_di_sink(void)
{
    for (int i = 0; i < g_v.nsinks; i++)
        if (strcmp(g_v.sinks[i].name, DI_SINK) == 0)
            return 0;
    return tui_cmd("sink add %s plughw:CARD=Loopback,DEV=0,SUBDEV=1", DI_SINK);
}

static int ensure_monitor_sink(void)
{
    for (int i = 0; i < g_v.nsinks; i++)
        if (strcmp(g_v.sinks[i].name, MON_SINK) == 0)
            return 0;
    return tui_cmd("sink add %s %s", MON_SINK, MON_PCM);
}

static void add_edge_group(const char *group, const char *src,
                           const char *sink, float gain)
{
    tui_cmd("group route %s %s %s %.1f", group, src, sink, gain);
}

static void remove_edge_group(const char *group, const char *src,
                              const char *sink)
{
    tui_cmd("group unroute %s %s %s", group, src, sink);
}

static void materialize_pending(RView *r)
{
    char group[32];

    if (!r || g_pending_nin == 0 || g_pending_nout == 0)
        return;
    snprintf(group, sizeof(group), "%s", r->group);
    for (int j = 0; j < g_pending_nout; j++)
        if (g_pending_out[j] == 1)
            ensure_monitor_sink();
    for (int i = 0; i < g_pending_nin; i++)
        for (int j = 0; j < g_pending_nout; j++)
            add_edge_group(group, g_in[g_pending_in[i]].pcm,
                           g_out[g_pending_out[j]].name, 0.0f);
    pending_clear();
    refresh();
    {
        int idx = find_rv_group(group);
        if (idx >= 0)
            g_route_sel = idx;
    }
    clamp_selection();
    set_msg(0, "route assembled");
}

static void toggle_input(int in)
{
    RView *r;
    char group[32];
    int focus, isel, osel, pos;
    const char *src;

    if (g_nrv == 0)
        return;
    r = &g_rv[g_route_sel];
    pending_sync(r);
    snprintf(group, sizeof(group), "%s", r->group);
    focus = g_focus;
    isel = g_in_sel;
    osel = g_out_sel;
    pos = route_in_pos(r, in);
    src = g_in[in].pcm;

    if (pos >= 0) {
        if (r->is_do && in == 0) {
            set_msg(1, "[DO] apps is a built-in input and cannot be removed");
            return;
        }
        for (int i = 0; i < r->nouts; i++)
            remove_edge_group(group, src, g_out[r->outs[i]].name);
        restore_group(group, focus, isel, osel);
        set_msg(0, "input removed: %s", g_in[in].label);
        return;
    }

    if (is_empty_extra(r)) {
        int found = -1;
        for (int i = 0; i < g_pending_nin; i++)
            if (g_pending_in[i] == in) {
                found = i;
                break;
            }
        if (found >= 0) {
            memmove(&g_pending_in[found], &g_pending_in[found + 1],
                    (size_t)(g_pending_nin - found - 1) *
                        sizeof(g_pending_in[0]));
            g_pending_nin--;
            set_msg(0, "input unselected: %s", g_in[in].label);
        } else {
            if (g_pending_nin < MAX_IN)
                g_pending_in[g_pending_nin++] = in;
            set_msg(0, "input selected: %s (add an output)", g_in[in].label);
        }
        if (g_pending_nin && g_pending_nout)
            materialize_pending(r);
        return;
    }

    if (r->is_do && r->nouts == 0) {
        set_msg(1, "DO has no outputs; add an output first");
        return;
    }
    if (r->is_di)
        ensure_di_sink();
    for (int i = 0; i < r->nouts; i++)
        add_edge_group(group, src, g_out[r->outs[i]].name, 0.0f);
    restore_group(group, focus, isel, osel);
    set_msg(0, "input added: %s", g_in[in].label);
}

static void toggle_output(int out)
{
    RView *r;
    char group[32];
    int focus, isel, osel, pos;

    if (g_nrv == 0)
        return;
    r = &g_rv[g_route_sel];
    if (out == 0) {
        if (r->is_di)
            set_msg(1, "[DI] is the fixed output of R2 and cannot be removed");
        else
            set_msg(1, "[DI] is only available in route R2 [DI]");
        return;
    }
    if (out == 1 && r->is_di) {
        set_msg(1, "DI has a fixed output; monitor is a separate bus");
        return;
    }
    pending_sync(r);
    snprintf(group, sizeof(group), "%s", r->group);
    focus = g_focus;
    isel = g_in_sel;
    osel = g_out_sel;
    pos = route_out_pos(r, out);

    if (pos >= 0) {
        if (r->is_di) {
            set_msg(1, "DI has a fixed output");
            return;
        }
        for (int i = 0; i < r->nins; i++)
            remove_edge_group(group, g_in[r->ins[i]].pcm,
                              g_out[out].name);
        restore_group(group, focus, isel, osel);
        set_msg(0, "output removed: %s", g_out[out].label);
        return;
    }

    if (is_empty_extra(r)) {
        int found = -1;
        for (int i = 0; i < g_pending_nout; i++)
            if (g_pending_out[i] == out) {
                found = i;
                break;
            }
        if (found >= 0) {
            memmove(&g_pending_out[found], &g_pending_out[found + 1],
                    (size_t)(g_pending_nout - found - 1) *
                        sizeof(g_pending_out[0]));
            g_pending_nout--;
            set_msg(0, "output unselected: %s", g_out[out].label);
        } else {
            if (g_pending_nout < MAX_OUT)
                g_pending_out[g_pending_nout++] = out;
            set_msg(0, "output selected: %s (add an input)", g_out[out].label);
        }
        if (g_pending_nin && g_pending_nout)
            materialize_pending(r);
        return;
    }

    if (r->is_di) {
        set_msg(1, "DI has a fixed output");
        return;
    }
    if (r->nins == 0) {
        set_msg(1, "add at least one input first");
        return;
    }
    if (out == 1)
        ensure_monitor_sink();
    for (int i = 0; i < r->nins; i++)
        add_edge_group(group, g_in[r->ins[i]].pcm, g_out[out].name,
                       r->gain[i]);
    restore_group(group, focus, isel, osel);
    set_msg(0, "output added: %s", g_out[out].label);
}

static void adjust_selected_gain(float delta)
{
    RView *r;
    char group[32];
    int focus, isel, osel, pos;
    float gain;

    if (g_nrv == 0)
        return;
    if (g_focus != 0) {
        set_msg(1, "volume is adjusted in the INPUTS panel (Left)");
        return;
    }
    r = &g_rv[g_route_sel];
    pos = route_in_pos(r, g_in_sel);
    if (pos < 0) {
        set_msg(1, "this input is not part of R%d", r->id);
        return;
    }
    snprintf(group, sizeof(group), "%s", r->group);
    focus = 0;
    isel = g_in_sel;
    osel = g_out_sel;
    gain = r->gain[pos] + delta;
    if (gain < -60.0f)
        gain = -60.0f;
    if (gain > 12.0f)
        gain = 12.0f;
    for (int i = 0; i < r->nouts; i++)
        add_edge_group(group, g_in[r->ins[pos]].pcm,
                       g_out[r->outs[i]].name, gain);
    restore_group(group, focus, isel, osel);
    set_msg(0, "%s: %+.1f dB", g_in[isel].label, gain);
}

static void delete_selected_route(void)
{
    RView *r;
    char group[32];

    if (g_nrv == 0)
        return;
    r = &g_rv[g_route_sel];
    if (r->is_do || r->is_di) {
        set_msg(1, "DO and DI always exist; remove only their members");
        return;
    }
    snprintf(group, sizeof(group), "%s", r->group);
    tui_cmd("group del %s", group);
    pending_clear();
    refresh();
    g_focus = 1;
    clamp_selection();
    set_msg(0, "route %s removed", group);
}

static void delete_selected(void)
{
    RView *r;

    if (g_nrv == 0)
        return;
    r = &g_rv[g_route_sel];
    if (g_focus == 1) {
        delete_selected_route();
    } else if (g_focus == 0) {
        if (!member_in(r, g_in_sel))
            set_msg(1, "this input is not part of R%d", r->id);
        else
            toggle_input(g_in_sel);
    } else {
        if (!member_out(r, g_out_sel))
            set_msg(1, "this output is not part of R%d", r->id);
        else
            toggle_output(g_out_sel);
    }
}

static void create_empty_route(void)
{
    char name[32];
    int idx;

    for (int n = 3; n < 1000; n++) {
        snprintf(name, sizeof(name), "R%d", n);
        if (!group_exists(name) && find_rv_group(name) < 0)
            break;
    }
    if (tui_cmd("group add %s", name) < 0)
        return;
    pending_clear();
    refresh();
    idx = find_rv_group(name);
    if (idx >= 0)
        g_route_sel = idx;
    g_focus = 1;
    snprintf(g_pending_group, sizeof(g_pending_group), "%s", name);
    set_msg(0, "created empty route %s - mark inputs and outputs", name);
}

static void draw_header(void)
{
    int W = tb_width();
    char right[256];

    draw_pad(0, 0, W, C_ACCENT | TB_BOLD, C_BG, " audioroute for alsa");
    snprintf(right, sizeof(right), " %s  latency %d ms  daemon %s ",
             g_themes[g_theme].name, g_v.latency,
             !g_health ? "off" : g_health_err ? "err" : "ok");
    draw_clip(W - text_width(right), 0, W, C_DIM, C_BG, right, 1);
    draw_pad(1, 1, W - 2, C_DIM, C_BG,
             " DO: apps -> outputs (tap loopback_tap)   "
             "DI: inputs -> apps (tap virtmic)   [MON] monitor tap   "
             "[x] in route   Left/Right panel ");
}

static void draw_routes_panel(int x, int y, int w, int h)
{
    int rows = h - 2;
    int i;

    if (rows < 1)
        return;
    if (g_route_sel < g_route_top)
        g_route_top = g_route_sel;
    if (g_route_sel >= g_route_top + rows)
        g_route_top = g_route_sel - rows + 1;
    if (g_route_top < 0)
        g_route_top = 0;

    for (i = 0; i < rows && g_route_top + i < g_nrv; i++) {
        int idx = g_route_top + i;
        RView *r = &g_rv[idx];
        char line[256];
        uintattr_t fg = idx == g_route_sel ? C_ACCENT : C_FG;

        if (r->is_do)
            snprintf(line, sizeof(line), "%c R%d [DO] %d->%d",
                     idx == g_route_sel ? '>' : ' ', r->id, r->nins,
                     r->nouts);
        else if (r->is_di)
            snprintf(line, sizeof(line), "%c R%d [DI] %d->%d",
                     idx == g_route_sel ? '>' : ' ', r->id, r->nins,
                     r->nouts);
        else
            snprintf(line, sizeof(line), "%c %-8s %d->%d",
                     idx == g_route_sel ? '>' : ' ', r->group, r->nins,
                     r->nouts);
        if (idx == g_route_sel && g_focus == 1)
            draw_pad(x + 1, y + 1 + i, w - 2, fg | TB_REVERSE, C_BG, line);
        else
            draw_pad(x + 1, y + 1 + i, w - 2, fg, C_BG, line);
    }
}

static void draw_in_panel(int x, int y, int w, int h)
{
    RView *r = g_nrv ? &g_rv[g_route_sel] : NULL;
    int rows = h - 2;
    char compact[256];

    if (rows < 1)
        return;
    if (g_in_sel < g_in_top)
        g_in_top = g_in_sel;
    if (g_in_sel >= g_in_top + rows)
        g_in_top = g_in_sel - rows + 1;
    if (g_in_top < 0)
        g_in_top = 0;

    for (int i = 0; i < rows && g_in_top + i < g_nin; i++) {
        int idx = g_in_top + i;
        int mark = member_in(r, idx);
        int selected = g_focus == 0 && idx == g_in_sel;
        char line[512];
        uintattr_t fg = selected ? C_ACCENT : mark ? C_INPUT : C_FG;

        if (idx == 0)
            snprintf(line, sizeof(line), "[%c] [DO] apps", mark ? 'x' : ' ');
        else
            snprintf(line, sizeof(line), "[%c] i%d %s", mark ? 'x' : ' ',
                     idx, compact_desc(g_in[idx].label, compact,
                                       sizeof(compact)));
        if (selected)
            draw_pad(x + 1, y + 1 + i, w - 2, fg | TB_REVERSE, C_BG, line);
        else
            draw_pad(x + 1, y + 1 + i, w - 2, fg, C_BG, line);
    }
}

static void draw_out_panel(int x, int y, int w, int h)
{
    RView *r = g_nrv ? &g_rv[g_route_sel] : NULL;
    int rows = h - 2;
    char compact[256];

    if (rows < 1)
        return;
    if (g_out_sel < g_out_top)
        g_out_top = g_out_sel;
    if (g_out_sel >= g_out_top + rows)
        g_out_top = g_out_sel - rows + 1;
    if (g_out_top < 0)
        g_out_top = 0;

    for (int i = 0; i < rows && g_out_top + i < g_nout; i++) {
        int idx = g_out_top + i;
        int mark;
        int selected = g_focus == 2 && idx == g_out_sel;
        char line[512];
        uintattr_t fg;

        if (idx == 0) {
            mark = r && r->is_di;
            snprintf(line, sizeof(line), "[%c] [DI] apps", mark ? 'x' : ' ');
        } else if (idx == 1) {
            mark = member_out(r, idx);
            snprintf(line, sizeof(line), "[%c] [MON] monitor (cava)",
                     mark ? 'x' : ' ');
        } else {
            mark = member_out(r, idx);
            snprintf(line, sizeof(line), "[%c] o%d %s", mark ? 'x' : ' ',
                     idx - 1, compact_desc(g_out[idx].label, compact,
                                           sizeof(compact)));
        }
        fg = selected ? C_ACCENT : mark ? C_OUTPUT : C_FG;
        if (selected)
            draw_pad(x + 1, y + 1 + i, w - 2, fg | TB_REVERSE, C_BG, line);
        else
            draw_pad(x + 1, y + 1 + i, w - 2, fg, C_BG, line);
    }
}

static void draw_input_line(int x, int y, int iw, int gain_x, int con_x,
                            int branch, int nins, int nouts, RView *r, int i)
{
    char label[256], gain[32], compact[256];

    if (g_in[r->ins[i]].special)
        snprintf(label, sizeof(label), "[DO] apps");
    else
        snprintf(label, sizeof(label), "i%d %s", r->ins[i],
                 compact_desc(g_in[r->ins[i]].label, compact,
                              sizeof(compact)));
    snprintf(gain, sizeof(gain), "%+5.1f dB", r->gain[i]);

    draw_clip(x, y, iw, C_INPUT, C_BG, label, 1);
    draw_clip(gain_x, y, 8, C_DIM, C_BG, gain, 0);

    if (nins == 1) {
        tb_set_cell(con_x, y, 0x2500, C_DIM, C_BG);
        tb_set_cell(con_x + 1, y, 0x2500, C_DIM, C_BG);
    } else if (i == 0) {
        tb_set_cell(con_x, y, 0x2510, C_DIM, C_BG);
    } else if (i < nins - 1) {
        tb_set_cell(con_x, y, 0x2524, C_DIM, C_BG);
    } else {
        tb_set_cell(con_x, y, 0x2534, C_DIM, C_BG);
    }

    if (i == nins - 1) {
        int xx;
        for (xx = con_x + (nins == 1 ? 2 : 1); xx < branch; xx++)
            tb_set_cell(xx, y, 0x2500, C_DIM, C_BG);
        if (nouts > 0)
            tb_set_cell(branch, y, 0x252C, C_DIM, C_BG);
        else
            draw_clip(branch, y, 28, C_DIM, C_BG,
                      "-> (no outputs; o)", 0);
    }
}

static void draw_chain(int x, int y, int w, int h)
{
    RView tmp;
    RView *r;
    int tx = x + 2, ty = y + 1;
    int iw, gain_x, con_x, branch;
    int total;
    char head[256];

    if (g_nrv == 0) {
        draw_clip(tx, ty, w - 4, C_DIM, C_BG, "no routes", 0);
        return;
    }
    r = &g_rv[g_route_sel];
    tmp = *r;
    if (is_empty_extra(r) && strcmp(g_pending_group, r->group) == 0) {
        for (int i = 0; i < g_pending_nin && tmp.nins < MAX_IN; i++) {
            tmp.ins[tmp.nins] = g_pending_in[i];
            tmp.gain[tmp.nins] = 0.0f;
            tmp.nins++;
        }
        for (int i = 0; i < g_pending_nout && tmp.nouts < MAX_OUT; i++)
            tmp.outs[tmp.nouts++] = g_pending_out[i];
        r = &tmp;
    }

    if (r->is_do)
        snprintf(head, sizeof(head), "R%d  [DO]  default output", r->id);
    else if (r->is_di)
        snprintf(head, sizeof(head), "R%d  [DI]  default input", r->id);
    else
        snprintf(head, sizeof(head), "%s  route", r->group);
    draw_clip(tx, ty, w - 4, C_ROUTE | TB_BOLD, C_BG, head, 1);
    if (h < 4)
        return;

    if (r->nins == 0 && r->nouts == 0) {
        draw_clip(tx, ty + 2, w - 4, C_DIM, C_BG,
                  "(empty route: mark inputs and outputs)", 0);
        return;
    }

    /* Compact mode for short terminals: one summary line instead of a tree. */
    total = 2 + r->nins + r->nouts;
    if (total > h - 2) {
        char line[512];
        int n = 0;
        n += snprintf(line + n, sizeof(line) - (size_t)n, " ");
        for (int i = 0; i < r->nins && n < (int)sizeof(line) - 16; i++) {
            if (i)
                n += snprintf(line + n, sizeof(line) - (size_t)n, "+");
            n += snprintf(line + n, sizeof(line) - (size_t)n,
                          r->ins[i] == 0 ? "[DO]" : "i%d", r->ins[i]);
        }
        n += snprintf(line + n, sizeof(line) - (size_t)n, " -> ");
        for (int i = 0; i < r->nouts && n < (int)sizeof(line) - 16; i++) {
            if (i)
                n += snprintf(line + n, sizeof(line) - (size_t)n, "+");
            n += snprintf(line + n, sizeof(line) - (size_t)n,
                          r->outs[i] == 0 ? "[DI]" : "o%d", r->outs[i]);
        }
        draw_clip(tx, ty + 2, w - 4, C_DIM, C_BG, line, 1);
        return;
    }

    ty += 2;
    iw = w / 2 - 8;
    if (iw < 14)
        iw = 14;
    if (iw > 42)
        iw = 42;
    gain_x = tx + iw + 2;
    con_x = gain_x + 8;
    branch = con_x + 4;

    for (int i = 0; i < r->nins; i++)
        draw_input_line(tx, ty + i, iw, gain_x, con_x, branch, r->nins,
                        r->nouts, r, i);

    if (r->nouts == 0)
        return;

    for (int j = 0; j < r->nouts; j++) {
        int yy = ty + r->nins + j;
        char label[256], compact[256];
        int out = r->outs[j];

        if (out == 0)
            snprintf(label, sizeof(label), "[DI] apps");
        else if (out == 1)
            snprintf(label, sizeof(label), "[MON] monitor (cava)");
        else
            snprintf(label, sizeof(label), "o%d %s", out - 1,
                     compact_desc(g_out[out].label, compact,
                                  sizeof(compact)));
        tb_set_cell(branch, yy, j == r->nouts - 1 ? 0x2514 : 0x251C,
                    C_DIM, C_BG);
        tb_set_cell(branch + 1, yy, 0x2500, C_DIM, C_BG);
        tb_set_cell(branch + 2, yy, '>', C_DIM, C_BG);
        draw_clip(branch + 4, yy, w - (branch - x) - 6, C_OUTPUT, C_BG,
                  label, 1);
    }
}

static void draw_detail_bar(int y)
{
    int W = tb_width();
    char line[1024];

    if (g_focus == 0 && g_nin > 0) {
        InDev *d = &g_in[g_in_sel];
        if (d->special)
            snprintf(line, sizeof(line),
                     " INPUT  [DO] apps (application audio)  [loopback_tap]");
        else
            snprintf(line, sizeof(line), " INPUT  i%d  %s  [%s]", g_in_sel,
                     d->label, d->pcm);
        draw_pad(0, y, W, C_INPUT, C_BG, line);
    } else if (g_focus == 2 && g_nout > 0) {
        OutDev *d = &g_out[g_out_sel];
        if (g_out_sel == 0)
            snprintf(line, sizeof(line),
                     " OUTPUT  [DI] apps (application microphone)  [virtmic]");
        else if (g_out_sel == 1)
            snprintf(line, sizeof(line),
                     " OUTPUT  [MON] monitor tap  [monitor]");
        else
            snprintf(line, sizeof(line), " OUTPUT  o%d  %s  [%s]",
                     g_out_sel - 1, d->label, d->name);
        draw_pad(0, y, W, C_OUTPUT, C_BG, line);
    } else if (g_nrv > 0) {
        RView *r = &g_rv[g_route_sel];
        if (r->is_do)
            snprintf(line, sizeof(line),
                     " ROUTE  R1  [DO]  tap loopback_tap  inputs %d, "
                     "outputs %d", r->nins, r->nouts);
        else if (r->is_di)
            snprintf(line, sizeof(line),
                     " ROUTE  R2  [DI]  tap virtmic  inputs %d, outputs %d",
                     r->nins, r->nouts);
        else
            snprintf(line, sizeof(line),
                     " ROUTE  %s  inputs %d, outputs %d", r->group,
                     r->nins, r->nouts);
        draw_pad(0, y, W, C_ROUTE, C_BG, line);
    } else {
        draw_pad(0, y, W, C_DIM, C_BG, "");
    }
}

static void draw_footer(void)
{
    int W = tb_width(), H = tb_height();

    if (H < 2)
        return;
    if (g_msg[0])
        draw_pad(0, H - 2, W, g_msg_err ? C_ERROR : C_OUTPUT, C_BG, g_msg);
    else
        draw_pad(0, H - 2, W, C_DIM, C_BG, "");

    if (g_focus == 0)
        draw_pad(0, H - 1, W, C_FG | TB_BOLD, C_BG,
                 " Up/Down input  Enter toggle  Del remove  Right routes  "
                 "+/- volume  s save  t theme  ? help  q");
    else if (g_focus == 1)
        draw_pad(0, H - 1, W, C_FG | TB_BOLD, C_BG,
                 " Up/Down route  Enter inputs  Ins new  Del delete  Left/Right panel  "
                 "s save  t theme  ? help  q");
    else
        draw_pad(0, H - 1, W, C_FG | TB_BOLD, C_BG,
                 " Up/Down output  Enter toggle  Del remove  Left routes  "
                 "s save  t theme  ? help  q");
}

static void draw_main(void)
{
    int W = tb_width(), H = tb_height();
    int top_y = 2;
    int chain_h = H / 3;
    int top_h;
    int w1, w2, w3;

    if (chain_h < 4)
        chain_h = 4;
    if (chain_h > 12)
        chain_h = 12;
    top_h = H - 5 - chain_h;
    if (top_h < 3)
        top_h = 3;
    w1 = W / 3;
    w2 = W / 3;
    w3 = W - w1 - w2;

    tb_clear();
    draw_header();
    box_draw(0, top_y, w1, top_h, "INPUTS", C_BORDER, C_ACCENT);
    box_draw(w1, top_y, w2, top_h, "ROUTES", C_BORDER, C_ACCENT);
    box_draw(w1 + w2, top_y, w3, top_h, "OUTPUTS", C_BORDER, C_ACCENT);
    draw_in_panel(0, top_y, w1, top_h);
    draw_routes_panel(w1, top_y, w2, top_h);
    draw_out_panel(w1 + w2, top_y, w3, top_h);
    draw_detail_bar(top_y + top_h);
    box_draw(0, top_y + top_h + 1, W, chain_h, "CHAIN", C_BORDER,
             C_ROUTE);
    draw_chain(0, top_y + top_h + 1, W, chain_h);
    draw_footer();
    tb_present();
}

static void draw_help(void)
{
    static const char *lines[] = {
        "",
        "  Three panels: inputs on the left, routes in the centre, outputs on the right.",
        "  [x] marks devices that belong to the selected route.",
        "",
        "  R1 [DO] - default output: application audio -> outputs",
        "  R2 [DI] - default input:  inputs -> application microphone",
        "  R3+     - extra routes; create and delete them as needed",
        "  DO and DI always exist and are never deleted.",
        "",
        "  cava/recorders read a tap, NOT a route:",
        "    loopback_tap - copy of DO (music), source for cava",
        "    virtmic      - DI (application microphone)",
        "    monitor      - separate monitor (cava) without DI",
        "  To let cava see the mix: add [MON] to R1/an extra route,",
        "  cava: source = monitor. DI stays the application microphone.",
        "  The DO -> DI loop is only for adding music to DI;",
        "  it is a second mix copy, not output-to-input feedback.",
        "",
        "  Left/Right  switch inputs / routes / outputs panels",
        "  Up/Down     select a row in the current panel",
        "  Enter       routes: jump to inputs;",
        "              inputs/outputs: toggle membership in the route",
        "  Ins / a     create an extra route",
        "  Del / d     delete an extra route or remove a member",
        "  +/-         volume of the selected input in the route",
        "  [ / ]       latency -5 / +5 ms",
        "  s           save config",
        "  t           next theme",
        "  r           refresh device list",
        "  ? / Esc     close help",
        "  q           quit",
        NULL,
    };
    int W = tb_width(), H = tb_height();
    int y0 = H > 26 ? 2 : 0;

    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            tb_set_cell(x, y, ' ', C_FG, C_BG);
    box_draw(0, 0, W, H, "audioroute for alsa - help", C_BORDER, C_ACCENT);
    for (int i = 0; lines[i] && y0 + i < H - 1; i++)
        draw_clip(1, y0 + i, W - 2, i >= 9 ? C_DIM : C_FG, C_BG, lines[i],
                  1);
    tb_present();
}

/* ---------- input handling ---------- */

static int handle_key(struct tb_event *ev)
{
    int ch = ev->ch ? tolower((int)ev->ch) : 0;
    int counts[3];
    int *sel[3];

    counts[0] = g_nin;
    counts[1] = g_nrv;
    counts[2] = g_nout;
    sel[0] = &g_in_sel;
    sel[1] = &g_route_sel;
    sel[2] = &g_out_sel;

    if (ev->key == TB_KEY_TAB) {
        g_focus = (g_focus + 1) % 3;
        return 0;
    }
    if (ev->key == TB_KEY_ARROW_LEFT) {
        if (g_focus == 2)
            g_focus = 1;
        else if (g_focus == 1)
            g_focus = 0;
        return 0;
    }
    if (ev->key == TB_KEY_ARROW_RIGHT) {
        if (g_focus == 0)
            g_focus = 1;
        else if (g_focus == 1)
            g_focus = 2;
        return 0;
    }
    if (ev->key == TB_KEY_ARROW_UP) {
        if (*sel[g_focus] > 0)
            (*sel[g_focus])--;
        return 0;
    }
    if (ev->key == TB_KEY_ARROW_DOWN) {
        if (*sel[g_focus] + 1 < counts[g_focus])
            (*sel[g_focus])++;
        return 0;
    }
    if (ev->key == TB_KEY_HOME) {
        *sel[g_focus] = 0;
        return 0;
    }
    if (ev->key == TB_KEY_END) {
        *sel[g_focus] = counts[g_focus] ? counts[g_focus] - 1 : 0;
        return 0;
    }
    if (ev->key == TB_KEY_ENTER) {
        if (g_focus == 1) {
            if (g_nrv)
                set_msg(0, "selected R%d - mark inputs/outputs",
                        g_rv[g_route_sel].id);
            g_focus = 0;
        } else if (g_focus == 0) {
            toggle_input(g_in_sel);
        } else {
            toggle_output(g_out_sel);
        }
        return 0;
    }
    if (ev->key == TB_KEY_INSERT) {
        create_empty_route();
        return 0;
    }
    if (ev->key == TB_KEY_DELETE) {
        delete_selected();
        return 0;
    }
    if (ev->ch == 0)
        return 0;

    if (ch == 'q')
        return -1;
    if (ch == 'r') {
        reload_devices();
        refresh();
        set_msg(0, "refreshed: %d inputs, %d outputs", g_nin - 1,
                g_nout - 1);
    } else if (ch == 't') {
        theme_next();
    } else if (ch == '?') {
        draw_help();
        struct tb_event e;
        while (tb_poll_event(&e) >= 0) {
            if (e.type == TB_EVENT_KEY &&
                (e.key == TB_KEY_ESC || e.ch == '?' || e.ch == 'q'))
                break;
        }
    } else if (ch == 's') {
        tui_cmd("save");
    } else if (ch == 'a') {
        create_empty_route();
    } else if (ch == 'i') {
        g_focus = 0;
    } else if (ch == 'o') {
        g_focus = 2;
    } else if (ch == 'd') {
        delete_selected();
    } else if (ch == '[' || ch == ']') {
        int ms = g_v.latency + (ch == '[' ? -5 : 5);
        if (ms < 2)
            ms = 2;
        if (ms > 1000)
            ms = 1000;
        tui_cmd("latency %d", ms);
        refresh();
        set_msg(0, "latency: %d ms", ms);
    } else if (ch == '+' || ch == '=') {
        adjust_selected_gain(1.0f);
    } else if (ch == '-') {
        adjust_selected_gain(-1.0f);
    }
    return 0;
}

int main(void)
{
    struct tb_event ev;

    if (tb_init() != 0) {
        fprintf(stderr, "failed to initialize terminal\n");
        return 1;
    }
    if (tb_set_output_mode(TB_OUTPUT_256) != 0)
        g_color = 0;
    if (getenv("NO_COLOR"))
        g_color = 0;
    theme_apply();
    reload_devices();
    refresh();
    g_focus = 1;
    set_msg(0, "R1 [DO] always exists; Left/Right panels, Enter selects/toggles");

    for (;;) {
        int r;

        clamp_selection();
        draw_main();
        r = tb_peek_event(&ev, 1000);
        if (r == TB_ERR_NO_EVENT) {
            refresh();
            continue;
        }
        if (r == TB_ERR_POLL)
            continue;
        if (r < 0)
            break;
        if (ev.type == TB_EVENT_RESIZE)
            continue;
        if (ev.type != TB_EVENT_KEY)
            continue;
        if (handle_key(&ev) < 0)
            break;
    }
    tb_shutdown();
    return 0;
}
