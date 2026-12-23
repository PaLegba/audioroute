#include "common.h"

#include <alsa/asoundlib.h>
#include <dirent.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BT_MAX 64

typedef struct {
    char mac[32];
    char name[AR_MAX_NAME];
    int connected;
} BtDev;

static void read_text_line(const char *path, char *buf, size_t cap)
{
    FILE *f;

    buf[0] = '\0';
    f = fopen(path, "r");
    if (!f)
        return;
    if (fgets(buf, cap, f)) {
        char *t = ar_trim(buf);
        if (t != buf)
            memmove(buf, t, strlen(t) + 1);
    }
    fclose(f);
}

static int generic_sub(const char *s)
{
    return !s || !*s || strncmp(s, "subdevice #", 11) == 0;
}

static void add_one(ArDevice *out, int max, int *count, const char *pcm,
                    const char *desc, int capture)
{
    if (*count >= max)
        return;
    snprintf(out[*count].pcm, AR_MAX_PCM, "%s", pcm);
    snprintf(out[*count].desc, AR_MAX_PCM, "%s", desc);
    out[*count].capture = capture;
    (*count)++;
}

static void scan_hw(ArDevice *out, int max, int *count)
{
    int card = -1;

    while (*count < max && snd_card_next(&card) == 0 && card >= 0) {
        char ctl_name[32], path[PATH_MAX], product[128];
        snd_ctl_t *ctl = NULL;
        snd_ctl_card_info_t *cinfo;
        snd_pcm_info_t *pinfo;
        const char *card_id, *card_name;
        int dev = -1;

        snprintf(ctl_name, sizeof(ctl_name), "hw:%d", card);
        if (snd_ctl_open(&ctl, ctl_name, 0) < 0)
            continue;
        snd_ctl_card_info_alloca(&cinfo);
        if (snd_ctl_card_info(ctl, cinfo) < 0) {
            snd_ctl_close(ctl);
            continue;
        }
        snd_pcm_info_alloca(&pinfo);

        card_id = snd_ctl_card_info_get_id(cinfo);
        card_name = snd_ctl_card_info_get_name(cinfo);
        if (!card_name || !*card_name)
            card_name = card_id;
        if (!card_name || !*card_name)
            card_name = "card";

        /* The kernel card name is 32 chars; /sys has the full USB product. */
        snprintf(path, sizeof(path),
                 "/sys/class/sound/card%d/device/../product", card);
        read_text_line(path, product, sizeof(product));
        if (product[0])
            card_name = product;

        while (*count < max &&
               snd_ctl_pcm_next_device(ctl, &dev) == 0 && dev >= 0) {
            int capture;

            for (capture = 0; capture <= 1 && *count < max; capture++) {
                const char *pid, *pname, *sub, *label;
                char pcm[AR_MAX_PCM], desc[AR_MAX_PCM], devlabel[160];

                snd_pcm_info_set_device(pinfo, (unsigned)dev);
                snd_pcm_info_set_subdevice(pinfo, 0);
                snd_pcm_info_set_stream(
                    pinfo, capture ? SND_PCM_STREAM_CAPTURE
                                   : SND_PCM_STREAM_PLAYBACK);
                if (snd_ctl_pcm_info(ctl, pinfo) < 0)
                    continue;

                pid = snd_pcm_info_get_id(pinfo);
                pname = snd_pcm_info_get_name(pinfo);
                sub = snd_pcm_info_get_subdevice_name(pinfo);
                if (!pid || !*pid)
                    pid = pname;
                if (!pname || !*pname)
                    pname = pid ? pid : "PCM";
                label = pid ? pid : pname;

                if (pid && pname && strcmp(pid, pname) != 0)
                    snprintf(devlabel, sizeof(devlabel), "%.60s [%.80s]",
                             pid, pname);
                else if (!generic_sub(sub) && strcmp(sub, pname) != 0)
                    snprintf(devlabel, sizeof(devlabel), "%.60s [%.80s]",
                             label, sub);
                else
                    snprintf(devlabel, sizeof(devlabel), "%.120s", label);

                if (card_id && *card_id)
                    snprintf(pcm, sizeof(pcm), "plughw:CARD=%s,DEV=%d",
                             card_id, dev);
                else
                    snprintf(pcm, sizeof(pcm), "plughw:%d,%d", card, dev);
                snprintf(desc, sizeof(desc), "%.80s - %.120s", card_name,
                         devlabel);
                add_one(out, max, count, pcm, desc, capture);
            }
        }
        snd_ctl_close(ctl);
    }
}

static int parse_bt(const char *text, BtDev *devs, int *count, int max)
{
    const char *p = text;

    while (p && *p && *count < max) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        char line[512];

        if (len >= sizeof(line))
            len = sizeof(line) - 1;
        memcpy(line, p, len);
        line[len] = '\0';
        if (strncmp(line, "Device ", 7) == 0) {
            char *mac = line + 7;
            char *sp = strchr(mac, ' ');
            char *name = "";

            if (sp) {
                *sp++ = '\0';
                name = ar_trim(sp);
            }
            if (ar_valid_mac(mac)) {
                BtDev *d = &devs[*count];
                memset(d, 0, sizeof(*d));
                snprintf(d->mac, sizeof(d->mac), "%.17s", mac);
                snprintf(d->name, sizeof(d->name), "%.100s", name);
                (*count)++;
            }
        }
        p = nl ? nl + 1 : NULL;
    }
    return *count;
}

static void scan_bt(ArDevice *out, int max, int *count)
{
    char text[65536];
    char connected[65536];
    BtDev devs[BT_MAX];
    BtDev conn[BT_MAX];
    int ndev = 0, nconn = 0, i, j;

    if (*count >= max)
        return;
    if (ar_run_timeout((char *const[]){ "bluetoothctl", "devices", NULL },
                       text, sizeof(text), 5) != 0)
        return;
    parse_bt(text, devs, &ndev, BT_MAX);

    if (ar_run_timeout((char *const[]){ "bluetoothctl", "devices",
                                        "Connected", NULL },
                       connected, sizeof(connected), 5) == 0) {
        parse_bt(connected, conn, &nconn, BT_MAX);
        for (i = 0; i < ndev; i++)
            for (j = 0; j < nconn; j++)
                if (strcmp(devs[i].mac, conn[j].mac) == 0)
                    devs[i].connected = 1;
    }

    for (i = 0; i < ndev && *count < max; i++) {
        const char *name = devs[i].name[0] ? devs[i].name : devs[i].mac;
        char pcm[AR_MAX_PCM], desc[AR_MAX_PCM];

        snprintf(pcm, sizeof(pcm), "bluealsa:DEV=%s,PROFILE=a2dp",
                 devs[i].mac);
        snprintf(desc, sizeof(desc), "%.80s [%s] Bluetooth a2dp %s", name,
                 devs[i].mac,
                 devs[i].connected ? "connected" : "not connected");
        add_one(out, max, count, pcm, desc, 0);

        if (*count >= max)
            break;
        snprintf(pcm, sizeof(pcm), "bluealsa:DEV=%s,PROFILE=sco",
                 devs[i].mac);
        snprintf(desc, sizeof(desc), "%.80s [%s] Bluetooth sco %s", name,
                 devs[i].mac,
                 devs[i].connected ? "connected" : "not connected");
        add_one(out, max, count, pcm, desc, 1);
    }
}

int ar_scan_devices(ArDevice *out, int max)
{
    int count = 0;

    if (max <= 0)
        return 0;
    scan_hw(out, max, &count);
    scan_bt(out, max, &count);
    return count;
}

int ar_print_devices(FILE *f)
{
    ArDevice devs[AR_MAX_DEVICES];
    int n = ar_scan_devices(devs, AR_MAX_DEVICES);
    int i;

    for (i = 0; i < n; i++)
        fprintf(f, "%-8s %s  (%s)\n",
                devs[i].capture ? "capture" : "playback", devs[i].desc,
                devs[i].pcm);
    return 0;
}
