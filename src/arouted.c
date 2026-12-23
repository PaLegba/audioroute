#include "common.h"
#include "audio.h"

#include <alsa/asoundlib.h>
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define DEFAULT_SOURCE "loopback_tap"

typedef struct Route Route;
typedef struct Source Source;
typedef struct Sink Sink;

struct Route {
    int src;
    int sink;
    int group;
    float gain_db;
    int gain_q16;
    int16_t *buf;
    ArRing ring;
};

struct Source {
    char pcm[AR_MAX_PCM];
    snd_pcm_t *h;
    int routes;
    int16_t *block;
    int block_cap;
    int buffer_ms;
    int64_t retry_at;
    char err[256];
};

struct Sink {
    char name[AR_MAX_NAME];
    char pcm[AR_MAX_PCM];
    snd_pcm_t *h;
    int routes;
    int16_t *mix;
    int mix_cap;
    int buffer_ms;
    int64_t retry_at;
    char err[256];
};

typedef struct {
    Sink sinks[AR_MAX_SINKS];
    int nsinks;
    Source sources[AR_MAX_SOURCES];
    int nsources;
    Route routes[AR_MAX_ROUTES];
    int nroutes;
    char groups[32][32];
    int ngroups;
    int primary;
    int rate;
    int latency_ms;
    int period;
    int ring_cap;
    int16_t *tmp;
    int listen_fd;
    int lock_fd;
    int stop;
    char sock[PATH_MAX];
    char config[PATH_MAX];
} State;

static volatile sig_atomic_t g_signal;

static int64_t now_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void on_signal(int sig)
{
    (void)sig;
    g_signal = 1;
}

static char *default_config_path(char *buf, size_t cap)
{
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");

    if (xdg && *xdg)
        snprintf(buf, cap, "%s/audioroute/router.conf", xdg);
    else if (home && *home)
        snprintf(buf, cap, "%s/.config/audioroute/router.conf", home);
    else
        snprintf(buf, cap, "/etc/audioroute.conf");
    return buf;
}

static char *default_log_path(char *buf, size_t cap)
{
    const char *xdg = getenv("XDG_STATE_HOME");
    const char *home = getenv("HOME");

    if (xdg && *xdg)
        snprintf(buf, cap, "%s/audioroute/arouted.log", xdg);
    else if (home && *home)
        snprintf(buf, cap, "%s/.cache/arouted.log", home);
    else
        snprintf(buf, cap, "/tmp/arouted-%u.log", (unsigned)getuid());
    return buf;
}

static void mkdir_parents(const char *path)
{
    char tmp[PATH_MAX];
    char *p;

    snprintf(tmp, sizeof(tmp), "%s", path);
    p = strrchr(tmp, '/');
    if (!p || p == tmp)
        return;
    *p = '\0';
    for (p = tmp + 1; *p; p++) {
        if (*p != '/')
            continue;
        *p = '\0';
        mkdir(tmp, 0700);
        *p = '/';
    }
    mkdir(tmp, 0700);
}

static void daemonize(const char *logfile)
{
    pid_t pid;
    int fd, devnull;

    pid = fork();
    if (pid < 0)
        exit(1);
    if (pid > 0)
        _exit(0);
    setsid();
    pid = fork();
    if (pid < 0)
        _exit(1);
    if (pid > 0)
        _exit(0);

    mkdir_parents(logfile);
    /* shortcut: append-only log, rotate externally for long runs */
    fd = open(logfile, O_WRONLY | O_CREAT | O_APPEND, 0600);
    devnull = open("/dev/null", O_RDWR);
    if (devnull >= 0) {
        dup2(devnull, STDIN_FILENO);
        if (devnull > 2)
            close(devnull);
    }
    if (fd >= 0) {
        dup2(fd, STDOUT_FILENO);
        dup2(fd, STDERR_FILENO);
        if (fd > 2)
            close(fd);
    }
}

/* ---------------- graph bookkeeping ---------------- */

static int find_sink(State *st, const char *name)
{
    int i;

    for (i = 0; i < st->nsinks; i++)
        if (strcmp(st->sinks[i].name, name) == 0)
            return i;
    return -1;
}

static int find_source(State *st, const char *pcm)
{
    int i;

    for (i = 0; i < st->nsources; i++)
        if (strcmp(st->sources[i].pcm, pcm) == 0)
            return i;
    return -1;
}

static int find_route(State *st, int src, int sink)
{
    int i;

    for (i = 0; i < st->nroutes; i++)
        if (st->routes[i].src == src && st->routes[i].sink == sink)
            return i;
    return -1;
}

static void close_source(Source *s)
{
    if (s->h) {
        snd_pcm_close(s->h);
        s->h = NULL;
    }
    free(s->block);
    s->block = NULL;
    s->block_cap = 0;
}

static void close_sink(Sink *s)
{
    if (s->h) {
        snd_pcm_close(s->h);
        s->h = NULL;
    }
    free(s->mix);
    s->mix = NULL;
    s->mix_cap = 0;
}

static void remove_route(State *st, int idx)
{
    int src, sink;

    if (idx < 0 || idx >= st->nroutes)
        return;
    src = st->routes[idx].src;
    sink = st->routes[idx].sink;
    free(st->routes[idx].buf);
    if (st->sources[src].routes > 0)
        st->sources[src].routes--;
    if (st->sinks[sink].routes > 0)
        st->sinks[sink].routes--;
    memmove(&st->routes[idx], &st->routes[idx + 1],
            (size_t)(st->nroutes - idx - 1) * sizeof(Route));
    st->nroutes--;
}

static void drop_source(State *st, int idx); /* forward */

static void prune_sources(State *st)
{
    int i;

    for (i = st->nsources - 1; i >= 0; i--)
        if (st->sources[i].routes == 0)
            drop_source(st, i);
}

static void drop_source(State *st, int idx)
{
    int i;

    if (idx < 0 || idx >= st->nsources)
        return;
    close_source(&st->sources[idx]);
    for (i = 0; i < st->nroutes; i++) {
        if (st->routes[i].src > idx)
            st->routes[i].src--;
    }
    memmove(&st->sources[idx], &st->sources[idx + 1],
            (size_t)(st->nsources - idx - 1) * sizeof(Source));
    st->nsources--;
}

static void drop_sink(State *st, int idx)
{
    int i;

    if (idx < 0 || idx >= st->nsinks)
        return;
    for (i = st->nroutes - 1; i >= 0; i--) {
        if (st->routes[i].sink == idx)
            remove_route(st, i);
        else if (st->routes[i].sink > idx)
            st->routes[i].sink--;
    }
    close_sink(&st->sinks[idx]);
    if (st->primary == idx)
        st->primary = -1;
    else if (st->primary > idx)
        st->primary--;
    memmove(&st->sinks[idx], &st->sinks[idx + 1],
            (size_t)(st->nsinks - idx - 1) * sizeof(Sink));
    st->nsinks--;
    prune_sources(st);
}

static int find_group(State *st, const char *name)
{
    for (int i = 0; i < st->ngroups; i++)
        if (strcmp(st->groups[i], name) == 0)
            return i;
    return -1;
}

static int add_group(State *st, const char *name)
{
    if (!name || !*name || strlen(name) >= 32 || strpbrk(name, " \t\r\n"))
        return -1;
    if (find_group(st, name) >= 0)
        return -1;
    if (st->ngroups >= 32)
        return -1;
    snprintf(st->groups[st->ngroups], sizeof(st->groups[st->ngroups]), "%s",
             name);
    return st->ngroups++;
}

static int drop_group(State *st, int idx)
{
    if (idx < 0 || idx >= st->ngroups)
        return -1;
    if (strcmp(st->groups[idx], "DO") == 0 ||
        strcmp(st->groups[idx], "DI") == 0)
        return -1;
    for (int i = st->nroutes - 1; i >= 0; i--)
        if (st->routes[i].group == idx)
            remove_route(st, i);
    for (int i = 0; i < st->nroutes; i++)
        if (st->routes[i].group > idx)
            st->routes[i].group--;
    memmove(&st->groups[idx], &st->groups[idx + 1],
            (size_t)(st->ngroups - idx - 1) * sizeof(st->groups[0]));
    st->ngroups--;
    prune_sources(st);
    return 0;
}

static int add_sink(State *st, const char *name, const char *pcm)
{
    int idx;

    if (strlen(name) >= AR_MAX_NAME || strlen(pcm) >= AR_MAX_PCM)
        return -1;
    idx = find_sink(st, name);
    if (idx >= 0) {
        if (strcmp(st->sinks[idx].pcm, pcm) != 0) {
            int i;

            close_sink(&st->sinks[idx]);
            snprintf(st->sinks[idx].pcm, AR_MAX_PCM, "%s", pcm);
            for (i = 0; i < st->nroutes; i++)
                if (st->routes[i].sink == idx)
                    ar_ring_clear(&st->routes[i].ring);
        }
        st->sinks[idx].err[0] = '\0';
        st->sinks[idx].retry_at = 0;
        return idx;
    }
    if (st->nsinks >= AR_MAX_SINKS)
        return -1;
    idx = st->nsinks++;
    memset(&st->sinks[idx], 0, sizeof(Sink));
    snprintf(st->sinks[idx].name, AR_MAX_NAME, "%s", name);
    snprintf(st->sinks[idx].pcm, AR_MAX_PCM, "%s", pcm);
    return idx;
}

static int add_source(State *st, const char *pcm)
{
    int idx;

    if (strlen(pcm) >= AR_MAX_PCM)
        return -1;
    idx = find_source(st, pcm);
    if (idx >= 0)
        return idx;
    if (st->nsources >= AR_MAX_SOURCES)
        return -1;
    idx = st->nsources++;
    memset(&st->sources[idx], 0, sizeof(Source));
    snprintf(st->sources[idx].pcm, AR_MAX_PCM, "%s", pcm);
    return idx;
}

static void alloc_route_ring(State *st, Route *r)
{
    int16_t *buf;

    if (r->buf || st->ring_cap <= 0)
        return;
    buf = calloc((size_t)st->ring_cap * 2, sizeof(int16_t));
    if (!buf)
        return;
    r->buf = buf;
    ar_ring_init(&r->ring, buf, st->ring_cap);
}

static void add_route_idx(State *st, int src, int sink, float gain_db,
                          int group)
{
    Route *r;
    int idx;

    idx = find_route(st, src, sink);
    if (idx >= 0) {
        r = &st->routes[idx];
        r->gain_db = gain_db;
        r->gain_q16 = ar_db_to_q16(gain_db);
        r->group = group;
        return;
    }
    if (st->nroutes >= AR_MAX_ROUTES)
        return;
    idx = st->nroutes++;
    r = &st->routes[idx];
    memset(r, 0, sizeof(*r));
    r->src = src;
    r->sink = sink;
    r->group = group;
    r->gain_db = gain_db;
    r->gain_q16 = ar_db_to_q16(gain_db);
    alloc_route_ring(st, r);
    st->sources[src].routes++;
    st->sinks[sink].routes++;
    st->sources[src].retry_at = 0;
    st->sinks[sink].retry_at = 0;
}

/* ---------------- ALSA engine ---------------- */

static int recover_pcm(snd_pcm_t *h, int err, int capture)
{
    int rc = snd_pcm_recover(h, err, 1);

    if (rc < 0)
        return -1;
    if (capture) {
        rc = snd_pcm_start(h);
        if (rc < 0 && rc != -EBADFD)
            return -1;
    }
    return 0;
}

static int setup_pcm(snd_pcm_t *h, int stream, int rate, int latency_ms,
                     int *buffer_ms, char *err, size_t errcap)
{
    snd_pcm_hw_params_t *hw;
    snd_pcm_sw_params_t *sw;
    snd_pcm_uframes_t buffer, period;
    snd_pcm_uframes_t pump;
    unsigned int rrate = (unsigned)rate;
    unsigned int period_us = (unsigned)latency_ms * 500u;
    unsigned int buffer_us = (unsigned)latency_ms * 1000u;
    int dir = 0, rc;

    snd_pcm_hw_params_alloca(&hw);
    snd_pcm_sw_params_alloca(&sw);

    if ((rc = snd_pcm_hw_params_any(h, hw)) < 0)
        goto fail;
    if ((rc = snd_pcm_hw_params_set_access(h, hw,
                 SND_PCM_ACCESS_RW_INTERLEAVED)) < 0)
        goto fail;
    if ((rc = snd_pcm_hw_params_set_format(h, hw,
                 SND_PCM_FORMAT_S16_LE)) < 0)
        goto fail;
    if ((rc = snd_pcm_hw_params_set_channels(h, hw, 2)) < 0)
        goto fail;
    if ((rc = snd_pcm_hw_params_set_rate_near(h, hw, &rrate, &dir)) < 0)
        goto fail;
    if (rrate != (unsigned)rate) {
        snprintf(err, errcap, "device only accepts %u Hz, need %d Hz", rrate,
                 rate);
        return -1;
    }
    if ((rc = snd_pcm_hw_params_set_period_time_near(h, hw, &period_us,
                 &dir)) < 0)
        goto fail;
    dir = 0;
    if ((rc = snd_pcm_hw_params_set_buffer_time_near(h, hw, &buffer_us,
                 &dir)) < 0)
        goto fail;
    if ((rc = snd_pcm_hw_params(h, hw)) < 0)
        goto fail;
    if ((rc = snd_pcm_hw_params_get_buffer_size(hw, &buffer)) < 0)
        goto fail;
    dir = 0;
    if ((rc = snd_pcm_hw_params_get_period_size(hw, &period, &dir)) < 0)
        goto fail;
    if ((rc = snd_pcm_sw_params_current(h, sw)) < 0)
        goto fail;
    if ((rc = snd_pcm_sw_params_set_start_threshold(h, sw,
                 stream == SND_PCM_STREAM_PLAYBACK ? 1 : 0)) < 0)
        goto fail;
    pump = (snd_pcm_uframes_t)(rate * latency_ms / 2000);
    if (pump < 32)
        pump = 32;
    if (period < pump)
        pump = period;
    if ((rc = snd_pcm_sw_params_set_avail_min(h, sw, pump)) < 0)
        goto fail;
    if ((rc = snd_pcm_sw_params(h, sw)) < 0)
        goto fail;
    if ((rc = snd_pcm_prepare(h)) < 0)
        goto fail;
    if (stream == SND_PCM_STREAM_CAPTURE) {
        rc = snd_pcm_start(h);
        if (rc < 0 && rc != -EBADFD)
            goto fail;
    }
    *buffer_ms = (int)(buffer * 1000u / (unsigned)rate);
    return 0;

fail:
    snprintf(err, errcap, "%s", snd_strerror(rc));
    return -1;
}

static int open_one(const char *name, int stream, int rate, int latency_ms,
                    snd_pcm_t **out, int *buffer_ms, char *err, size_t errcap)
{
    char c1[AR_MAX_PCM + 16];
    char c2[AR_MAX_PCM + 16];
    const char *cand[3];
    int n = 0, i, rc;
    snd_pcm_t *h;

    cand[n++] = name;
    if (strncmp(name, "hw:", 3) == 0) {
        snprintf(c1, sizeof(c1), "plughw:%s", name + 3);
        cand[n++] = c1;
    } else {
        snprintf(c2, sizeof(c2), "plug:\"%s\"", name);
        cand[n++] = c2;
    }

    for (i = 0; i < n; i++) {
        h = NULL;
        rc = snd_pcm_open(&h, cand[i], stream, SND_PCM_NONBLOCK);
        if (rc < 0) {
            snprintf(err, errcap, "%s: %s", cand[i], snd_strerror(rc));
            continue;
        }
        snd_pcm_nonblock(h, 1);
        if (setup_pcm(h, stream, rate, latency_ms, buffer_ms, err,
                      errcap) == 0) {
            *out = h;
            return 0;
        }
        {
            char detail[256];
            snprintf(detail, sizeof(detail), "%.200s", err);
            snprintf(err, errcap, "%s: %s", cand[i], detail);
        }
        snd_pcm_close(h);
    }
    return -1;
}

static void try_open_sink(State *st, int idx)
{
    Sink *s = &st->sinks[idx];
    snd_pcm_t *h = NULL;
    int buffer_ms = 0;
    char err[512];

    if (open_one(s->pcm, SND_PCM_STREAM_PLAYBACK, st->rate, st->latency_ms,
                 &h, &buffer_ms, err, sizeof(err)) < 0) {
        snprintf(s->err, sizeof(s->err), "%.250s", err);
        s->retry_at = now_ms() + 2000;
        ar_logf("sink '%s' (%s) open failed: %s", s->name, s->pcm, err);
        return;
    }
    s->h = h;
    s->buffer_ms = buffer_ms;
    s->err[0] = '\0';
    s->retry_at = 0;
    s->mix = calloc((size_t)st->period * 2, sizeof(int16_t));
    s->mix_cap = s->mix ? st->period : 0;
    if (!s->mix) {
        snd_pcm_close(s->h);
        s->h = NULL;
        snprintf(s->err, sizeof(s->err), "out of memory");
        s->retry_at = now_ms() + 5000;
        return;
    }
    ar_logf("sink '%s' open: %s (%d ms buffer)", s->name, s->pcm,
            buffer_ms);
}

static void try_open_source(State *st, int idx)
{
    Source *s = &st->sources[idx];
    snd_pcm_t *h = NULL;
    int buffer_ms = 0, i;
    char err[512];

    if (open_one(s->pcm, SND_PCM_STREAM_CAPTURE, st->rate, st->latency_ms,
                 &h, &buffer_ms, err, sizeof(err)) < 0) {
        snprintf(s->err, sizeof(s->err), "%.250s", err);
        s->retry_at = now_ms() + 2000;
        ar_logf("source '%s' open failed: %s", s->pcm, err);
        return;
    }
    s->h = h;
    s->buffer_ms = buffer_ms;
    s->err[0] = '\0';
    s->retry_at = 0;
    s->block = calloc((size_t)st->period * 2, sizeof(int16_t));
    s->block_cap = s->block ? st->period : 0;
    if (!s->block) {
        snd_pcm_close(s->h);
        s->h = NULL;
        snprintf(s->err, sizeof(s->err), "out of memory");
        s->retry_at = now_ms() + 5000;
        return;
    }
    for (i = 0; i < st->nroutes; i++)
        if (st->routes[i].src == idx)
            ar_ring_clear(&st->routes[i].ring);
    ar_logf("source '%s' open (%d ms buffer)", s->pcm, buffer_ms);
}

static void sync_graph(State *st)
{
    int64_t now = now_ms();
    int i;

    for (i = 0; i < st->nroutes; i++)
        alloc_route_ring(st, &st->routes[i]);
    for (i = 0; i < st->nsinks; i++) {
        Sink *s = &st->sinks[i];
        if (s->routes > 0 && !s->h && now >= s->retry_at)
            try_open_sink(st, i);
        else if (s->routes == 0) {
            if (s->h)
                close_sink(s);
            s->err[0] = '\0';
        }
    }
    for (i = 0; i < st->nsources; i++) {
        Source *s = &st->sources[i];
        if (s->routes > 0 && !s->h && now >= s->retry_at)
            try_open_source(st, i);
        else if (s->routes == 0) {
            if (s->h)
                close_source(s);
            s->err[0] = '\0';
        }
    }
}

static void source_fail(State *st, int idx, int err)
{
    Source *s = &st->sources[idx];
    int i;

    ar_logf("source '%s' failed: %s", s->pcm, snd_strerror(err));
    snprintf(s->err, sizeof(s->err), "%s", snd_strerror(err));
    close_source(s);
    s->retry_at = now_ms() + 1000;
    for (i = 0; i < st->nroutes; i++)
        if (st->routes[i].src == idx)
            ar_ring_clear(&st->routes[i].ring);
}

static void sink_fail(State *st, int idx, int err)
{
    Sink *s = &st->sinks[idx];
    int i;

    ar_logf("sink '%s' failed: %s", s->name, snd_strerror(err));
    snprintf(s->err, sizeof(s->err), "%s", snd_strerror(err));
    close_sink(s);
    s->retry_at = now_ms() + 1000;
    for (i = 0; i < st->nroutes; i++)
        if (st->routes[i].sink == idx)
            ar_ring_clear(&st->routes[i].ring);
}

static void pump_source(State *st, int idx)
{
    Source *s = &st->sources[idx];
    int avail, chunk, n, i;

    if (!s->h || !s->block || s->block_cap <= 0)
        return;
    avail = (int)snd_pcm_avail_update(s->h);
    if (avail < 0) {
        if (avail == -EAGAIN || avail == -EINTR)
            return;
        if (recover_pcm(s->h, avail, 1) < 0)
            source_fail(st, idx, avail);
        return;
    }
    if (avail <= 0)
        return;
    chunk = avail < st->period ? avail : st->period;
    if (chunk > s->block_cap)
        chunk = s->block_cap;
    n = (int)snd_pcm_readi(s->h, s->block, (snd_pcm_uframes_t)chunk);
    if (n < 0) {
        if (n == -EAGAIN || n == -EINTR)
            return;
        if (recover_pcm(s->h, n, 1) < 0)
            source_fail(st, idx, n);
        return;
    }
    if (n == 0)
        return;
    for (i = 0; i < st->nroutes; i++) {
        Route *r = &st->routes[i];
        if (r->src == idx)
            ar_ring_write(&r->ring, s->block, n);
    }
}

static void pump_sink(State *st, int idx)
{
    Sink *s = &st->sinks[idx];
    int avail, chunk, n, i;

    if (!s->h || !s->mix || s->mix_cap <= 0 || !st->tmp)
        return;
    avail = (int)snd_pcm_avail_update(s->h);
    if (avail < 0) {
        if (avail == -EAGAIN || avail == -EINTR)
            return;
        if (recover_pcm(s->h, avail, 0) < 0)
            sink_fail(st, idx, avail);
        return;
    }
    if (avail <= 0)
        return;
    chunk = avail < st->period ? avail : st->period;
    if (chunk > s->mix_cap)
        chunk = s->mix_cap;
    memset(s->mix, 0, (size_t)chunk * 2 * sizeof(int16_t));
    for (i = 0; i < st->nroutes; i++) {
        Route *r = &st->routes[i];
        if (r->sink != idx)
            continue;
        ar_ring_read(&r->ring, st->tmp, chunk);
        ar_mix_add(s->mix, st->tmp, chunk, r->gain_q16);
    }
    n = (int)snd_pcm_writei(s->h, s->mix, (snd_pcm_uframes_t)chunk);
    if (n < 0) {
        if (n == -EAGAIN || n == -EINTR)
            return;
        if (recover_pcm(s->h, n, 0) < 0)
            sink_fail(st, idx, n);
        return;
    }
    if (n < chunk)
        ar_dbgf("sink '%s' short write %d/%d", s->name, n, chunk);
}

static void graph_resize(State *st)
{
    int i;

    for (i = 0; i < st->nsources; i++)
        close_source(&st->sources[i]);
    for (i = 0; i < st->nsinks; i++)
        close_sink(&st->sinks[i]);
    for (i = 0; i < st->nroutes; i++) {
        free(st->routes[i].buf);
        st->routes[i].buf = NULL;
        memset(&st->routes[i].ring, 0, sizeof(ArRing));
    }
    free(st->tmp);
    st->period = st->rate * st->latency_ms / 2000;
    if (st->period < 32)
        st->period = 32;
    if (st->period > st->rate)
        st->period = st->rate;
    st->ring_cap = st->period * 8;
    /* A capture plugin may deliver a larger block than our pump period;
     * keep at least 50 ms of elastic room so 2-5 ms modes do not drop. */
    if (st->ring_cap < st->rate / 20)
        st->ring_cap = st->rate / 20;
    st->tmp = calloc((size_t)st->period * 2, sizeof(int16_t));
    for (i = 0; i < st->nsources; i++)
        st->sources[i].retry_at = 0;
    for (i = 0; i < st->nsinks; i++)
        st->sinks[i].retry_at = 0;
}

/* ---------------- control protocol ---------------- */

static void okf(FILE *out, const char *fmt, ...)
{
    va_list ap;

    fputs("ok", out);
    if (fmt && *fmt) {
        fputc(' ', out);
        va_start(ap, fmt);
        vfprintf(out, fmt, ap);
        va_end(ap);
    }
    fputc('\n', out);
}

static void errf(FILE *out, const char *fmt, ...)
{
    va_list ap;

    fputs("err", out);
    if (fmt && *fmt) {
        fputc(' ', out);
        va_start(ap, fmt);
        vfprintf(out, fmt, ap);
        va_end(ap);
    }
    fputc('\n', out);
}

static const char *source_state(Source *s)
{
    if (s->h)
        return "open";
    if (s->err[0])
        return "error";
    return "idle";
}

static const char *sink_state(Sink *s)
{
    if (s->h)
        return "open";
    if (s->err[0])
        return "error";
    return "idle";
}

static void cmd_status(State *st, FILE *out)
{
    int i;

    okf(out, "");
    fprintf(out, "version %s\n", AR_VERSION);
    if (st->primary >= 0)
        fprintf(out, "primary %s\n", st->sinks[st->primary].name);
    else
        fprintf(out, "primary none\n");
    fprintf(out, "latency %d %d %d\n", st->latency_ms, st->period, st->rate);
    for (i = 0; i < st->ngroups; i++)
        fprintf(out, "group %s\n", st->groups[i]);
    for (i = 0; i < st->nsinks; i++) {
        Sink *s = &st->sinks[i];
        fprintf(out, "sink %s %s %d %s %d %d", s->name, s->pcm, s->routes,
                sink_state(s), s->buffer_ms, st->primary == i);
        if (s->err[0])
            fprintf(out, " | %s", s->err);
        fputc('\n', out);
    }
    for (i = 0; i < st->nsources; i++) {
        Source *s = &st->sources[i];
        fprintf(out, "source %s %d %s %d", s->pcm, s->routes,
                source_state(s), s->buffer_ms);
        if (s->err[0])
            fprintf(out, " | %s", s->err);
        fputc('\n', out);
    }
    for (i = 0; i < st->nroutes; i++) {
        Route *r = &st->routes[i];
        fprintf(out, "route %s %s %.1f %s\n", st->sources[r->src].pcm,
                st->sinks[r->sink].name, r->gain_db,
                st->groups[r->group]);
    }
}

static int implicit_group(State *st, int src, int sink)
{
    const char *srcpcm = st->sources[src].pcm;
    const char *sinkname = st->sinks[sink].name;
    int do_g = find_group(st, "DO");
    int di_g = find_group(st, "DI");

    if (strcmp(sinkname, "virtmic") == 0)
        return di_g >= 0 ? di_g : 0;
    if (strcmp(srcpcm, DEFAULT_SOURCE) == 0)
        return do_g >= 0 ? do_g : 0;
    for (int i = 0; i < st->nroutes; i++)
        if (st->routes[i].sink == sink && st->routes[i].group == do_g)
            return do_g;
    for (int i = 0; i < st->nroutes; i++)
        if (st->routes[i].sink == sink && st->routes[i].group >= 2)
            return st->routes[i].group;
    for (int n = 3; n < 1000; n++) {
        char name[32];
        int g;
        snprintf(name, sizeof(name), "R%d", n);
        if (find_group(st, name) >= 0)
            continue;
        g = add_group(st, name);
        if (g >= 0)
            return g;
        break;
    }
    return do_g >= 0 ? do_g : 0;
}

static int cmd_route(State *st, const char *src_pcm, const char *sink_name,
                     float gain, FILE *out)
{
    int src, sink;

    if (strlen(src_pcm) >= AR_MAX_PCM || strlen(sink_name) >= AR_MAX_NAME) {
        errf(out, "name too long");
        return -1;
    }
    sink = find_sink(st, sink_name);
    if (sink < 0)
        sink = add_sink(st, sink_name, sink_name);
    if (sink < 0) {
        errf(out, "failed to add sink %s", sink_name);
        return -1;
    }
    src = add_source(st, src_pcm);
    if (src < 0) {
        errf(out, "failed to add source %s", src_pcm);
        return -1;
    }
    if (find_route(st, src, sink) < 0 && st->nroutes >= AR_MAX_ROUTES) {
        errf(out, "too many routes");
        return -1;
    }
    {
        int group = implicit_group(st, src, sink);
        add_route_idx(st, src, sink, gain, group);
    }
    okf(out, "route %s -> %s (%.1f dB)", src_pcm, sink_name, gain);
    return 0;
}

static int cmd_unroute(State *st, const char *src_pcm, const char *sink_name,
                       FILE *out)
{
    int src, sink, r;

    src = find_source(st, src_pcm);
    sink = find_sink(st, sink_name);
    if (src < 0 || sink < 0) {
        errf(out, "route not found");
        return -1;
    }
    r = find_route(st, src, sink);
    if (r < 0) {
        errf(out, "route not found");
        return -1;
    }
    if (st->primary == sink &&
        strcmp(st->sources[src].pcm, DEFAULT_SOURCE) == 0)
        st->primary = -1;
    remove_route(st, r);
    if (st->sources[src].routes == 0)
        drop_source(st, src);
    okf(out, "route removed");
    return 0;
}

static void clear_input_routes(State *st, int sink, const char *keep)
{
    int i;

    for (i = st->nroutes - 1; i >= 0; i--) {
        Route *r = &st->routes[i];
        const char *pcm;

        if (r->sink != sink)
            continue;
        pcm = st->sources[r->src].pcm;
        if (strcmp(pcm, DEFAULT_SOURCE) == 0)
            continue;
        if (keep && strcmp(pcm, keep) == 0)
            continue;
        remove_route(st, i);
    }
    prune_sources(st);
}

static int src_is_routed(State *st, const char *pcm, int sink)
{
    int src = find_source(st, pcm);

    return src >= 0 && find_route(st, src, sink) >= 0;
}

static void cmd_handle(State *st, char *line, FILE *out)
{
    char *save = NULL, *cmd, *a1, *a2, *a3, *extra;
    int idx;

    cmd = strtok_r(line, " \t\r\n", &save);
    if (!cmd) {
        errf(out, "empty command");
        return;
    }
    if (strcmp(cmd, "ping") == 0) {
        okf(out, "audioroute for alsa %s", AR_VERSION);
        return;
    }
    if (strcmp(cmd, "status") == 0) {
        cmd_status(st, out);
        return;
    }
    if (strcmp(cmd, "sink") == 0) {
        a1 = strtok_r(NULL, " \t\r\n", &save);
        a2 = strtok_r(NULL, " \t\r\n", &save);
        a3 = strtok_r(NULL, " \t\r\n", &save);
        extra = strtok_r(NULL, " \t\r\n", &save);
        if (!a1 || !a2 || extra) {
            errf(out, "usage: sink add <name> <pcm> | sink del <name>");
            return;
        }
        /* Shorthand used by saved configs: "sink <name> <pcm>". */
        if (strcmp(a1, "add") != 0 && strcmp(a1, "del") != 0 && !a3) {
            idx = add_sink(st, a1, a2);
            if (idx < 0) {
                errf(out, "failed to add sink");
                return;
            }
            okf(out, "sink %s -> %s", a1, a2);
            return;
        }
        if (strcmp(a1, "add") == 0) {
            if (!a3) {
                errf(out, "usage: sink add <name> <pcm>");
                return;
            }
            idx = add_sink(st, a2, a3);
            if (idx < 0) {
                errf(out, "failed to add sink");
                return;
            }
            okf(out, "sink %s -> %s", a2, a3);
            return;
        }
        if (strcmp(a1, "del") == 0) {
            idx = find_sink(st, a2);
            if (idx < 0) {
                errf(out, "no such sink");
                return;
            }
            drop_sink(st, idx);
            okf(out, "sink %s removed", a2);
            return;
        }
        errf(out, "unknown sink subcommand");
        return;
    }
    if (strcmp(cmd, "group") == 0) {
        float gain = 0.0f;
        char *a4, *a5;
        int g;

        a1 = strtok_r(NULL, " \t\r\n", &save);
        a2 = strtok_r(NULL, " \t\r\n", &save);
        a3 = strtok_r(NULL, " \t\r\n", &save);
        a4 = strtok_r(NULL, " \t\r\n", &save);
        a5 = strtok_r(NULL, " \t\r\n", &save);
        extra = strtok_r(NULL, " \t\r\n", &save);
        if (!a1 || extra) {
            errf(out, "group add <name> | group del <name> | "
                      "group route <name> <src> <sink> [dB] | "
                      "group unroute <name> <src> <sink>");
            return;
        }
        if (strcmp(a1, "add") == 0) {
            if (!a2 || a3) {
                errf(out, "group add <name>");
                return;
            }
            if (add_group(st, a2) < 0) {
                errf(out, "failed to add route %s", a2);
                return;
            }
            okf(out, "route %s created", a2);
            return;
        }
        if (strcmp(a1, "del") == 0) {
            if (!a2 || a3) {
                errf(out, "group del <name>");
                return;
            }
            g = find_group(st, a2);
            if (g < 0) {
                errf(out, "no such route");
                return;
            }
            if (drop_group(st, g) < 0) {
                errf(out, "DO and DI cannot be removed");
                return;
            }
            okf(out, "route %s removed", a2);
            return;
        }
        if (strcmp(a1, "route") == 0) {
            int src, sink;
            if (!a2 || !a3 || !a4) {
                errf(out, "group route <name> <src> <sink> [dB]");
                return;
            }
            if (a5 && ar_parse_gain(a5, &gain) < 0) {
                errf(out, "gain must be between -60 and +12 dB");
                return;
            }
            g = find_group(st, a2);
            if (g < 0) {
                errf(out, "no route %s", a2);
                return;
            }
            sink = find_sink(st, a4);
            if (sink < 0)
                sink = add_sink(st, a4, a4);
            src = add_source(st, a3);
            if (src < 0 || sink < 0 ||
                (find_route(st, src, sink) < 0 &&
                 st->nroutes >= AR_MAX_ROUTES)) {
                errf(out, "failed to add edge");
                return;
            }
            add_route_idx(st, src, sink, gain, g);
            okf(out, "R %s: %s -> %s", a2, a3, a4);
            return;
        }
        if (strcmp(a1, "unroute") == 0) {
            int src, sink, r;
            if (!a2 || !a3 || !a4 || a5) {
                errf(out, "group unroute <name> <src> <sink>");
                return;
            }
            g = find_group(st, a2);
            src = find_source(st, a3);
            sink = find_sink(st, a4);
            if (g < 0 || src < 0 || sink < 0 ||
                (r = find_route(st, src, sink)) < 0 ||
                st->routes[r].group != g) {
                errf(out, "edge not found in route");
                return;
            }
            if (st->primary == sink &&
                strcmp(st->sources[src].pcm, DEFAULT_SOURCE) == 0)
                st->primary = -1;
            remove_route(st, r);
            if (st->sources[src].routes == 0)
                drop_source(st, src);
            okf(out, "edge removed");
            return;
        }
        errf(out, "unknown group subcommand");
        return;
    }
    if (strcmp(cmd, "route") == 0) {
        float gain = 0.0f;
        a1 = strtok_r(NULL, " \t\r\n", &save);
        a2 = strtok_r(NULL, " \t\r\n", &save);
        a3 = strtok_r(NULL, " \t\r\n", &save);
        extra = strtok_r(NULL, " \t\r\n", &save);
        if (!a1 || !a2 || extra) {
            errf(out, "usage: route <source> <sink> [dB]");
            return;
        }
        if (a3 && ar_parse_gain(a3, &gain) < 0) {
            errf(out, "gain must be between -60 and +12 dB");
            return;
        }
        cmd_route(st, a1, a2, gain, out);
        return;
    }
    if (strcmp(cmd, "unroute") == 0) {
        a1 = strtok_r(NULL, " \t\r\n", &save);
        a2 = strtok_r(NULL, " \t\r\n", &save);
        if (!a1 || !a2) {
            errf(out, "usage: unroute <source> <sink>");
            return;
        }
        cmd_unroute(st, a1, a2, out);
        return;
    }
    if (strcmp(cmd, "out") == 0) {
        a1 = strtok_r(NULL, " \t\r\n", &save);
        if (!a1) {
            errf(out, "usage: out <sink|off>");
            return;
        }
        if (strcmp(a1, "off") == 0 || strcmp(a1, "none") == 0) {
            if (st->primary >= 0) {
                int src = find_source(st, DEFAULT_SOURCE);
                int old = st->primary;
                if (src >= 0) {
                    int r = find_route(st, src, old);
                    if (r >= 0)
                        remove_route(st, r);
                }
                st->primary = -1;
                prune_sources(st);
                okf(out, "primary output disabled");
            } else {
                okf(out, "primary output already disabled");
            }
            return;
        }
        idx = find_sink(st, a1);
        if (idx < 0)
            idx = add_sink(st, a1, a1);
        if (idx < 0) {
            errf(out, "failed to add sink");
            return;
        }
        if (st->primary >= 0 && st->primary != idx) {
            int src = find_source(st, DEFAULT_SOURCE);
            if (src >= 0) {
                int r = find_route(st, src, st->primary);
                if (r >= 0)
                    remove_route(st, r);
            }
        }
        st->primary = idx;
        {
            int src = add_source(st, DEFAULT_SOURCE);
            if (src >= 0 && find_route(st, src, idx) < 0 &&
                st->nroutes < AR_MAX_ROUTES) {
                int g = find_group(st, "DO");
                add_route_idx(st, src, idx, 0.0f, g >= 0 ? g : 0);
            }
        }
        okf(out, "primary output: %s", a1);
        return;
    }
    if (strcmp(cmd, "in") == 0) {
        a1 = strtok_r(NULL, " \t\r\n", &save);
        if (!a1) {
            errf(out, "usage: in <source|off>");
            return;
        }
        if (st->primary < 0) {
            errf(out, "set the primary output first with out");
            return;
        }
        if (strcmp(a1, "off") == 0) {
            clear_input_routes(st, st->primary, NULL);
            okf(out, "inputs disabled");
            return;
        }
        if (strcmp(a1, DEFAULT_SOURCE) == 0) {
            errf(out, "loopback_tap is already the system source");
            return;
        }
        clear_input_routes(st, st->primary, a1);
        if (!src_is_routed(st, a1, st->primary)) {
            int src = add_source(st, a1);
            if (src < 0 || st->nroutes >= AR_MAX_ROUTES) {
                errf(out, "failed to add input");
                return;
            }
            {
                int g = find_group(st, "DO");
                add_route_idx(st, src, st->primary, 0.0f, g >= 0 ? g : 0);
            }
        }
        okf(out, "input: %s", a1);
        return;
    }
    if (strcmp(cmd, "latency") == 0) {
        char *end;
        long ms;

        a1 = strtok_r(NULL, " \t\r\n", &save);
        if (!a1) {
            errf(out, "usage: latency <ms>");
            return;
        }
        ms = strtol(a1, &end, 10);
        if (*end || ms < 2 || ms > 1000) {
            errf(out, "latency must be between 2 and 1000 ms");
            return;
        }
        if ((int)ms == st->latency_ms) {
            okf(out, "buffer is already %d ms", st->latency_ms);
            return;
        }
        st->latency_ms = (int)ms;
        graph_resize(st);
        okf(out, "buffer: %d ms", st->latency_ms);
        return;
    }
    if (strcmp(cmd, "save") == 0) {
        char tmp[PATH_MAX + 32];
        FILE *f;
        int i;

        if (!st->config[0]) {
            errf(out, "config path is not set");
            return;
        }
        mkdir_parents(st->config);
        snprintf(tmp, sizeof(tmp), "%s.tmp.%u", st->config,
                 (unsigned)getpid());
        f = fopen(tmp, "w");
        if (!f) {
            errf(out, "failed to write %s", tmp);
            return;
        }
        fprintf(f, "# audioroute router config\n");
        for (i = 0; i < st->nsinks; i++)
            fprintf(f, "sink %s %s\n", st->sinks[i].name,
                    st->sinks[i].pcm);
        fprintf(f, "latency %d\n", st->latency_ms);
        if (st->primary >= 0)
            fprintf(f, "out %s\n", st->sinks[st->primary].name);
        else
            fprintf(f, "out off\n");
        for (i = 2; i < st->ngroups; i++)
            fprintf(f, "group add %s\n", st->groups[i]);
        for (i = 0; i < st->nroutes; i++)
            fprintf(f, "group route %s %s %s %.1f\n",
                    st->groups[st->routes[i].group],
                    st->sources[st->routes[i].src].pcm,
                    st->sinks[st->routes[i].sink].name,
                    st->routes[i].gain_db);
        if (fclose(f) != 0 || rename(tmp, st->config) != 0) {
            unlink(tmp);
            errf(out, "failed to save configuration");
            return;
        }
        okf(out, "configuration saved: %s", st->config);
        return;
    }
    if (strcmp(cmd, "shutdown") == 0) {
        okf(out, "stopping");
        st->stop = 1;
        return;
    }
    errf(out, "unknown command: %s", cmd);
}

static void load_config(State *st)
{
    FILE *f;
    char line[AR_MAX_LINE];

    f = fopen(st->config, "r");
    if (!f) {
        ar_dbgf("config %s not found", st->config);
        return;
    }
    while (fgets(line, sizeof(line), f)) {
        char *t = ar_trim(line);
        char *resp = NULL;
        size_t rlen = 0;
        FILE *out;

        if (!*t || *t == '#')
            continue;
        out = open_memstream(&resp, &rlen);
        if (!out)
            continue;
        cmd_handle(st, t, out);
        fclose(out);
        if (resp && strncmp(resp, "err ", 4) == 0) {
            char *nl = strchr(resp + 4, '\n');
            if (nl)
                *nl = '\0';
            ar_logf("config: %s -> %s", t, resp + 4);
        }
        free(resp);
    }
    fclose(f);
    ar_logf("config loaded: %s", st->config);
}

static int setup_socket(State *st)
{
    struct sockaddr_un addr;
    char lockpath[PATH_MAX + 8];
    int fd, lockfd;

    if (strlen(st->sock) >= sizeof(addr.sun_path)) {
        ar_logf("socket path too long: %s", st->sock);
        return -1;
    }
    /* A lock file prevents a race between two autostarted clients from
     * unlinking each other's socket and leaving two daemons alive. */
    snprintf(lockpath, sizeof(lockpath), "%s.lock", st->sock);
    mkdir_parents(lockpath);
    lockfd = open(lockpath, O_CREAT | O_RDWR, 0600);
    if (lockfd < 0) {
        ar_logf("cannot open lock %s: %s", lockpath, strerror(errno));
        return -1;
    }
    if (flock(lockfd, LOCK_EX | LOCK_NB) < 0) {
        ar_logf("another arouted holds %s", lockpath);
        close(lockfd);
        return -1;
    }
    st->lock_fd = lockfd;

    /* Refuse to start twice on the same path. */
    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd >= 0) {
        memset(&addr, 0, sizeof(addr));
        addr.sun_family = AF_UNIX;
        memcpy(addr.sun_path, st->sock, strlen(st->sock) + 1);
        if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0) {
            close(fd);
            ar_logf("another arouted is already running on %s", st->sock);
            return -1;
        }
        close(fd);
    }
    mkdir_parents(st->sock);
    unlink(st->sock);
    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, st->sock, strlen(st->sock) + 1);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        ar_logf("bind %s failed: %s", st->sock, strerror(errno));
        close(fd);
        return -1;
    }
    chmod(st->sock, 0600);
    if (listen(fd, 8) < 0) {
        ar_logf("listen failed: %s", strerror(errno));
        close(fd);
        unlink(st->sock);
        return -1;
    }
    st->listen_fd = fd;
    ar_logf("listening on %s", st->sock);
    return 0;
}

static void handle_client(State *st)
{
    char line[AR_MAX_LINE];
    size_t n = 0;
    int fd;
    FILE *out;
    struct timeval tv = {0, 200000};

    fd = accept(st->listen_fd, NULL, NULL);
    if (fd < 0)
        return;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    while (n + 1 < sizeof(line)) {
        ssize_t r = read(fd, line + n, sizeof(line) - n - 1);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (r == 0)
            break;
        n += (size_t)r;
        if (memchr(line, '\n', n))
            break;
    }
    line[n] = '\0';
    out = fdopen(fd, "w");
    if (!out) {
        close(fd);
        return;
    }
    if (n == 0) {
        errf(out, "empty command");
    } else {
        cmd_handle(st, line, out);
    }
    fflush(out);
    fclose(out);
}

typedef struct {
    int fd;
    int kind; /* 0 listen, 1 source, 2 sink */
    int idx;
} FdMap;

static int build_pollfds(State *st, struct pollfd *pfds, FdMap *map, int max)
{
    int n = 0, i, j, cnt;

    if (n < max) {
        pfds[n].fd = st->listen_fd;
        pfds[n].events = POLLIN;
        map[n].fd = st->listen_fd;
        map[n].kind = 0;
        map[n].idx = 0;
        n++;
    }
    for (i = 0; i < st->nsources && n < max; i++) {
        Source *s = &st->sources[i];
        if (!s->h)
            continue;
        cnt = snd_pcm_poll_descriptors_count(s->h);
        if (cnt <= 0 || n + cnt > max)
            continue;
        cnt = snd_pcm_poll_descriptors(s->h, &pfds[n], (unsigned)(max - n));
        for (j = 0; j < cnt; j++) {
            pfds[n + j].events = POLLIN;
            map[n + j].fd = pfds[n + j].fd;
            map[n + j].kind = 1;
            map[n + j].idx = i;
        }
        n += cnt;
    }
    for (i = 0; i < st->nsinks && n < max; i++) {
        Sink *s = &st->sinks[i];
        if (!s->h)
            continue;
        cnt = snd_pcm_poll_descriptors_count(s->h);
        if (cnt <= 0 || n + cnt > max)
            continue;
        cnt = snd_pcm_poll_descriptors(s->h, &pfds[n], (unsigned)(max - n));
        for (j = 0; j < cnt; j++) {
            pfds[n + j].events = POLLOUT;
            map[n + j].fd = pfds[n + j].fd;
            map[n + j].kind = 2;
            map[n + j].idx = i;
        }
        n += cnt;
    }
    return n;
}

static int any_pcm_open(State *st)
{
    int i;

    for (i = 0; i < st->nsources; i++)
        if (st->sources[i].h)
            return 1;
    for (i = 0; i < st->nsinks; i++)
        if (st->sinks[i].h)
            return 1;
    return 0;
}

static void usage(const char *argv0)
{
    fprintf(stderr,
            "audioroute router daemon %s\n"
            "usage: %s [-f] [-v] [-c config] [-s socket] [-l log] "
            "[-r rate] [-t latency_ms]\n"
            "  -f  foreground (do not daemonize)\n"
            "  -v  verbose log\n"
            "  -c  config file (default ~/.config/audioroute/router.conf)\n"
            "  -s  unix socket (default $XDG_RUNTIME_DIR/audioroute.sock)\n"
            "  -l  log file\n"
            "  -r  sample rate (default 48000)\n"
            "  -t  target buffer latency in ms (default 20)\n",
            AR_VERSION, argv0);
}

int main(int argc, char **argv)
{
    State st;
    struct pollfd pfds[AR_MAX_SOURCES * 2 + AR_MAX_SINKS * 2 + 2];
    FdMap map[AR_MAX_SOURCES * 2 + AR_MAX_SINKS * 2 + 2];
    int foreground = 0, verbose = 0, opt;
    char logfile[PATH_MAX];

    memset(&st, 0, sizeof(st));
    add_group(&st, "DO");
    add_group(&st, "DI");
    st.rate = 48000;
    st.latency_ms = 20;
    st.primary = -1;
    st.listen_fd = -1;
    st.lock_fd = -1;
    default_config_path(st.config, sizeof(st.config));
    default_log_path(logfile, sizeof(logfile));

    while ((opt = getopt(argc, argv, "fvc:s:l:r:t:h")) != -1) {
        switch (opt) {
        case 'f':
            foreground = 1;
            break;
        case 'v':
            verbose = 1;
            break;
        case 'c':
            snprintf(st.config, sizeof(st.config), "%s", optarg);
            break;
        case 's':
            snprintf(st.sock, sizeof(st.sock), "%s", optarg);
            break;
        case 'l':
            snprintf(logfile, sizeof(logfile), "%s", optarg);
            break;
        case 'r':
            st.rate = atoi(optarg);
            if (st.rate < 8000 || st.rate > 384000) {
                fprintf(stderr, "invalid rate\n");
                return 1;
            }
            break;
        case 't':
            st.latency_ms = atoi(optarg);
            break;
        case 'h':
            usage(argv[0]);
            return 0;
        default:
            usage(argv[0]);
            return 1;
        }
    }
    if (st.latency_ms < 2)
        st.latency_ms = 2;
    if (st.latency_ms > 1000)
        st.latency_ms = 1000;
    if (!st.sock[0])
        ar_socket_path(st.sock, sizeof(st.sock));

    ar_set_verbose(verbose);
    graph_resize(&st);
    if (!foreground)
        daemonize(logfile);

    if (setup_socket(&st) < 0)
        return 1;
    load_config(&st);
    ar_logf("arouted %s running (rate=%d, latency=%d ms)", AR_VERSION,
            st.rate, st.latency_ms);

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGPIPE, SIG_IGN);

    while (!g_signal && !st.stop) {
        int nfds, timeout, i;

        sync_graph(&st);
        nfds = build_pollfds(&st, pfds, map, (int)(sizeof(pfds) /
                                                   sizeof(pfds[0])));
        timeout = any_pcm_open(&st) ?
            (st.period * 1000 / (st.rate * 2)) : 500;
        if (timeout < 1)
            timeout = 1;
        if (timeout > 100)
            timeout = 100;
        if (poll(pfds, (nfds_t)nfds, timeout) < 0 && errno != EINTR) {
            ar_logf("poll failed: %s", strerror(errno));
            break;
        }
        if (nfds > 0 && (pfds[0].revents & POLLIN))
            handle_client(&st);
        for (i = 0; i < st.nsources; i++)
            pump_source(&st, i);
        for (i = 0; i < st.nsinks; i++)
            pump_sink(&st, i);
        /* The graph can change while handling commands. */
        sync_graph(&st);
        (void)map;
    }

    ar_logf("arouted stopping");
    for (int i = 0; i < st.nsources; i++)
        close_source(&st.sources[i]);
    for (int i = 0; i < st.nsinks; i++)
        close_sink(&st.sinks[i]);
    for (int i = 0; i < st.nroutes; i++)
        free(st.routes[i].buf);
    free(st.tmp);
    if (st.listen_fd >= 0)
        close(st.listen_fd);
    if (st.lock_fd >= 0)
        close(st.lock_fd);
    unlink(st.sock);
    return 0;
}
