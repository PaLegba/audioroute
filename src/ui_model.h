#ifndef AUDIROUTE_UI_MODEL_H
#define AUDIROUTE_UI_MODEL_H

#include "common.h"

#define UI_MAX_IN 32
#define UI_MAX_OUT 32
#define UI_MAX_GROUPS 32
#define UI_MAX_ROUTES 32
#define UI_MAX_EDGES 128

#define UI_DO_SOURCE "loopback_tap"
#define UI_DI_SINK "virtmic"
#define UI_MON_SINK "monitor"
#define UI_MON_PCM "plughw:CARD=Loopback,DEV=0,SUBDEV=2"

typedef struct {
    char name[AR_MAX_NAME];
    char pcm[AR_MAX_PCM];
    char state[16];
    int routes;
    int buffer_ms;
    int primary;
} UiSink;

typedef struct {
    char pcm[AR_MAX_PCM];
    char state[16];
    int routes;
    int buffer_ms;
} UiSource;

typedef struct {
    char src[AR_MAX_PCM];
    char sink[AR_MAX_NAME];
    char group[32];
    float gain;
} UiEdge;

typedef struct {
    int special; /* 1 = DO */
    char pcm[AR_MAX_PCM];
    char label[AR_MAX_PCM];
} UiIn;

typedef struct {
    int special; /* 1 = DI, 2 = MON */
    char name[AR_MAX_NAME];
    char pcm[AR_MAX_PCM];
    char label[AR_MAX_PCM];
} UiOut;

typedef struct {
    int id;
    int is_do, is_di;
    char group[32];
    int nins, nouts;
    int ins[UI_MAX_IN];
    int outs[UI_MAX_OUT];
    float gain[UI_MAX_IN];
} UiRoute;

typedef struct {
    int ok;
    char primary[AR_MAX_NAME];
    int latency;

    UiSink sinks[AR_MAX_SINKS];
    int nsinks;
    UiSource sources[AR_MAX_SOURCES];
    int nsources;
    UiEdge edges[UI_MAX_EDGES];
    int nedges;
    char groups[UI_MAX_GROUPS][32];
    int ngroups;

    ArDevice devs[AR_MAX_DEVICES];
    int ndevs;

    UiIn in[UI_MAX_IN];
    int nin;
    UiOut out[UI_MAX_OUT];
    int nout;
    UiRoute routes[UI_MAX_ROUTES];
    int nroutes;
} UiModel;

extern UiModel ui_db;

/* Fetch `status` from the daemon (does not autostart it). */
int ui_model_fetch(void);
/* Reload ALSA + Bluetooth device descriptions. */
void ui_model_scan(void);
/* Rebuild inputs, outputs, bus endpoints and route views from ui_db. */
void ui_model_build(void);
/* fetch + optional scan + build */
int ui_model_refresh(int scan);

const char *ui_dev_desc(const char *pcm);
const char *ui_short_pcm(const char *pcm, char *buf, size_t cap);
const char *ui_compact_desc(const char *desc, char *buf, size_t cap);

int ui_find_in_pcm(const char *pcm);
int ui_find_out_name(const char *name);
int ui_find_route_group(const char *group);
int ui_route_has_in(const UiRoute *r, int in);
int ui_route_has_out(const UiRoute *r, int out);
int ui_group_exists(const char *name);

#endif
