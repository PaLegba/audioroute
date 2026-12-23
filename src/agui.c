/* agui: optional X11 client for arouted. No OpenGL, X11/XShm only. */
#include "common.h"
#include "ui_model.h"

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <X11/keysym.h>
#include <X11/extensions/XShm.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <time.h>
#include <unistd.h>
#include <limits.h>
#include <math.h>
#include <locale.h>
#include <signal.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#define NK_INCLUDE_FIXED_TYPES
#define NK_INCLUDE_STANDARD_IO
#define NK_INCLUDE_STANDARD_VARARGS
#define NK_INCLUDE_DEFAULT_ALLOCATOR
#define NK_INCLUDE_FONT_BAKING
#define NK_INCLUDE_DEFAULT_FONT
#define NK_INCLUDE_SOFTWARE_FONT
#define NK_IMPLEMENTATION
#define NK_XLIBSHM_IMPLEMENTATION
#define NK_RAWFB_IMPLEMENTATION
#include "nuklear.h"
#include "nuklear_rawfb.h"
#include "nuklear_xlib.h"

#define HEADER_H 44.0f
#define FOOTER_H 24.0f
#define NODE_H 26.0f
#define NODE_GAP 2.0f
#define MENU_ROW 24.0f
#define TEX_SIZE (1024 * 1024 * 4)

#define MAX_BT 32

typedef struct {
    char mac[32];
    char name[AR_MAX_NAME];
    int connected;
} BtRow;

typedef struct {
    float x0, y0, x1, y1;
    float cx, cy;
    struct nk_color col;
    int dir, ri, idx;
} UiLink;

#define MAX_LINKS (UI_MAX_EDGES * 2)
static UiLink g_links[MAX_LINKS];
static int g_nlinks;

enum { TAB_ROUTES, TAB_BT };
enum { M_NONE, M_IN, M_OUT, M_ROUTE, M_ADD, M_LINK };

static struct nk_color C_BG, C_PANEL, C_NODE, C_NODE_HOVER, C_NODE_SEL;
static struct nk_color C_BORDER, C_TEXT, C_DIM, C_ACCENT, C_INPUT, C_OUTPUT;
static struct nk_color C_ERROR, C_BTN, C_BTN_HOVER, C_BTN_DOWN;

static unsigned char *g_tex;
static struct nk_font_atlas g_atlas;
static struct nk_font *g_font;

static int g_tab = TAB_ROUTES;
static int g_route;
static int g_menu;
static int g_menu_route;
static int g_menu_idx;
static char g_menu_group[32];
static struct nk_rect g_menu_rect;
static float g_menu_gain[UI_MAX_IN];
static unsigned char g_menu_dirty[UI_MAX_IN];

static char g_pending_group[32];
static int g_pending_in[UI_MAX_IN], g_pending_nin;
static int g_pending_out[UI_MAX_OUT], g_pending_nout;

static char g_msg[512];
static int g_msg_err;
static int g_health, g_health_err;
static int g_win_w = 1100, g_win_h = 720;
static int g_quit;
static int g_menu_placed;
static int g_block_main;
static float g_col_x[3], g_col_w, g_graph_top;
static int g_graph_rows;
static int g_route_rows;
static int g_off[3];

static int g_ord_in[UI_MAX_IN], g_row_in[UI_MAX_IN];
static int g_nord_in;
static int g_ord_out[UI_MAX_OUT], g_row_out[UI_MAX_OUT];
static int g_nord_out;
static int g_link_dir, g_link_idx;

static int g_hover_valid;
static int g_hover_link;
static float g_hover_dist;

static BtRow g_bt[MAX_BT];
static int g_nbt;
static int g_bt_sel;
static int g_bt_off;
static pid_t g_bt_pid = -1;
static char g_bt_job[128];

static void menu_place(struct nk_context *ctx);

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
    char *nl;

    if (strncmp(p, "ok", 2) == 0) {
        p += 2;
        while (*p == ' ')
            p++;
    } else if (strncmp(p, "err ", 4) == 0) {
        p += 4;
    }
    snprintf(dst, cap, "%.500s", p);
    nl = strchr(dst, '\n');
    if (nl)
        *nl = '\0';
}

static int raw_cmd(const char *fmt, ...)
{
    char cmd[AR_MAX_LINE], resp[65536], msg[512];
    va_list ap;
    int rc;

    va_start(ap, fmt);
    vsnprintf(cmd, sizeof(cmd), fmt, ap);
    va_end(ap);
    rc = ar_request(cmd, resp, sizeof(resp));
    strip_reply(resp, msg, sizeof(msg));
    set_msg(rc < 0, "%s", msg);
    return rc;
}

static void clamp_route(void)
{
    if (ui_db.nroutes <= 0)
        g_route = 0;
    else if (g_route >= ui_db.nroutes)
        g_route = ui_db.nroutes - 1;
    else if (g_route < 0)
        g_route = 0;
}

static void ensure_route_visible(int idx)
{
    if (g_route_rows <= 0 || idx < 0 || idx >= ui_db.nroutes)
        return;
    if (idx < g_off[1])
        g_off[1] = idx;
    if (idx >= g_off[1] + g_route_rows)
        g_off[1] = idx - g_route_rows + 1;
}

static void bt_scan_rows(void)
{
    int i;

    g_nbt = 0;
    for (i = 0; i < ui_db.ndevs && g_nbt < MAX_BT; i++) {
        const ArDevice *d = &ui_db.devs[i];
        const char *mac;
        const char *sep;
        BtRow *b;
        int j, found = 0;

        if (strncmp(d->pcm, "bluealsa:DEV=", 13) != 0)
            continue;
        mac = d->pcm + 13;
        sep = strchr(mac, ',');
        for (j = 0; j < g_nbt; j++)
            if (strncmp(g_bt[j].mac, mac, sep ? (size_t)(sep - mac) : 17) == 0)
                found = 1;
        if (found)
            continue;
        b = &g_bt[g_nbt++];
        memset(b, 0, sizeof(*b));
        snprintf(b->mac, sizeof(b->mac), "%.*s",
                 sep ? (int)(sep - mac) : 17, mac);
        sep = strstr(d->desc, " [");
        if (sep) {
            size_t n = (size_t)(sep - d->desc);
            if (n >= sizeof(b->name))
                n = sizeof(b->name) - 1;
            memcpy(b->name, d->desc, n);
            b->name[n] = '\0';
        } else {
            memcpy(b->name, b->mac, sizeof(b->name));
            b->name[sizeof(b->name) - 1] = '\0';
        }
        b->connected = strstr(d->desc, " not connected") == NULL &&
                       strstr(d->desc, " connected") != NULL;
    }
    if (g_nbt > 1) {
        BtRow tmp[MAX_BT];
        int n = 0;

        for (int k = 0; k < g_nbt; k++)
            if (g_bt[k].connected)
                tmp[n++] = g_bt[k];
        for (int k = 0; k < g_nbt; k++)
            if (!g_bt[k].connected)
                tmp[n++] = g_bt[k];
        memcpy(g_bt, tmp, sizeof(g_bt[0]) * (size_t)g_nbt);
    }
    if (g_bt_sel >= g_nbt)
        g_bt_sel = g_nbt ? g_nbt - 1 : 0;
}

static int desc_connected(const char *desc)
{
    return strstr(desc, "connected") != NULL &&
           strstr(desc, "not connected") == NULL;
}

static int in_active(int idx)
{
    UiRoute *r;

    if (idx == 0)
        return 1;
    for (int i = 0; i < ui_db.nedges; i++)
        if (strcmp(ui_db.edges[i].src, ui_db.in[idx].pcm) == 0)
            return 1;
    if (g_route >= 0 && g_route < ui_db.nroutes) {
        r = &ui_db.routes[g_route];
        if (!r->is_do && !r->is_di && r->nins == 0 && r->nouts == 0 &&
            strcmp(g_pending_group, r->group) == 0) {
            for (int i = 0; i < g_pending_nin; i++)
                if (g_pending_in[i] == idx)
                    return 1;
        }
    }
    return desc_connected(ui_db.in[idx].label);
}

static int out_active(int idx)
{
    UiRoute *r;

    if (idx < 2)
        return 1;
    for (int i = 0; i < ui_db.nedges; i++)
        if (strcmp(ui_db.edges[i].sink, ui_db.out[idx].name) == 0)
            return 1;
    if (g_route >= 0 && g_route < ui_db.nroutes) {
        r = &ui_db.routes[g_route];
        if (!r->is_do && !r->is_di && r->nins == 0 && r->nouts == 0 &&
            strcmp(g_pending_group, r->group) == 0) {
            for (int i = 0; i < g_pending_nout; i++)
                if (g_pending_out[i] == idx)
                    return 1;
        }
    }
    return desc_connected(ui_db.out[idx].label);
}

static void build_orders(void)
{
    int n;

    n = 0;
    for (int i = 0; i < ui_db.nin; i++)
        if (in_active(i)) {
            g_ord_in[n] = i;
            g_row_in[i] = n++;
        }
    for (int i = 0; i < ui_db.nin; i++)
        if (!in_active(i)) {
            g_ord_in[n] = i;
            g_row_in[i] = n++;
        }
    g_nord_in = n;

    n = 0;
    for (int i = 0; i < ui_db.nout; i++)
        if (out_active(i)) {
            g_ord_out[n] = i;
            g_row_out[i] = n++;
        }
    for (int i = 0; i < ui_db.nout; i++)
        if (!out_active(i)) {
            g_ord_out[n] = i;
            g_row_out[i] = n++;
        }
    g_nord_out = n;
}

static void refresh_model(int scan)
{
    char group[32] = "";
    int rc;

    if (g_route >= 0 && g_route < ui_db.nroutes)
        snprintf(group, sizeof(group), "%s", ui_db.routes[g_route].group);

    rc = ui_model_fetch();
    if (rc < 0 && ar_ensure_daemon() == 0)
        rc = ui_model_fetch();
    if (scan)
        ui_model_scan();
    ui_model_build();

    g_health = rc == 0;
    g_health_err = 0;
    for (int i = 0; i < ui_db.nsinks; i++)
        if (strstr(ui_db.sinks[i].state, "error"))
            g_health_err = 1;
    for (int i = 0; i < ui_db.nsources; i++)
        if (strstr(ui_db.sources[i].state, "error"))
            g_health_err = 1;
    if (rc < 0 && !g_msg[0])
        set_msg(1, "daemon unavailable");

    if (group[0]) {
        int idx = ui_find_route_group(group);
        if (idx >= 0)
            g_route = idx;
    }
    clamp_route();
    if (g_menu != M_NONE && g_menu_group[0]) {
        int idx = ui_find_route_group(g_menu_group);
        if (idx >= 0)
            g_menu_route = idx;
        else
            g_menu = M_NONE;
    }
    bt_scan_rows();
    build_orders();
}

/* ---------- actions ---------- */

static void ensure_mon(void);

static void pending_clear(void)
{
    g_pending_nin = 0;
    g_pending_nout = 0;
    g_pending_group[0] = '\0';
}

static void pending_sync(const UiRoute *r)
{
    if (!r || strcmp(g_pending_group, r->group) != 0)
        pending_clear();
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

static int route_empty(const UiRoute *r)
{
    return r && !r->is_do && !r->is_di && r->nins == 0 && r->nouts == 0;
}

static void materialize_pending(int ri)
{
    UiRoute *r;
    char group[32];

    if (ri < 0 || ri >= ui_db.nroutes)
        return;
    if (g_pending_nin == 0 || g_pending_nout == 0)
        return;
    r = &ui_db.routes[ri];
    snprintf(group, sizeof(group), "%s", r->group);
    for (int j = 0; j < g_pending_nout; j++)
        if (g_pending_out[j] == 1)
            ensure_mon();
    for (int i = 0; i < g_pending_nin; i++)
        for (int j = 0; j < g_pending_nout; j++)
            raw_cmd("group route %s %s %s 0.0", group,
                    ui_db.in[g_pending_in[i]].pcm,
                    ui_db.out[g_pending_out[j]].name);
    pending_clear();
    refresh_model(0);
    set_msg(0, "route %s assembled", group);
}

static int route_in_pos(const UiRoute *r, int in)
{
    for (int i = 0; i < r->nins; i++)
        if (r->ins[i] == in)
            return i;
    return -1;
}

static void ensure_sink(const char *name, const char *pcm)
{
    for (int i = 0; i < ui_db.nsinks; i++)
        if (strcmp(ui_db.sinks[i].name, name) == 0)
            return;
    raw_cmd("sink add %s %s", name, pcm);
}

static void ensure_di(void)
{
    ensure_sink(UI_DI_SINK, "plughw:CARD=Loopback,DEV=0,SUBDEV=1");
}

static void ensure_mon(void)
{
    ensure_sink(UI_MON_SINK, UI_MON_PCM);
}

static void toggle_input(int ri, int ii)
{
    UiRoute *r;
    const char *src;
    int pos;

    if (ri < 0 || ri >= ui_db.nroutes || ii < 0 || ii >= ui_db.nin)
        return;
    r = &ui_db.routes[ri];
    src = ui_db.in[ii].pcm;
    pending_sync(r);
    pos = route_in_pos(r, ii);

    if (route_empty(r)) {
        if (pending_has_in(ii)) {
            for (int i = 0; i < g_pending_nin; i++)
                if (g_pending_in[i] == ii) {
                    memmove(&g_pending_in[i], &g_pending_in[i + 1],
                            (size_t)(g_pending_nin - i - 1) *
                                sizeof(g_pending_in[0]));
                    g_pending_nin--;
                    break;
                }
            set_msg(0, "input unselected: %s", ui_db.in[ii].label);
        } else {
            if (g_pending_nin < UI_MAX_IN)
                g_pending_in[g_pending_nin++] = ii;
            snprintf(g_pending_group, sizeof(g_pending_group), "%s",
                     r->group);
            set_msg(0, "input selected: %s (add an output)",
                    ui_db.in[ii].label);
        }
        if (g_pending_nin && g_pending_nout)
            materialize_pending(ri);
        return;
    }

    if (pos >= 0) {
        if (r->is_do && ii == 0) {
            set_msg(1, "[DO] apps is a built-in input and cannot be removed");
            return;
        }
        for (int i = 0; i < r->nouts; i++)
            raw_cmd("group unroute %s %s %s", r->group, src,
                    ui_db.out[r->outs[i]].name);
        set_msg(0, "input removed: %s", ui_db.in[ii].label);
    } else {
        if (r->nouts == 0) {
            set_msg(1, "add an output to %s first", r->group);
            return;
        }
        if (r->is_di)
            ensure_di();
        for (int i = 0; i < r->nouts; i++)
            if (r->outs[i] == 1)
                ensure_mon();
        for (int i = 0; i < r->nouts; i++)
            raw_cmd("group route %s %s %s 0.0", r->group, src,
                    ui_db.out[r->outs[i]].name);
        set_msg(0, "input added: %s", ui_db.in[ii].label);
    }
    refresh_model(0);
}

static void toggle_output(int ri, int oi)
{
    UiRoute *r;

    if (ri < 0 || ri >= ui_db.nroutes || oi < 0 || oi >= ui_db.nout)
        return;
    r = &ui_db.routes[ri];
    if (oi == 0 && !r->is_di) {
        set_msg(1, "[DI] is only available in route R2 [DI]");
        return;
    }
    if (oi == 1 && r->is_di) {
        set_msg(1, "DI has a fixed output; monitor is a separate bus");
        return;
    }

    pending_sync(r);
    if (route_empty(r)) {
        if (pending_has_out(oi)) {
            for (int i = 0; i < g_pending_nout; i++)
                if (g_pending_out[i] == oi) {
                    memmove(&g_pending_out[i], &g_pending_out[i + 1],
                            (size_t)(g_pending_nout - i - 1) *
                                sizeof(g_pending_out[0]));
                    g_pending_nout--;
                    break;
                }
            set_msg(0, "output unselected: %s", ui_db.out[oi].label);
        } else {
            if (g_pending_nout < UI_MAX_OUT)
                g_pending_out[g_pending_nout++] = oi;
            snprintf(g_pending_group, sizeof(g_pending_group), "%s",
                     r->group);
            set_msg(0, "output selected: %s (add an input)",
                    ui_db.out[oi].label);
        }
        if (g_pending_nin && g_pending_nout)
            materialize_pending(ri);
        return;
    }

    if (ui_route_has_out(r, oi)) {
        if (r->is_di) {
            set_msg(1, "DI has a fixed output");
            return;
        }
        for (int i = 0; i < r->nins; i++)
            raw_cmd("group unroute %s %s %s", r->group,
                    ui_db.in[r->ins[i]].pcm, ui_db.out[oi].name);
        set_msg(0, "output removed: %s", ui_db.out[oi].label);
    } else {
        if (r->nins == 0) {
            set_msg(1, "add an input to %s first", r->group);
            return;
        }
        if (oi == 0)
            ensure_di();
        if (oi == 1)
            ensure_mon();
        for (int i = 0; i < r->nins; i++)
            raw_cmd("group route %s %s %s %.1f", r->group,
                    ui_db.in[r->ins[i]].pcm, ui_db.out[oi].name,
                    r->gain[i]);
        set_msg(0, "output added: %s", ui_db.out[oi].label);
    }
    refresh_model(0);
}

static void set_input_gain(int ri, int ii, float gain)
{
    UiRoute *r;
    int pos;

    if (ri < 0 || ri >= ui_db.nroutes)
        return;
    r = &ui_db.routes[ri];
    pos = route_in_pos(r, ii);
    if (pos < 0)
        return;
    for (int i = 0; i < r->nouts; i++)
        raw_cmd("group route %s %s %s %.1f", r->group,
                ui_db.in[r->ins[pos]].pcm, ui_db.out[r->outs[i]].name, gain);
    set_msg(0, "%s: %+.1f dB", ui_db.in[ii].label, gain);
    refresh_model(0);
}

static void commit_route_gains(int ri)
{
    UiRoute *r;
    int any = 0;

    if (ri < 0 || ri >= ui_db.nroutes)
        return;
    r = &ui_db.routes[ri];
    for (int i = 0; i < r->nins; i++) {
        if (!g_menu_dirty[i])
            continue;
        for (int j = 0; j < r->nouts; j++)
            raw_cmd("group route %s %s %s %.1f", r->group,
                    ui_db.in[r->ins[i]].pcm, ui_db.out[r->outs[j]].name,
                    g_menu_gain[i]);
        g_menu_dirty[i] = 0;
        any = 1;
    }
    if (any) {
        set_msg(0, "volume updated");
        refresh_model(0);
    }
}

static void create_route(void)
{
    char name[32] = "";
    int idx;

    for (int n = 3; n < 1000; n++) {
        snprintf(name, sizeof(name), "R%d", n);
        if (!ui_group_exists(name) && ui_find_route_group(name) < 0)
            break;
    }
    if (raw_cmd("group add %s", name) < 0)
        return;
    pending_clear();
    refresh_model(0);
    idx = ui_find_route_group(name);
    if (idx >= 0) {
        g_route = idx;
        ensure_route_visible(idx);
    }
    set_msg(0, "created empty route %s", name);
}

static void delete_route(int ri)
{
    char group[32];

    if (ri < 0 || ri >= ui_db.nroutes)
        return;
    if (ui_db.routes[ri].is_do || ui_db.routes[ri].is_di) {
        set_msg(1, "DO and DI always exist");
        return;
    }
    snprintf(group, sizeof(group), "%s", ui_db.routes[ri].group);
    raw_cmd("group del %s", group);
    pending_clear();
    g_menu = M_NONE;
    refresh_model(0);
    set_msg(0, "route %s removed", group);
}

static void open_route_menu(int row)
{
    UiRoute *rt;
    int lh;

    if (row < 0 || row >= ui_db.nroutes)
        return;
    if (g_route != row)
        pending_clear();
    g_route = row;
    rt = &ui_db.routes[row];
    g_menu = M_ROUTE;
    g_menu_placed = 0;
    g_menu_route = row;
    g_menu_idx = -1;
    snprintf(g_menu_group, sizeof(g_menu_group), "%s", rt->group);
    lh = rt->nins * 26 + 12;
    if (lh > 220)
        lh = 220;
    g_menu_rect = nk_rect(0, 0, 440, (float)(210 + lh));
    for (int j = 0; j < rt->nins; j++) {
        g_menu_gain[j] = rt->gain[j];
        g_menu_dirty[j] = 0;
    }
}

static int source_buffer(const char *pcm)
{
    for (int i = 0; i < ui_db.nsources; i++)
        if (strcmp(ui_db.sources[i].pcm, pcm) == 0)
            return ui_db.sources[i].buffer_ms;
    return -1;
}

static int sink_buffer(const char *name)
{
    for (int i = 0; i < ui_db.nsinks; i++)
        if (strcmp(ui_db.sinks[i].name, name) == 0)
            return ui_db.sinks[i].buffer_ms;
    return -1;
}

static void bump_latency(int delta)
{
    int ms = ui_db.latency + delta;

    if (ms < 2)
        ms = 2;
    if (ms > 1000)
        ms = 1000;
    raw_cmd("latency %d", ms);
    refresh_model(0);
    set_msg(0, "latency: %d ms", ms);
}

/* ---------- bluetooth worker ---------- */

static const char *abt_path(void)
{
    static char path[PATH_MAX];
    char self[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", self, sizeof(self) - 1);
    char *slash;

    if (n <= 0)
        return "abt";
    self[n] = '\0';
    slash = strrchr(self, '/');
    if (!slash)
        return "abt";
    snprintf(path, sizeof(path), "%.*s/abt", (int)(slash - self), self);
    if (access(path, X_OK) == 0)
        return path;
    return "abt";
}

static int bt_run(const char *cmd, const char *arg)
{
    pid_t pid;
    const char *path;
    int fd;

    if (g_bt_pid > 0)
        return -1;
    path = abt_path();
    pid = fork();
    if (pid < 0)
        return -1;
    if (pid == 0) {
        fd = open("/dev/null", O_WRONLY);
        if (fd >= 0) {
            dup2(fd, STDOUT_FILENO);
            dup2(fd, STDERR_FILENO);
            if (fd > 2)
                close(fd);
        }
        if (arg)
            execl(path, "abt", cmd, arg, (char *)NULL);
        else
            execl(path, "abt", cmd, (char *)NULL);
        _exit(127);
    }
    g_bt_pid = pid;
    snprintf(g_bt_job, sizeof(g_bt_job), "%s%s%s", cmd, arg ? " " : "",
             arg ? arg : "");
    set_msg(0, "Bluetooth: %s...", g_bt_job);
    return 0;
}

static void bt_poll(void)
{
    int st;
    pid_t p;

    if (g_bt_pid <= 0)
        return;
    p = waitpid(g_bt_pid, &st, WNOHANG);
    if (p != g_bt_pid)
        return;
    g_bt_pid = -1;
    if (WIFEXITED(st) && WEXITSTATUS(st) == 0)
        set_msg(0, "Bluetooth: done");
    else
        set_msg(1, "Bluetooth: failed (%s)", g_bt_job);
    refresh_model(1);
}

/* ---------- drawing ---------- */

static void colors_init(void)
{
    C_BG = nk_rgb(22, 24, 28);
    C_PANEL = nk_rgb(30, 33, 39);
    C_NODE = nk_rgb(43, 47, 56);
    C_NODE_HOVER = nk_rgb(54, 59, 70);
    C_NODE_SEL = nk_rgb(60, 66, 78);
    C_BORDER = nk_rgb(66, 72, 84);
    C_TEXT = nk_rgb(218, 222, 230);
    C_DIM = nk_rgb(138, 145, 158);
    C_ACCENT = nk_rgb(238, 184, 80);
    C_INPUT = nk_rgb(112, 174, 240);
    C_OUTPUT = nk_rgb(126, 208, 148);
    C_ERROR = nk_rgb(235, 112, 112);
    C_BTN = nk_rgb(45, 72, 96);
    C_BTN_HOVER = nk_rgb(56, 88, 116);
    C_BTN_DOWN = nk_rgb(64, 100, 130);
}

static void style_apply(struct nk_context *ctx)
{
    struct nk_color table[NK_COLOR_COUNT];

    table[NK_COLOR_TEXT] = C_TEXT;
    table[NK_COLOR_WINDOW] = nk_rgba(38, 41, 48, 245);
    table[NK_COLOR_HEADER] = nk_rgba(32, 35, 42, 255);
    table[NK_COLOR_BORDER] = C_BORDER;
    table[NK_COLOR_BUTTON] = C_BTN;
    table[NK_COLOR_BUTTON_HOVER] = C_BTN_HOVER;
    table[NK_COLOR_BUTTON_ACTIVE] = C_BTN_DOWN;
    table[NK_COLOR_TOGGLE] = C_NODE;
    table[NK_COLOR_TOGGLE_HOVER] = C_NODE_HOVER;
    table[NK_COLOR_TOGGLE_CURSOR] = C_ACCENT;
    table[NK_COLOR_SELECT] = C_NODE;
    table[NK_COLOR_SELECT_ACTIVE] = C_BTN_DOWN;
    table[NK_COLOR_SLIDER] = C_NODE;
    table[NK_COLOR_SLIDER_CURSOR] = C_ACCENT;
    table[NK_COLOR_SLIDER_CURSOR_HOVER] = nk_rgb(246, 198, 98);
    table[NK_COLOR_SLIDER_CURSOR_ACTIVE] = nk_rgb(255, 210, 110);
    table[NK_COLOR_PROPERTY] = C_NODE;
    table[NK_COLOR_EDIT] = C_NODE;
    table[NK_COLOR_EDIT_CURSOR] = C_TEXT;
    table[NK_COLOR_COMBO] = C_NODE;
    table[NK_COLOR_CHART] = C_NODE;
    table[NK_COLOR_CHART_COLOR] = C_ACCENT;
    table[NK_COLOR_CHART_COLOR_HIGHLIGHT] = C_ERROR;
    table[NK_COLOR_SCROLLBAR] = C_PANEL;
    table[NK_COLOR_SCROLLBAR_CURSOR] = C_BTN;
    table[NK_COLOR_SCROLLBAR_CURSOR_HOVER] = C_BTN_HOVER;
    table[NK_COLOR_SCROLLBAR_CURSOR_ACTIVE] = C_BTN_DOWN;
    table[NK_COLOR_TAB_HEADER] = C_PANEL;
    nk_style_from_table(ctx, table);
    ctx->style.slider.cursor_size = nk_vec2(14.0f, 14.0f);
}

static float text_w(struct nk_context *ctx, const char *s)
{
    if (!s || !*s)
        return 0;
    return ctx->style.font->width(ctx->style.font->userdata,
                                  ctx->style.font->height, s,
                                  (int)strlen(s));
}

static void text_at(struct nk_context *ctx, struct nk_command_buffer *c,
                    struct nk_rect r, const char *s, struct nk_color bg,
                    struct nk_color fg)
{
    if (!s || !*s)
        return;
    r.h = ctx->style.font->height;
    nk_draw_text(c, r, s, (int)strlen(s), ctx->style.font, bg, fg);
}

static void text_center(struct nk_context *ctx, struct nk_command_buffer *c,
                        struct nk_rect r, const char *s, struct nk_color bg,
                        struct nk_color fg)
{
    float tw = text_w(ctx, s);
    float x = r.x + (r.w - tw) * 0.5f;

    if (x < r.x + 2)
        x = r.x + 2;
    text_at(ctx, c, nk_rect(x, r.y + (r.h - ctx->style.font->height) * 0.5f,
                            r.w - (x - r.x), ctx->style.font->height),
            s, bg, fg);
}

static int button(struct nk_context *ctx, struct nk_command_buffer *c,
                  struct nk_rect r, const char *label, int enabled)
{
    int hover;

    if (g_menu != M_NONE || g_block_main)
        enabled = 0;
    hover = enabled && nk_input_is_mouse_hovering_rect(&ctx->input, r);
    int down = hover && ctx->input.mouse.buttons[NK_BUTTON_LEFT].down;
    struct nk_color bg = !enabled ? C_PANEL
                         : down   ? C_BTN_DOWN
                         : hover  ? C_BTN_HOVER
                                  : C_BTN;

    nk_fill_rect(c, r, 3, bg);
    nk_stroke_rect(c, r, 3, 1, C_BORDER);
    if (!enabled) {
        nk_fill_rect(c, r, 3, nk_rgba(0, 0, 0, 70));
    }
    text_center(ctx, c, r, label, bg, enabled ? C_TEXT : C_DIM);
    return enabled && hover &&
           nk_input_mouse_clicked(&ctx->input, NK_BUTTON_LEFT, r);
}

static int node_clicked(struct nk_context *ctx, struct nk_rect r)
{
    if (g_menu != M_NONE || g_block_main)
        return 0;
    return nk_input_is_mouse_hovering_rect(&ctx->input, r) &&
           nk_input_mouse_clicked(&ctx->input, NK_BUTTON_LEFT, r);
}

static void layout_graph(void)
{
    float margin = 16.0f;
    float gap = g_win_w < 1000 ? 60.0f : 90.0f;
    float usable;

    g_col_w = (g_win_w - 2 * margin - 2 * gap) / 3.0f;
    if (g_col_w < 150.0f)
        g_col_w = 150.0f;
    g_col_x[0] = margin;
    g_col_x[1] = margin + g_col_w + gap;
    g_col_x[2] = margin + 2.0f * (g_col_w + gap);
    g_graph_top = HEADER_H + 26.0f;
    usable = g_win_h - g_graph_top - FOOTER_H - 10.0f;
    g_graph_rows = (int)(usable / (NODE_H + NODE_GAP));
    g_route_rows = (int)((usable - 32.0f) / (NODE_H + NODE_GAP));
    if (g_graph_rows < 1)
        g_graph_rows = 1;
    if (g_route_rows < 1)
        g_route_rows = 1;
}

static float node_y(int row)
{
    return g_graph_top + row * (NODE_H + NODE_GAP);
}

static int clamp_off(int off, int count, int rows)
{
    if (count <= rows)
        return 0;
    if (off > count - rows)
        off = count - rows;
    if (off < 0)
        off = 0;
    return off;
}

static void scroll_column(struct nk_context *ctx, int c, int count, float x,
                          float y, float w, float h, int rows)
{
    struct nk_rect r = nk_rect(x, y, w, h);
    float s;

    if (count <= rows)
        return;
    if (!nk_input_is_mouse_hovering_rect(&ctx->input, r))
        return;
    s = ctx->input.mouse.scroll_delta.y;
    if (s != 0)
        g_off[c] -= (int)s;
}

static void scrollbar(struct nk_command_buffer *c, float x, float y,
                      float h, int off, int count, int rows)
{
    float th, ty;

    if (count <= rows)
        return;
    th = h * (float)rows / (float)count;
    if (th < 18)
        th = 18;
    ty = y + (h - th) * (float)off / (float)(count - rows);
    nk_fill_rect(c, nk_rect(x, y, 3, h), 0, C_BORDER);
    nk_fill_rect(c, nk_rect(x, ty, 3, th), 0, C_ACCENT);
}

static struct nk_color route_color(int idx)
{
    static const struct nk_color pal[] = {
        { 238, 184, 80, 255 },  { 112, 174, 240, 255 },
        { 126, 208, 148, 255 }, { 212, 142, 220, 255 },
        { 240, 152, 118, 255 }, { 132, 206, 206, 255 },
    };

    if (idx < (int)(sizeof(pal) / sizeof(pal[0])))
        return pal[idx];
    return pal[idx % (int)(sizeof(pal) / sizeof(pal[0]))];
}

static void draw_frame(struct nk_context *ctx, struct nk_command_buffer *c,
                       float x, const char *title, struct nk_color color)
{
    float y = HEADER_H + 3.0f;
    float h = g_win_h - y - FOOTER_H - 6.0f;

    if (h < 40.0f)
        h = 40.0f;
    nk_fill_rect(c, nk_rect(x, y, g_col_w, h), 5, C_PANEL);
    nk_stroke_rect(c, nk_rect(x, y, g_col_w, h), 5, 1, C_BORDER);
    text_at(ctx, c, nk_rect(x + 10, y + 4, g_col_w - 20, 18), title, C_PANEL,
            color);
}

static void draw_row(struct nk_context *ctx, struct nk_command_buffer *c,
                     struct nk_rect r, const char *text, int mark,
                     struct nk_color accent, int active, int selected,
                     float right_pad)
{
    int hover = nk_input_is_mouse_hovering_rect(&ctx->input, r);
    struct nk_color bg = selected ? C_NODE_SEL : hover ? C_NODE_HOVER : C_PANEL;
    struct nk_color fg = selected ? C_TEXT : active ? C_TEXT : C_DIM;
    float left = mark >= 0 ? 32.0f : 10.0f;
    float th = ctx->style.font->height;
    char marktxt[4];

    if (selected || hover)
        nk_fill_rect(c, r, 3, bg);
    if (active)
        nk_fill_rect(c, nk_rect(r.x, r.y + 3, 2, r.h - 6), 0, accent);
    if (mark >= 0) {
        snprintf(marktxt, sizeof(marktxt), mark ? "[x]" : "[ ]");
        text_at(ctx, c, nk_rect(r.x + 8, r.y + (r.h - th) * 0.5f, 20, th),
                marktxt, bg, mark ? accent : C_DIM);
    }
    text_at(ctx, c, nk_rect(r.x + left, r.y + (r.h - th) * 0.5f,
                            r.w - left - right_pad, th),
            text, bg, fg);
    nk_stroke_line(c, r.x + 8, r.y + r.h - 1, r.x + r.w - 8, r.y + r.h - 1, 1,
                   nk_rgba(48, 52, 60, 255));
}

static void open_link_menu(int dir, int ri, int idx)
{
    UiRoute *rt;

    if (ri < 0 || ri >= ui_db.nroutes)
        return;
    if (dir == 0 && (idx < 0 || idx >= ui_db.nin))
        return;
    if (dir == 1 && (idx < 0 || idx >= ui_db.nout))
        return;
    rt = &ui_db.routes[ri];
    g_menu = M_LINK;
    g_menu_placed = 0;
    g_link_dir = dir;
    g_link_idx = idx;
    g_menu_route = ri;
    g_menu_idx = idx;
    snprintf(g_menu_group, sizeof(g_menu_group), "%s", rt->group);
    for (int i = 0; i < rt->nins; i++) {
        g_menu_gain[i] = rt->gain[i];
        g_menu_dirty[i] = 0;
    }
    if (dir == 1) {
        g_menu_rect = nk_rect(0, 0, 450, (float)(180 + rt->nins * 24));
    } else {
        g_menu_rect = nk_rect(0, 0, 430, 220);
    }
}

static int seg_intersect_t(const UiLink *a, const UiLink *b, float *t)
{
    float rx = a->x1 - a->x0, ry = a->y1 - a->y0;
    float sx = b->x1 - b->x0, sy = b->y1 - b->y0;
    float den = rx * sy - ry * sx;
    float qx, qy, tt, u;

    if (fabsf(den) < 1e-4f)
        return 0;
    qx = b->x0 - a->x0;
    qy = b->y0 - a->y0;
    tt = (qx * sy - qy * sx) / den;
    u = (qx * ry - qy * rx) / den;
    if (tt > 0.001f && tt < 0.999f && u > 0.001f && u < 0.999f) {
        *t = tt;
        return 1;
    }
    return 0;
}

static void place_links(void)
{
    for (int i = 0; i < g_nlinks; i++) {
        UiLink *a = &g_links[i];
        float ts[MAX_LINKS + 2];
        float dx = a->x1 - a->x0, dy = a->y1 - a->y0;
        float len = sqrtf(dx * dx + dy * dy);
        int n = 0, m, k;

        ts[n++] = 0.0f;
        for (int j = 0; j < g_nlinks; j++) {
            float t;

            if (j == i || !seg_intersect_t(a, &g_links[j], &t))
                continue;
            if (n < (int)(sizeof(ts) / sizeof(ts[0])) - 1)
                ts[n++] = t;
        }
        ts[n++] = 1.0f;

        /* insertion sort + dedupe */
        for (int x = 1; x < n; x++) {
            float key = ts[x];
            int y = x - 1;

            while (y >= 0 && ts[y] > key) {
                ts[y + 1] = ts[y];
                y--;
            }
            ts[y + 1] = key;
        }
        m = 0;
        for (int x = 0; x < n; x++)
            if (m == 0 || ts[x] - ts[m - 1] > 1e-4f)
                ts[m++] = ts[x];
        if (m < 2) {
            ts[0] = 0.0f;
            ts[1] = 1.0f;
            m = 2;
        }

        /* Output links: nearest free piece to the output side.
         * Input links: just the longest free piece. */
        {
            int pick;
            float tm;
            float best = -1.0f;
            int best_k = 0;

            for (k = 0; k < m - 1; k++) {
                float l = (ts[k + 1] - ts[k]) * len;

                if (l > best) {
                    best = l;
                    best_k = k;
                }
            }
            pick = (a->dir == 1) ? m - 2 : best_k;
            tm = (ts[pick] + ts[pick + 1]) * 0.5f;
            a->cx = a->x0 + dx * tm;
            a->cy = a->y0 + dy * tm;
        }
    }
}

static float dist_seg2(float mx, float my, const UiLink *a)
{
    float dx = a->x1 - a->x0, dy = a->y1 - a->y0;
    float len2 = dx * dx + dy * dy;
    float t, px, py;

    if (len2 < 1e-4f)
        return (mx - a->x0) * (mx - a->x0) + (my - a->y0) * (my - a->y0);
    t = ((mx - a->x0) * dx + (my - a->y0) * dy) / len2;
    if (t < 0.0f)
        t = 0.0f;
    if (t > 1.0f)
        t = 1.0f;
    px = a->x0 + dx * t;
    py = a->y0 + dy * t;
    return (mx - px) * (mx - px) + (my - py) * (my - py);
}

static void consider_link(struct nk_context *ctx, int i)
{
    float d;

    if (g_menu != M_NONE)
        return;
    d = dist_seg2(ctx->input.mouse.pos.x, ctx->input.mouse.pos.y, &g_links[i]);
    if (d > g_hover_dist)
        return;
    g_hover_valid = 1;
    g_hover_dist = d;
    g_hover_link = i;
}

static void draw_hover_link(struct nk_context *ctx, struct nk_command_buffer *c)
{
    UiLink *a;
    struct nk_rect hit;

    if (!g_hover_valid || g_hover_dist > 64.0f)
        return;
    a = &g_links[g_hover_link];
    hit = nk_rect(a->cx - 13, a->cy - 13, 26, 26);
    nk_fill_circle(c, nk_rect(a->cx - 7, a->cy - 7, 14, 14), C_BG);
    nk_fill_circle(c, nk_rect(a->cx - 5, a->cy - 5, 10, 10), a->col);
    if (nk_input_mouse_clicked(&ctx->input, NK_BUTTON_LEFT, hit))
        open_link_menu(a->dir, a->ri, a->idx);
}

static void draw_header(struct nk_context *ctx, struct nk_command_buffer *c)
{
    struct nk_rect r;
    int bx = g_win_w - 12;

    nk_fill_rect(c, nk_rect(0, 0, g_win_w, HEADER_H), 0, C_PANEL);
    nk_stroke_line(c, 0, HEADER_H - 1, g_win_w, HEADER_H - 1, 1, C_BORDER);
    text_at(ctx, c, nk_rect(14, 11, 150, 22), "audioroute for alsa", C_PANEL,
            C_ACCENT);

    r = nk_rect(170, 8, 104, 28);
    if (button(ctx, c, r, "Routes", 1)) {
        g_tab = TAB_ROUTES;
        g_msg[0] = '\0';
    }
    if (g_tab == TAB_ROUTES)
        nk_stroke_rect(c, nk_rect(r.x, r.y + r.h - 2, r.w, 2), 0, 2, C_ACCENT);
    r.x += r.w + 6;
    if (button(ctx, c, r, "Bluetooth", 1)) {
        g_tab = TAB_BT;
        g_msg[0] = '\0';
    }
    if (g_tab == TAB_BT)
        nk_stroke_rect(c, nk_rect(r.x, r.y + r.h - 2, r.w, 2), 0, 2, C_ACCENT);

    /* right-side buttons, from right to left */
    bx -= 68;
    if (button(ctx, c, nk_rect(bx, 8, 56, 28), "Exit", 1))
        g_quit = 1;
    bx -= 82;
    if (button(ctx, c, nk_rect(bx, 8, 76, 28), "Save", 1)) {
        raw_cmd("save");
        set_msg(0, "config saved");
    }
    bx -= 82;
    if (button(ctx, c, nk_rect(bx, 8, 76, 28), "Refresh", 1)) {
        refresh_model(1);
        set_msg(0, "devices refreshed");
    }
}

static void draw_footer(struct nk_context *ctx, struct nk_command_buffer *c)
{
    struct nk_rect r = nk_rect(0, g_win_h - FOOTER_H, g_win_w, FOOTER_H);
    const char *hint;

    nk_fill_rect(c, r, 0, C_PANEL);
    nk_stroke_line(c, 0, r.y, g_win_w, r.y, 1, C_BORDER);
    if (g_msg[0])
        text_at(ctx, c, nk_rect(12, r.y + 4, g_win_w - 190, 16), g_msg,
                C_PANEL, g_msg_err ? C_ERROR : C_OUTPUT);
    else {
        if (g_tab == TAB_ROUTES)
            hint = "Click: node/circle - menu; [~] - settings; [+] - new; wheel - scroll.";
        else
            hint = "Device; scan/pair/connect run in background.";
        text_at(ctx, c, nk_rect(12, r.y + 4, g_win_w - 190, 16), hint,
                C_PANEL, C_DIM);
    }
    {
        char stat[128];
        snprintf(stat, sizeof(stat), "daemon %s  %d ms",
                 !g_health ? "off" : g_health_err ? "err" : "ok",
                 ui_db.latency);
        text_at(ctx, c, nk_rect(g_win_w - text_w(ctx, stat) - 12, r.y + 4,
                                text_w(ctx, stat) + 2, 16),
                stat, C_PANEL, g_health_err ? C_ERROR : C_DIM);
    }
}

static void dashed_line(struct nk_command_buffer *c, float x0, float y0,
                        float x1, float y1, struct nk_color col)
{
    float dx = x1 - x0, dy = y1 - y0;
    float len = sqrtf(dx * dx + dy * dy);

    if (len < 1.0f)
        return;
    for (float d = 0.0f; d < len; d += 9.0f) {
        float t0 = d / len;
        float t1 = (d + 5.0f) / len;

        if (t1 > 1.0f)
            t1 = 1.0f;
        nk_stroke_line(c, x0 + dx * t0, y0 + dy * t0, x0 + dx * t1,
                       y0 + dy * t1, 1.0f, col);
    }
}

static void draw_routes_tab(struct nk_context *ctx,
                            struct nk_command_buffer *c)
{
    int i, j, row;
    char label[512], compact[256];
    struct nk_rect r;

    build_orders();
    layout_graph();
    if (g_menu == M_NONE) {
        scroll_column(ctx, 0, g_nord_in, g_col_x[0], g_graph_top, g_col_w,
                      g_graph_rows * (NODE_H + NODE_GAP), g_graph_rows);
        scroll_column(ctx, 1, ui_db.nroutes, g_col_x[1], g_graph_top, g_col_w,
                      g_route_rows * (NODE_H + NODE_GAP), g_route_rows);
        scroll_column(ctx, 2, g_nord_out, g_col_x[2], g_graph_top, g_col_w,
                      g_graph_rows * (NODE_H + NODE_GAP), g_graph_rows);
    }
    g_off[0] = clamp_off(g_off[0], g_nord_in, g_graph_rows);
    g_off[1] = clamp_off(g_off[1], ui_db.nroutes, g_route_rows);
    g_off[2] = clamp_off(g_off[2], g_nord_out, g_graph_rows);

    draw_frame(ctx, c, g_col_x[0], "INPUTS", C_INPUT);
    draw_frame(ctx, c, g_col_x[1], "ROUTES", C_ACCENT);
    draw_frame(ctx, c, g_col_x[2], "OUTPUTS", C_OUTPUT);

    /* edges; circles are placed in the middle of the freest piece */
    g_nlinks = 0;
    for (i = 0; i < ui_db.nroutes; i++) {
        UiRoute *rt = &ui_db.routes[i];
        struct nk_color col = route_color(i);
        float ry, y0, y1;

        if (i < g_off[1] || i >= g_off[1] + g_route_rows)
            continue;
        ry = node_y(i - g_off[1]) + NODE_H * 0.5f;
        for (j = 0; j < rt->nins; j++) {
            int in = rt->ins[j];
            int r0 = (in >= 0 && in < ui_db.nin) ? g_row_in[in] : -1;

            if (r0 < g_off[0] || r0 >= g_off[0] + g_graph_rows)
                continue;
            y0 = node_y(r0 - g_off[0]) + NODE_H * 0.5f;
            if (g_nlinks < MAX_LINKS) {
                UiLink *l = &g_links[g_nlinks++];

                l->x0 = g_col_x[0] + g_col_w;
                l->y0 = y0;
                l->x1 = g_col_x[1];
                l->y1 = ry;
                l->col = col;
                l->dir = 0;
                l->ri = i;
                l->idx = in;
            }
        }
        for (j = 0; j < rt->nouts; j++) {
            int out = rt->outs[j];
            int r2 = (out >= 0 && out < ui_db.nout) ? g_row_out[out] : -1;

            if (r2 < g_off[2] || r2 >= g_off[2] + g_graph_rows)
                continue;
            y1 = node_y(r2 - g_off[2]) + NODE_H * 0.5f;
            if (g_nlinks < MAX_LINKS) {
                UiLink *l = &g_links[g_nlinks++];

                l->x0 = g_col_x[1] + g_col_w;
                l->y0 = ry;
                l->x1 = g_col_x[2];
                l->y1 = y1;
                l->col = col;
                l->dir = 1;
                l->ri = i;
                l->idx = out;
            }
        }
    }

    /* pending picks for an empty route: show them as dashed previews */
    if (g_route >= 0 && g_route < ui_db.nroutes &&
        route_empty(&ui_db.routes[g_route]) &&
        strcmp(g_pending_group, ui_db.routes[g_route].group) == 0) {
        int rrow = g_route - g_off[1];

        if (rrow >= 0 && rrow < g_route_rows) {
            float ry = node_y(rrow) + NODE_H * 0.5f;

            for (i = 0; i < g_pending_nin; i++) {
                int in = g_pending_in[i];
                int r0 = (in >= 0 && in < ui_db.nin) ? g_row_in[in] : -1;

                if (r0 < g_off[0] || r0 >= g_off[0] + g_graph_rows)
                    continue;
                dashed_line(c, g_col_x[0] + g_col_w,
                            node_y(r0 - g_off[0]) + NODE_H * 0.5f,
                            g_col_x[1], ry, C_DIM);
            }
            for (i = 0; i < g_pending_nout; i++) {
                int out = g_pending_out[i];
                int r2 = (out >= 0 && out < ui_db.nout) ? g_row_out[out] : -1;

                if (r2 < g_off[2] || r2 >= g_off[2] + g_graph_rows)
                    continue;
                dashed_line(c, g_col_x[1] + g_col_w, ry, g_col_x[2],
                            node_y(r2 - g_off[2]) + NODE_H * 0.5f, C_DIM);
            }
        }
    }

    place_links();
    g_hover_valid = 0;
    g_hover_dist = 64.0f;
    for (i = 0; i < g_nlinks; i++)
        consider_link(ctx, i);
    for (i = 0; i < g_nlinks; i++)
        nk_stroke_line(c, g_links[i].x0, g_links[i].y0, g_links[i].x1,
                       g_links[i].y1, 2.0f, g_links[i].col);
    draw_hover_link(ctx, c);

    /* inputs */
    for (row = g_off[0]; row < g_nord_in && row < g_off[0] + g_graph_rows;
         row++) {
        int idx = g_ord_in[row];
        int mark = g_route < ui_db.nroutes &&
                   ui_route_has_in(&ui_db.routes[g_route], idx);

        if (!mark && g_route < ui_db.nroutes &&
            route_empty(&ui_db.routes[g_route]) &&
            strcmp(g_pending_group, ui_db.routes[g_route].group) == 0)
            mark = pending_has_in(idx);
        if (idx == 0)
            snprintf(label, sizeof(label), "[DO] apps");
        else
            snprintf(label, sizeof(label), "i%d  %s", idx,
                     ui_compact_desc(ui_db.in[idx].label, compact,
                                     sizeof(compact)));
        r = nk_rect(g_col_x[0], node_y(row - g_off[0]), g_col_w, NODE_H);
        draw_row(ctx, c, r, label, mark, C_INPUT, in_active(idx), 0, 6);
        if (node_clicked(ctx, r)) {
            g_menu = M_IN;
            g_menu_placed = 0;
            g_menu_route = g_route;
            g_menu_idx = idx;
            snprintf(g_menu_group, sizeof(g_menu_group), "%s",
                     g_route < ui_db.nroutes ? ui_db.routes[g_route].group
                                             : "");
            g_menu_rect = nk_rect(0, 0, 400, 240);
            g_menu_dirty[0] = 0;
            if (g_menu_route < ui_db.nroutes) {
                int pos = route_in_pos(&ui_db.routes[g_menu_route], idx);
                g_menu_gain[0] =
                    pos >= 0 ? ui_db.routes[g_menu_route].gain[pos] : 0.0f;
            }
        }
    }
    scrollbar(c, g_col_x[0] + g_col_w - 6, g_graph_top,
              g_graph_rows * (NODE_H + NODE_GAP) - NODE_GAP, g_off[0],
              g_nord_in, g_graph_rows);

    /* routes */
    for (row = g_off[1]; row < ui_db.nroutes && row < g_off[1] + g_route_rows;
         row++) {
        UiRoute *rt = &ui_db.routes[row];

        {
            int ni = rt->nins, no = rt->nouts;

            if (row == g_route && route_empty(rt) &&
                strcmp(g_pending_group, rt->group) == 0) {
                ni += g_pending_nin;
                no += g_pending_nout;
            }
            if (rt->is_do)
                snprintf(label, sizeof(label), "R%d [DO]  %d -> %d", rt->id,
                         ni, no);
            else if (rt->is_di)
                snprintf(label, sizeof(label), "R%d [DI]  %d -> %d", rt->id,
                         ni, no);
            else
                snprintf(label, sizeof(label), "%s  %d -> %d", rt->group, ni,
                         no);
        }
        r = nk_rect(g_col_x[1], node_y(row - g_off[1]), g_col_w, NODE_H);
        {
            int extra = !rt->is_do && !rt->is_di;
            struct nk_rect set, del;

            if (extra) {
                set = nk_rect(r.x + r.w - 64, r.y + 3, 24, 20);
                del = nk_rect(r.x + r.w - 38, r.y + 3, 28, 20);
            } else {
                set = nk_rect(r.x + r.w - 33, r.y + 3, 24, 20);
                del = nk_rect(0, 0, 0, 0);
            }
            draw_row(ctx, c, r, label, -1, C_ACCENT, 1, row == g_route,
                     extra ? 72 : 40);

            nk_fill_rect(c, set, 3, C_BTN);
            nk_stroke_rect(c, set, 3, 1, C_BORDER);
            text_center(ctx, c, set, "~", C_BTN, C_ACCENT);
            if (extra) {
                nk_fill_rect(c, del, 3, C_BTN);
                nk_stroke_rect(c, del, 3, 1, C_ERROR);
                text_center(ctx, c, del, "del", C_BTN, C_ERROR);
            }

            if (extra && node_clicked(ctx, del)) {
                delete_route(row);
                break;
            } else if (node_clicked(ctx, set)) {
                open_route_menu(row);
            } else if (node_clicked(ctx, r)) {
                if (g_route != row)
                    pending_clear();
                g_route = row;
                set_msg(0, "active route: %s", rt->group);
            }
        }
    }
    scrollbar(c, g_col_x[1] + g_col_w - 6, g_graph_top,
              g_route_rows * (NODE_H + NODE_GAP) - NODE_GAP, g_off[1],
              ui_db.nroutes, g_route_rows);
    {
        struct nk_rect nb = nk_rect(g_col_x[1] + g_col_w - 33,
                                    g_win_h - FOOTER_H - 34, 24, 22);

        if (button(ctx, c, nb, "+", 1))
            create_route();
    }

    /* outputs */
    for (row = g_off[2]; row < g_nord_out && row < g_off[2] + g_graph_rows;
         row++) {
        int idx = g_ord_out[row];
        int mark = g_route < ui_db.nroutes &&
                   ui_route_has_out(&ui_db.routes[g_route], idx);

        if (!mark && g_route < ui_db.nroutes &&
            route_empty(&ui_db.routes[g_route]) &&
            strcmp(g_pending_group, ui_db.routes[g_route].group) == 0)
            mark = pending_has_out(idx);
        if (idx == 0)
            snprintf(label, sizeof(label), "[DI] apps");
        else if (idx == 1)
            snprintf(label, sizeof(label), "[MON] monitor (cava)");
        else
            snprintf(label, sizeof(label), "o%d  %s", idx - 1,
                     ui_compact_desc(ui_db.out[idx].label, compact,
                                     sizeof(compact)));
        r = nk_rect(g_col_x[2], node_y(row - g_off[2]), g_col_w, NODE_H);
        draw_row(ctx, c, r, label, mark, C_OUTPUT, out_active(idx), 0, 6);
        if (node_clicked(ctx, r)) {
            int di = ui_find_route_group("DI");

            if (idx == 0 && di >= 0) {
                /* DI is the application microphone bus: clicking it is the
                 * natural way to attach a microphone, not an output action. */
                if (g_route != di)
                    pending_clear();
                g_route = di;
                g_menu = M_ADD;
                g_menu_route = di;
                g_menu_idx = -1;
                snprintf(g_menu_group, sizeof(g_menu_group), "%s", "DI");
                g_menu_rect = nk_rect(0, 0, 420, 220);
            } else {
                g_menu = M_OUT;
                g_menu_route = g_route;
                g_menu_idx = idx;
                snprintf(g_menu_group, sizeof(g_menu_group), "%s",
                         g_route < ui_db.nroutes
                             ? ui_db.routes[g_route].group
                             : "");
                g_menu_rect = nk_rect(0, 0, 420, 210);
            }
            g_menu_placed = 0;
        }
    }
    scrollbar(c, g_col_x[2] + g_col_w - 6, g_graph_top,
              g_graph_rows * (NODE_H + NODE_GAP) - NODE_GAP, g_off[2],
              g_nord_out, g_graph_rows);

    if (ui_db.nroutes == 0)
        text_at(ctx, c, nk_rect(g_col_x[1] + 10, node_y(0), g_col_w - 20, 20),
                "no data from daemon", C_PANEL, C_ERROR);
}

static void draw_bt_tab(struct nk_context *ctx, struct nk_command_buffer *c)
{
    float left = 24.0f, top = HEADER_H + 24.0f;
    float lw = g_win_w * 0.48f, rw = g_win_w - lw - 72.0f;
    float y = top;
    float list_h = g_win_h - top - FOOTER_H - 8;
    int rows = (int)(list_h / (NODE_H + 4.0f));
    char buf[512];
    BtRow *b;
    struct nk_rect r;

    text_at(ctx, c, nk_rect(left, HEADER_H + 5, lw, 18), "BLUETOOTH",
            C_BG, C_ACCENT);
    nk_fill_rect(c, nk_rect(left - 8, top - 4, lw + 16, list_h + 8), 5,
                 C_PANEL);
    nk_stroke_rect(c, nk_rect(left - 8, top - 4, lw + 16, list_h + 8), 5, 1,
                   C_BORDER);
    if (rows < 1)
        rows = 1;
    if (g_menu == M_NONE &&
        nk_input_is_mouse_hovering_rect(&ctx->input,
                                        nk_rect(left, top, lw, list_h))) {
        float s = ctx->input.mouse.scroll_delta.y;
        if (s != 0)
            g_bt_off -= (int)s;
    }
    if (g_bt_off > g_nbt - rows)
        g_bt_off = g_nbt - rows;
    if (g_bt_off < 0)
        g_bt_off = 0;
    if (g_bt_sel < g_bt_off)
        g_bt_off = g_bt_sel;
    if (g_bt_sel >= g_bt_off + rows)
        g_bt_off = g_bt_sel - rows + 1;
    if (g_nbt == 0) {
        text_at(ctx, c, nk_rect(left, y, lw, 20),
                "no Bluetooth devices (press Scan)", C_BG, C_DIM);
    }
    for (int i = g_bt_off; i < g_nbt && i < g_bt_off + rows; i++) {
        int row_y = (int)(y + (i - g_bt_off) * (NODE_H + 4.0f));
        b = &g_bt[i];
        snprintf(buf, sizeof(buf), "%s  %s%s", b->connected ? "*" : " ",
                 b->name, b->connected ? "" : "  (not connected)");
        r = nk_rect(left, (float)row_y, lw, NODE_H);
        draw_row(ctx, c, r, buf, -1, C_ACCENT, b->connected,
                 i == g_bt_sel, 6);
        if (node_clicked(ctx, r))
            g_bt_sel = i;
    }
    scrollbar(c, left + lw + 2, top, list_h, g_bt_off, g_nbt, rows);

    r = nk_rect(left + lw + 24.0f, top, rw, 30);
    if (button(ctx, c, r, "Scan (8 s)", g_bt_pid < 0))
        bt_run("scan", "8");
    r.y += 38;
    if (button(ctx, c, r, "Pair", g_bt_pid < 0 && g_nbt > 0))
        bt_run("pair", g_bt[g_bt_sel].mac);
    r.y += 38;
    if (button(ctx, c, r, "Connect", g_bt_pid < 0 && g_nbt > 0))
        bt_run("connect", g_bt[g_bt_sel].mac);
    r.y += 38;
    if (button(ctx, c, r, "Disconnect",
               g_bt_pid < 0 && g_nbt > 0 && g_bt[g_bt_sel].connected))
        bt_run("disconnect", g_bt[g_bt_sel].mac);

    r.y += 52;
    if (g_bt_pid > 0) {
        snprintf(buf, sizeof(buf), "running: %s", g_bt_job);
        text_at(ctx, c, nk_rect(r.x, r.y, r.w, 18), buf, C_BG, C_ACCENT);
    } else if (g_nbt > 0) {
        b = &g_bt[g_bt_sel];
        snprintf(buf, sizeof(buf), "%s", b->name);
        text_at(ctx, c, nk_rect(r.x, r.y, r.w, 18), buf, C_BG, C_TEXT);
        snprintf(buf, sizeof(buf), "%s   %s", b->mac,
                 b->connected ? "connected" : "not connected");
        text_at(ctx, c, nk_rect(r.x, r.y + 22, r.w, 18), buf, C_BG,
                b->connected ? C_OUTPUT : C_DIM);
    }
}

/* ---------- menus ---------- */

static const char *menu_in_label(int i, char *buf, size_t cap)
{
    char compact[256];

    if (i == 0)
        snprintf(buf, cap, "[DO] apps");
    else
        snprintf(buf, cap, "i%d  %s", i,
                 ui_compact_desc(ui_db.in[i].label, compact,
                                 sizeof(compact)));
    return buf;
}

static const char *menu_out_label(int i, char *buf, size_t cap)
{
    char compact[256];

    if (i == 0)
        snprintf(buf, cap, "[DI] apps");
    else if (i == 1)
        snprintf(buf, cap, "[MON] monitor (cava)");
    else
        snprintf(buf, cap, "o%d  %s", i - 1,
                 ui_compact_desc(ui_db.out[i].label, compact,
                                 sizeof(compact)));
    return buf;
}

static void menu_place(struct nk_context *ctx)
{
    float mx = ctx->input.mouse.pos.x + 14.0f;
    float my = ctx->input.mouse.pos.y + 14.0f;

    if (g_menu_rect.w > g_win_w - 16)
        g_menu_rect.w = g_win_w - 16;
    if (g_menu_rect.h > g_win_h - 16)
        g_menu_rect.h = g_win_h - 16;
    if (mx + g_menu_rect.w > g_win_w - 8)
        mx = ctx->input.mouse.pos.x - g_menu_rect.w - 14.0f;
    if (my + g_menu_rect.h > g_win_h - 8)
        my = ctx->input.mouse.pos.y - g_menu_rect.h - 14.0f;
    if (mx < 8)
        mx = 8;
    if (my < 8)
        my = 8;
    g_menu_rect.x = mx;
    g_menu_rect.y = my;
}

static float combo_h(void)
{
    float h = g_win_h - 120.0f;

    if (h < 120.0f)
        h = 120.0f;
    if (h > 340.0f)
        h = 340.0f;
    return h;
}

static void close_menu(void)
{
    g_menu = M_NONE;
    g_menu_placed = 0;
    g_block_main = 1;
    g_menu_group[0] = '\0';
}

static void draw_menu(struct nk_context *ctx)
{
    char title[256], buf[512], compact[256];
    char item[512];
    UiRoute *rt;
    int ri = g_menu_route;

    if (g_menu == M_NONE)
        return;
    if (!g_menu_placed) {
        if (g_menu_rect.w == 0)
            g_menu_rect.w = 420;
        if (g_menu_rect.h == 0)
            g_menu_rect.h = 220;
        menu_place(ctx);
        g_menu_placed = 1;
    }

    if (nk_begin_titled(ctx, "audioroute-menu", "audioroute for alsa", g_menu_rect,
                        NK_WINDOW_BORDER | NK_WINDOW_TITLE |
                            NK_WINDOW_NO_SCROLLBAR)) {
        nk_layout_row_dynamic(ctx, 22, 1);

        if (g_menu == M_IN) {
            if (g_menu_idx < 0 || g_menu_idx >= ui_db.nin) {
                close_menu();
            } else {
                int member = ri >= 0 && ri < ui_db.nroutes &&
                             ui_route_has_in(&ui_db.routes[ri], g_menu_idx);
                int bufms = source_buffer(ui_db.in[g_menu_idx].pcm);

                nk_label(ctx, menu_in_label(g_menu_idx, item, sizeof(item)),
                         NK_TEXT_LEFT);
                nk_label(ctx, ui_db.in[g_menu_idx].pcm, NK_TEXT_LEFT);
                if (ri >= 0 && ri < ui_db.nroutes)
                    snprintf(buf, sizeof(buf), "route %s",
                             ui_db.routes[ri].group);
                else
                    snprintf(buf, sizeof(buf), "no route selected");
                nk_label(ctx, buf, NK_TEXT_LEFT);

                if (member) {
                    snprintf(buf, sizeof(buf), "Remove from %s",
                             ui_db.routes[ri].group);
                    if (nk_button_label(ctx, buf)) {
                        toggle_input(ri, g_menu_idx);
                        close_menu();
                    }
                    if (nk_button_label(ctx,
                                        g_menu_gain[0] <= -59.5f ? "Unmute"
                                                                 : "Mute")) {
                        float v = g_menu_gain[0] <= -59.5f ? 0.0f : -60.0f;
                        g_menu_gain[0] = v;
                        set_input_gain(ri, g_menu_idx, v);
                    }
                    snprintf(buf, sizeof(buf), "Volume: %+.1f dB",
                             g_menu_gain[0]);
                    nk_label(ctx, buf, NK_TEXT_LEFT);
                    if (nk_slider_float(ctx, -60.0f, &g_menu_gain[0], 12.0f,
                                        1.0f))
                        g_menu_dirty[0] = 1;
                    if (g_menu_dirty[0] &&
                        nk_input_is_mouse_released(&ctx->input,
                                                   NK_BUTTON_LEFT)) {
                        set_input_gain(ri, g_menu_idx, g_menu_gain[0]);
                        g_menu_dirty[0] = 0;
                    }
                } else {
                    snprintf(buf, sizeof(buf), "Add to %s",
                             ui_db.routes[ri].group);
                    if (nk_button_label(ctx, buf)) {
                        toggle_input(ri, g_menu_idx);
                        close_menu();
                    }
                }
                if (bufms >= 0)
                    snprintf(buf, sizeof(buf), "Source buffer: %d ms", bufms);
                else
                    snprintf(buf, sizeof(buf), "Source buffer: -");
                nk_label(ctx, buf, NK_TEXT_LEFT);
                if (nk_button_label(ctx, "Close"))
                    close_menu();
            }
        } else if (g_menu == M_OUT) {
            if (g_menu_idx < 0 || g_menu_idx >= ui_db.nout) {
                close_menu();
            } else {
                int member = ri >= 0 && ri < ui_db.nroutes &&
                             ui_route_has_out(&ui_db.routes[ri], g_menu_idx);
                int bufms = sink_buffer(ui_db.out[g_menu_idx].name);

                nk_label(ctx, menu_out_label(g_menu_idx, item, sizeof(item)),
                         NK_TEXT_LEFT);
                nk_label(ctx, ui_db.out[g_menu_idx].pcm[0]
                                  ? ui_db.out[g_menu_idx].pcm
                                  : ui_db.out[g_menu_idx].name,
                         NK_TEXT_LEFT);
                if (ri >= 0 && ri < ui_db.nroutes)
                    snprintf(buf, sizeof(buf), "route %s",
                             ui_db.routes[ri].group);
                else
                    snprintf(buf, sizeof(buf), "no route selected");
                nk_label(ctx, buf, NK_TEXT_LEFT);
                if (member) {
                    snprintf(buf, sizeof(buf), "Remove from %s",
                             ui_db.routes[ri].group);
                    if (nk_button_label(ctx, buf)) {
                        toggle_output(ri, g_menu_idx);
                        close_menu();
                    }
                } else {
                    snprintf(buf, sizeof(buf), "Add to %s",
                             ui_db.routes[ri].group);
                    if (nk_button_label(ctx, buf)) {
                        toggle_output(ri, g_menu_idx);
                        close_menu();
                    }
                }
                if (bufms >= 0)
                    snprintf(buf, sizeof(buf), "Sink buffer: %d ms", bufms);
                else
                    snprintf(buf, sizeof(buf), "Sink buffer: -");
                nk_label(ctx, buf, NK_TEXT_LEFT);
                if (nk_button_label(ctx, "Close"))
                    close_menu();
            }
        } else if (g_menu == M_ROUTE) {
            if (ri < 0 || ri >= ui_db.nroutes) {
                close_menu();
            } else {
                rt = &ui_db.routes[ri];
                snprintf(title, sizeof(title), "Route %s  (%d -> %d)",
                         rt->group, rt->nins, rt->nouts);
                nk_label(ctx, title, NK_TEXT_LEFT);

                if (nk_button_label(ctx, "Add input/output")) {
                    g_menu = M_ADD;
                    g_menu_placed = 0;
                    g_menu_idx = -1;
                    g_menu_rect = nk_rect(0, 0, 420, 220);
                    menu_place(ctx);
                }

                /* shortcut: a route with very many inputs is clipped by the
                 * window height; use the TUI for huge fan-in lists. */
                for (int i = 0; i < rt->nins; i++) {
                    int in = rt->ins[i];

                    nk_layout_row_begin(ctx, NK_DYNAMIC, 24, 3);
                    nk_layout_row_push(ctx, 0.48f);
                    nk_label(ctx, menu_in_label(in, item, sizeof(item)),
                             NK_TEXT_LEFT);
                    nk_layout_row_push(ctx, 0.38f);
                    if (nk_slider_float(ctx, -60.0f, &g_menu_gain[i], 12.0f,
                                        1.0f))
                        g_menu_dirty[i] = 1;
                    nk_layout_row_push(ctx, 0.14f);
                    if (nk_button_label(ctx, "x")) {
                        toggle_input(ri, in);
                        close_menu();
                        break;
                    }
                    nk_layout_row_end(ctx);
                }

                nk_layout_row_dynamic(ctx, 22, 1);
                snprintf(buf, sizeof(buf), "Latency: %d ms", ui_db.latency);
                nk_label(ctx, buf, NK_TEXT_LEFT);
                nk_layout_row_dynamic(ctx, 24, 2);
                if (nk_button_label(ctx, "-5 ms"))
                    bump_latency(-5);
                if (nk_button_label(ctx, "+5 ms"))
                    bump_latency(5);

                nk_layout_row_dynamic(ctx, 24, 1);
                if (nk_input_is_mouse_released(&ctx->input, NK_BUTTON_LEFT))
                    commit_route_gains(ri);
                if (ri >= 0 && ri < ui_db.nroutes)
                    rt = &ui_db.routes[ri];
                if (!rt->is_do && !rt->is_di) {
                    if (nk_button_label(ctx, "Delete route"))
                        delete_route(ri);
                } else {
                    nk_label(ctx, "DO/DI always exist", NK_TEXT_LEFT);
                }
                nk_layout_row_dynamic(ctx, 24, 1);
                if (nk_button_label(ctx, "Close"))
                    close_menu();
            }
        } else if (g_menu == M_LINK) {
            if (ri < 0 || ri >= ui_db.nroutes) {
                close_menu();
            } else {
                rt = &ui_db.routes[ri];
                if (g_link_dir == 0) {
                    int in = g_link_idx;
                    int pos = (in >= 0 && in < ui_db.nin)
                                  ? route_in_pos(rt, in)
                                  : -1;

                    if (pos < 0) {
                        close_menu();
                    } else {
                        snprintf(title, sizeof(title), "i%d  %s  ->  %s", in,
                                 ui_compact_desc(ui_db.in[in].label, compact,
                                                 sizeof(compact)),
                                 rt->group);
                        nk_label(ctx, title, NK_TEXT_LEFT);
                        snprintf(buf, sizeof(buf), "Volume: %+.1f dB",
                                 g_menu_gain[pos]);
                        nk_label(ctx, buf, NK_TEXT_LEFT);
                        if (nk_slider_float(ctx, -60.0f, &g_menu_gain[pos],
                                            12.0f, 1.0f))
                            g_menu_dirty[pos] = 1;
                        if (nk_button_label(
                                ctx, g_menu_gain[pos] <= -59.5f ? "Unmute"
                                                                : "Mute")) {
                            float v = g_menu_gain[pos] <= -59.5f ? 0.0f
                                                                 : -60.0f;

                            g_menu_gain[pos] = v;
                            set_input_gain(ri, in, v);
                            if (ri < ui_db.nroutes)
                                rt = &ui_db.routes[ri];
                        }
                        nk_layout_row_dynamic(ctx, 24, 3);
                        snprintf(buf, sizeof(buf), "Latency: %d ms",
                                 ui_db.latency);
                        nk_label(ctx, buf, NK_TEXT_LEFT);
                        if (nk_button_label(ctx, "-5"))
                            bump_latency(-5);
                        if (nk_button_label(ctx, "+5"))
                            bump_latency(5);
                        if (nk_input_is_mouse_released(&ctx->input,
                                                       NK_BUTTON_LEFT)) {
                            commit_route_gains(ri);
                            if (ri < ui_db.nroutes)
                                rt = &ui_db.routes[ri];
                        }
                        nk_layout_row_dynamic(ctx, 24, 2);
                        if (nk_button_label(ctx, "Break link")) {
                            toggle_input(ri, in);
                            close_menu();
                        }
                        if (nk_button_label(ctx, "Close"))
                            close_menu();
                    }
                } else {
                    int out = g_link_idx;

                    if (out < 0 || out >= ui_db.nout ||
                        !ui_route_has_out(rt, out)) {
                        close_menu();
                    } else {
                        snprintf(title, sizeof(title), "%s  ->  %s", rt->group,
                                 menu_out_label(out, compact,
                                                sizeof(compact)));
                        nk_label(ctx, title, NK_TEXT_LEFT);
                        for (int i = 0; i < rt->nins; i++) {
                            nk_layout_row_dynamic(ctx, 24, 2);
                            nk_label(ctx,
                                     menu_in_label(rt->ins[i], compact,
                                                   sizeof(compact)),
                                     NK_TEXT_LEFT);
                            if (nk_slider_float(ctx, -60.0f,
                                                &g_menu_gain[i], 12.0f, 1.0f))
                                g_menu_dirty[i] = 1;
                        }
                        nk_layout_row_dynamic(ctx, 24, 3);
                        snprintf(buf, sizeof(buf), "Latency: %d ms",
                                 ui_db.latency);
                        nk_label(ctx, buf, NK_TEXT_LEFT);
                        if (nk_button_label(ctx, "-5"))
                            bump_latency(-5);
                        if (nk_button_label(ctx, "+5"))
                            bump_latency(5);
                        if (nk_input_is_mouse_released(&ctx->input,
                                                       NK_BUTTON_LEFT)) {
                            commit_route_gains(ri);
                            if (ri < ui_db.nroutes)
                                rt = &ui_db.routes[ri];
                        }
                        nk_layout_row_dynamic(ctx, 24, 2);
                        if (nk_button_label(ctx, "Break link")) {
                            toggle_output(ri, out);
                            close_menu();
                        }
                        if (nk_button_label(ctx, "Close"))
                            close_menu();
                    }
                }
            }
        } else if (g_menu == M_ADD) {
            if (ri < 0 || ri >= ui_db.nroutes) {
                close_menu();
            } else {
                rt = &ui_db.routes[ri];
                snprintf(title, sizeof(title), "Devices for %s", rt->group);
                nk_label(ctx, title, NK_TEXT_LEFT);

                nk_layout_row_dynamic(ctx, 24, 1);
                if (nk_combo_begin_label(ctx, "Add/remove input",
                                         nk_vec2(360, combo_h()))) {
                    for (int i = 0; i < ui_db.nin; i++) {
                        int mark = ui_route_has_in(rt, i);
                        int in = i;

                        nk_layout_row_dynamic(ctx, 22, 1);
                        snprintf(buf, sizeof(buf), "%s %s",
                                 mark ? "[x]" : "[ ]",
                                 menu_in_label(in, compact, sizeof(compact)));
                        if (nk_combo_item_label(ctx, buf, NK_TEXT_LEFT)) {
                            nk_combo_close(ctx);
                            close_menu();
                            toggle_input(ri, in);
                            break;
                        }
                    }
                    nk_combo_end(ctx);
                }

                nk_layout_row_dynamic(ctx, 24, 1);
                if (nk_combo_begin_label(ctx, "Add/remove output",
                                         nk_vec2(360, combo_h()))) {
                    for (int i = 0; i < ui_db.nout; i++) {
                        int mark = ui_route_has_out(rt, i);
                        int out = i;

                        nk_layout_row_dynamic(ctx, 22, 1);
                        snprintf(buf, sizeof(buf), "%s %s",
                                 mark ? "[x]" : "[ ]",
                                 menu_out_label(out, compact, sizeof(compact)));
                        if (nk_combo_item_label(ctx, buf, NK_TEXT_LEFT)) {
                            nk_combo_close(ctx);
                            close_menu();
                            toggle_output(ri, out);
                            break;
                        }
                    }
                    nk_combo_end(ctx);
                }

                nk_layout_row_dynamic(ctx, 24, 1);
                if (nk_button_label(ctx, "Close"))
                    close_menu();
            }
        }
    }
    nk_end(ctx);
}

/* ---------- font ---------- */

static const char *font_path(char *buf, size_t cap)
{
    static const char *system_fonts[] = {
        "/usr/local/share/audioroute/Roboto-Regular.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/roboto/Roboto-Regular.ttf",
        NULL
    };
    const char *env = getenv("AUDIOROUTE_FONT");
    char self[PATH_MAX];
    ssize_t n;
    char *slash;

    if (env && *env)
        return env;
    snprintf(buf, cap, "%s", "vendor/nuklear/Roboto-Regular.ttf");
    if (access(buf, R_OK) == 0)
        return buf;
    n = readlink("/proc/self/exe", self, sizeof(self) - 1);
    if (n > 0) {
        self[n] = '\0';
        slash = strrchr(self, '/');
        if (slash) {
            snprintf(buf, cap, "%.*s/../vendor/nuklear/Roboto-Regular.ttf",
                     (int)(slash - self), self);
            if (access(buf, R_OK) == 0)
                return buf;
            snprintf(buf, cap, "%.*s/../share/audioroute/Roboto-Regular.ttf",
                     (int)(slash - self), self);
            if (access(buf, R_OK) == 0)
                return buf;
        }
    }
    for (int i = 0; system_fonts[i]; i++) {
        snprintf(buf, cap, "%s", system_fonts[i]);
        if (access(buf, R_OK) == 0)
            return buf;
    }
    snprintf(buf, cap, "%s", "vendor/nuklear/Roboto-Regular.ttf");
    return buf;
}

static int font_load(struct rawfb_context *rawfb)
{
    static const nk_rune ranges[] = {
        0x0020, 0x00FF, 0x0400, 0x052F, 0x2000, 0x206F, 0x2190, 0x21FF, 0
    };
    struct nk_font_config cfg = nk_font_config(15.0f);
    const void *tex;
    int w = 0, h = 0;
    char path[PATH_MAX];

    cfg.range = ranges;
    nk_font_atlas_init_default(&g_atlas);
    nk_font_atlas_begin(&g_atlas);
    g_font = nk_font_atlas_add_from_file(&g_atlas, font_path(path, sizeof(path)),
                                         15.0f, &cfg);
    if (!g_font) {
        nk_font_atlas_clear(&g_atlas);
        return -1;
    }
    tex = nk_font_atlas_bake(&g_atlas, &w, &h, NK_FONT_ATLAS_ALPHA8);
    if (!tex || (size_t)w * h > TEX_SIZE) {
        g_font = NULL;
        nk_font_atlas_clear(&g_atlas);
        return -1;
    }
    rawfb->font_tex.format = NK_FONT_ATLAS_ALPHA8;
    rawfb->font_tex.w = w;
    rawfb->font_tex.h = h;
    rawfb->font_tex.pitch = w;
    memcpy(rawfb->font_tex.pixels, tex, (size_t)w * h);
    nk_font_atlas_end(&g_atlas, nk_handle_ptr(NULL), NULL);
    nk_style_set_font(&rawfb->ctx, &g_font->handle);
    return 0;
}

static long now_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

int main(void)
{
    Display *dpy;
    Window root, win;
    Visual *vis;
    Colormap cmap;
    XSetWindowAttributes swa;
    XWindowAttributes attr;
    int screen;
    void *fb = NULL;
    rawfb_pl pl;
    struct rawfb_context *rawfb;
    long last_refresh;
    int running = 1;

    setlocale(LC_ALL, "");
    colors_init();

    dpy = XOpenDisplay(NULL);
    if (!dpy) {
        fprintf(stderr, "agui: failed to open X11 display (DISPLAY)\n");
        return 1;
    }
    screen = DefaultScreen(dpy);
    root = DefaultRootWindow(dpy);
    vis = DefaultVisual(dpy, screen);
    cmap = XCreateColormap(dpy, root, vis, AllocNone);
    memset(&swa, 0, sizeof(swa));
    swa.colormap = cmap;
    swa.event_mask = ExposureMask | KeyPressMask | KeyReleaseMask |
                     ButtonPressMask | ButtonReleaseMask | PointerMotionMask |
                     EnterWindowMask | LeaveWindowMask | StructureNotifyMask;
    win = XCreateWindow(dpy, root, 0, 0, (unsigned)g_win_w, (unsigned)g_win_h,
                        0, DefaultDepth(dpy, screen), InputOutput, vis,
                        CWEventMask | CWColormap, &swa);
    XStoreName(dpy, win, "audioroute for alsa");
    {
        XClassHint *hint = XAllocClassHint();
        if (hint) {
            hint->res_name = "agui";
            hint->res_class = "Audioroute";
            XSetClassHint(dpy, win, hint);
            XFree(hint);
        }
    }
    XMapWindow(dpy, win);
    XRaiseWindow(dpy, win);
    XGetWindowAttributes(dpy, win, &attr);
    g_win_w = attr.width;
    g_win_h = attr.height;

    if (!nk_xlib_init(dpy, vis, screen, win, (unsigned)g_win_w,
                      (unsigned)g_win_h, &fb, &pl) ||
        !fb) {
        fprintf(stderr, "agui: failed to create X11 framebuffer\n");
        XDestroyWindow(dpy, win);
        XCloseDisplay(dpy);
        return 1;
    }
    g_tex = malloc(TEX_SIZE);
    rawfb = g_tex ? nk_rawfb_init(fb, g_tex, (unsigned)g_win_w,
                                  (unsigned)g_win_h, (unsigned)g_win_w * 4,
                                  pl)
                  : NULL;
    if (!rawfb) {
        fprintf(stderr, "agui: failed to create nuklear context\n");
        free(g_tex);
        nk_xlib_shutdown();
        XCloseDisplay(dpy);
        return 1;
    }
    {
        int font_ok = font_load(rawfb) == 0;

        if (!font_ok)
            fprintf(stderr, "agui: GUI font not found, ASCII fallback\n");
        style_apply(&rawfb->ctx);
        if (g_font)
            nk_style_set_font(&rawfb->ctx, &g_font->handle);
        refresh_model(1);
        if (!font_ok)
            set_msg(1, "GUI font not found: set AUDIOROUTE_FONT");
        last_refresh = now_ms();
    }

    while (running && !g_quit) {
        XEvent evt;
        long now;

        nk_input_begin(&rawfb->ctx);
        while (XCheckWindowEvent(dpy, win, swa.event_mask, &evt)) {
            if (XFilterEvent(&evt, win))
                continue;
            nk_xlib_handle_event(dpy, screen, win, &evt, rawfb);
        }
        nk_input_end(&rawfb->ctx);

        g_win_w = (int)rawfb->fb.w;
        g_win_h = (int)rawfb->fb.h;
        bt_poll();
        now = now_ms();
        if (g_menu == M_NONE && g_bt_pid <= 0 && now - last_refresh > 1000) {
            refresh_model(0);
            last_refresh = now;
        }

        if (g_menu != M_NONE &&
            nk_input_is_mouse_pressed(&rawfb->ctx.input, NK_BUTTON_LEFT) &&
            !nk_input_is_mouse_hovering_rect(&rawfb->ctx.input, g_menu_rect)) {
            close_menu();
            g_block_main = 1;
        }

        if (nk_begin(&rawfb->ctx, "audioroute",
                     nk_rect(0, 0, (float)g_win_w, (float)g_win_h),
                     NK_WINDOW_NO_SCROLLBAR | NK_WINDOW_BACKGROUND)) {
            struct nk_command_buffer *canvas =
                nk_window_get_canvas(&rawfb->ctx);
            draw_header(&rawfb->ctx, canvas);
            if (g_tab == TAB_ROUTES)
                draw_routes_tab(&rawfb->ctx, canvas);
            else
                draw_bt_tab(&rawfb->ctx, canvas);
            draw_footer(&rawfb->ctx, canvas);
        }
        nk_end(&rawfb->ctx);

        if (g_menu != M_NONE)
            draw_menu(&rawfb->ctx);
        if (!rawfb->ctx.input.mouse.buttons[NK_BUTTON_LEFT].down &&
            !rawfb->ctx.input.mouse.buttons[NK_BUTTON_LEFT].clicked)
            g_block_main = 0;

        nk_rawfb_render(rawfb, C_BG, 1);
        nk_xlib_render(win);
        XFlush(dpy);
        {
            struct timespec ts = { 0, 16000000L };
            nanosleep(&ts, NULL);
        }
    }

    if (g_bt_pid > 0) {
        kill(g_bt_pid, SIGTERM);
        waitpid(g_bt_pid, NULL, 0);
    }
    nk_rawfb_shutdown(rawfb);
    nk_font_atlas_clear(&g_atlas);
    free(g_tex);
    nk_xlib_shutdown();
    XUnmapWindow(dpy, win);
    XFreeColormap(dpy, cmap);
    XDestroyWindow(dpy, win);
    XCloseDisplay(dpy);
    return 0;
}
