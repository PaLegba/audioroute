#include "common.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define BT_MAX 64

typedef struct {
    char mac[32];
    char name[AR_MAX_NAME];
    int connected;
} BtDev;

static void usage(void)
{
    fprintf(stderr,
            "audioroute for alsa bluetooth %s (bluetoothctl + bluealsa)\n"
            "usage: abt <command> [args]\n"
            "\n"
            "  list                     known devices\n"
            "  scan [sec]               scan for devices (default 8 s)\n"
            "  info <mac|name>          detailed information\n"
            "  pair <mac|name>          pair + trust + connect\n"
            "  connect <mac|name>       connect\n"
            "  disconnect <mac|name>    disconnect\n"
            "  remove <mac|name> [-y]   remove (asks for confirmation)\n"
            "  pcm <mac|name> [out|in]  ALSA name for bluealsa\n",
            AR_VERSION);
}

static void upper_mac(char *s)
{
    for (; *s; s++)
        *s = (char)toupper((unsigned char)*s);
}

static void parse_devices(const char *text, BtDev *devs, int *count, int max)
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
                upper_mac(d->mac);
                snprintf(d->name, sizeof(d->name), "%s", name);
                (*count)++;
            }
        }
        p = nl ? nl + 1 : NULL;
    }
}

static int load_devices(BtDev *devs, int max)
{
    char out[65536];
    int count = 0;

    if (ar_run_timeout((char *const[]){ "bluetoothctl", "devices", NULL },
                       out, sizeof(out), 10) != 0)
        return 0;
    parse_devices(out, devs, &count, max);

    if (ar_run_timeout((char *const[]){ "bluetoothctl", "devices",
                                        "Connected", NULL },
                       out, sizeof(out), 10) == 0) {
        BtDev conn[BT_MAX];
        int nconn = 0, i, j;

        parse_devices(out, conn, &nconn, BT_MAX);
        for (i = 0; i < count; i++)
            for (j = 0; j < nconn; j++)
                if (strcmp(devs[i].mac, conn[j].mac) == 0)
                    devs[i].connected = 1;
    }
    return count;
}

static int resolve(const char *arg, char *mac, size_t cap)
{
    BtDev devs[BT_MAX];
    int n, i, match = -1, matches = 0;

    if (ar_valid_mac(arg)) {
        snprintf(mac, cap, "%s", arg);
        upper_mac(mac);
        return 0;
    }
    n = load_devices(devs, BT_MAX);
    for (i = 0; i < n; i++) {
        if (strcasecmp(devs[i].name, arg) == 0) {
            match = i;
            matches = 1;
            break;
        }
    }
    if (!matches) {
        for (i = 0; i < n; i++) {
            if (strcasestr(devs[i].name, arg)) {
                match = i;
                matches++;
            }
        }
    }
    if (matches == 1) {
        snprintf(mac, cap, "%s", devs[match].mac);
        return 0;
    }
    if (matches == 0) {
        fprintf(stderr, "device not found: %s\n", arg);
    } else {
        fprintf(stderr, "several devices match, specify the MAC:\n");
        for (i = 0; i < n; i++)
            if (strcasestr(devs[i].name, arg))
                fprintf(stderr, "  %s  %s\n", devs[i].mac, devs[i].name);
    }
    return -1;
}

static int cmd_list(void)
{
    BtDev devs[BT_MAX];
    int n = load_devices(devs, BT_MAX), i;

    if (n <= 0) {
        printf("no devices\n");
        return 0;
    }
    for (i = 0; i < n; i++)
        printf("%c %s  %s\n", devs[i].connected ? '*' : ' ',
               devs[i].mac, devs[i].name);
    return 0;
}

static int cmd_scan(int sec)
{
    char out[65536];

    if (sec < 3)
        sec = 3;
    if (sec > 60)
        sec = 60;
    printf("Scanning for %d s...\n", sec);
    fflush(stdout);
    {
        char t[16];
        snprintf(t, sizeof(t), "%d", sec);
        ar_run_timeout((char *const[]){ "bluetoothctl", "--timeout", t,
                                        "scan", "on", NULL },
                       out, sizeof(out), sec + 5);
    }
    return cmd_list();
}

static int info_has(const char *mac, const char *needle)
{
    char out[65536];

    if (ar_run_timeout((char *const[]){ "bluetoothctl", "info",
                                        (char *)mac, NULL },
                       out, sizeof(out), 5) != 0)
        return -1;
    return strstr(out, needle) ? 1 : 0;
}

static int info_connected(const char *mac)
{
    return info_has(mac, "Connected: yes");
}

/* BlueZ often updates Connected/Paired a moment after bluetoothctl exits. */
static int wait_info(const char *mac, const char *needle, int attempts,
                     useconds_t delay_us)
{
    for (int i = 0; i < attempts; i++) {
        if (info_has(mac, needle) == 1)
            return 1;
        if (i + 1 < attempts)
            usleep(delay_us);
    }
    return 0;
}

static int wait_connected(const char *mac)
{
    return wait_info(mac, "Connected: yes", 10, 200000);
}

static int wait_disconnected(const char *mac)
{
    for (int i = 0; i < 10; i++) {
        if (info_connected(mac) == 0)
            return 1;
        if (i < 9)
            usleep(200000);
    }
    return 0;
}

static void info_name(const char *mac, char *name, size_t cap)
{
    char out[65536];
    const char *p;

    name[0] = '\0';
    if (ar_run_timeout((char *const[]){ "bluetoothctl", "info",
                                        (char *)mac, NULL },
                       out, sizeof(out), 5) != 0)
        return;
    p = strstr(out, "\n\tName: ");
    if (!p)
        p = strstr(out, "Name: ");
    if (p) {
        const char *s = strchr(p, ':');
        const char *e;
        if (!s)
            return;
        s++;
        while (*s == ' ')
            s++;
        e = strchr(s, '\n');
        if (e)
            snprintf(name, cap, "%.*s", (int)(e - s), s);
        else
            snprintf(name, cap, "%s", s);
    }
}

static int connect_mac(const char *mac)
{
    char out[65536], name[AR_MAX_NAME];

    printf("Connecting %s...\n", mac);
    fflush(stdout);
    if (ar_run_timeout((char *const[]){ "bluetoothctl", "connect",
                                        (char *)mac, NULL },
                       out, sizeof(out), 22) != 0) {
        fprintf(stderr, "%s", out);
    }
    if (!wait_connected(mac)) {
        fprintf(stderr, "failed to connect %s\n%s", mac, out);
        return 1;
    }
    info_name(mac, name, sizeof(name));
    printf("Connected: %s%s%s\n", name[0] ? name : mac, name[0] ? " " : "",
           name[0] ? mac : "");
    printf("ALSA output: bluealsa:DEV=%s,PROFILE=a2dp\n", mac);
    printf("ALSA input:  bluealsa:DEV=%s,PROFILE=sco\n", mac);
    printf("Next: aroute sink add bt bluealsa:DEV=%s,PROFILE=a2dp && "
           "aroute out bt\n", mac);
    return 0;
}

static int cmd_connect(const char *arg)
{
    char mac[32];

    if (resolve(arg, mac, sizeof(mac)) < 0)
        return 1;
    return connect_mac(mac);
}

static int cmd_pair(const char *arg)
{
    char mac[32], out[65536];

    if (resolve(arg, mac, sizeof(mac)) < 0)
        return 1;

    if (info_has(mac, "Paired: yes") == 1) {
        printf("Already paired: %s\n", mac);
    } else {
        printf("Pairing %s...\n", mac);
        fflush(stdout);
        ar_run_timeout((char *const[]){ "bluetoothctl", "pair", mac, NULL },
                       out, sizeof(out), 22);
        if (!wait_info(mac, "Paired: yes", 10, 200000)) {
            fprintf(stderr, "failed to pair %s\n%s", mac, out);
            return 1;
        }
    }

    if (info_has(mac, "Trusted: yes") == 1) {
        printf("Already trusted: %s\n", mac);
    } else {
        printf("Trusting %s...\n", mac);
        fflush(stdout);
        ar_run_timeout((char *const[]){ "bluetoothctl", "trust", mac, NULL },
                       out, sizeof(out), 12);
        if (!wait_info(mac, "Trusted: yes", 5, 100000))
            fprintf(stderr, "warning: trust not confirmed for %s\n",
                    mac);
    }

    return connect_mac(mac);
}

static int cmd_disconnect(const char *arg)
{
    char mac[32], out[65536];

    if (resolve(arg, mac, sizeof(mac)) < 0)
        return 1;
    printf("Disconnecting %s...\n", mac);
    fflush(stdout);
    ar_run_timeout((char *const[]){ "bluetoothctl", "disconnect", mac,
                                    NULL },
                   out, sizeof(out), 22);
    if (!wait_disconnected(mac)) {
        fprintf(stderr, "failed to disconnect %s\n%s", mac, out);
        return 1;
    }
    printf("Disconnected: %s\n", mac);
    return 0;
}

static int cmd_remove(const char *arg, int yes)
{
    char mac[32], out[65536], name[AR_MAX_NAME];

    if (resolve(arg, mac, sizeof(mac)) < 0)
        return 1;
    info_name(mac, name, sizeof(name));
    if (!yes) {
        char answer[16];

        printf("Remove %s %s? [y/N] ", mac, name);
        fflush(stdout);
        if (!fgets(answer, sizeof(answer), stdin) ||
            (answer[0] != 'y' && answer[0] != 'Y')) {
            printf("Cancelled.\n");
            return 0;
        }
    }
    if (ar_run_timeout((char *const[]){ "bluetoothctl", "remove", mac,
                                        NULL },
                       out, sizeof(out), 22) != 0 ||
        !strstr(out, "removed")) {
        fprintf(stderr, "failed to remove %s\n%s", mac, out);
        return 1;
    }
    printf("Removed: %s\n", mac);
    return 0;
}

static int cmd_pcm(const char *arg, const char *dir)
{
    char mac[32];

    if (resolve(arg, mac, sizeof(mac)) < 0)
        return 1;
    if (strcmp(dir, "in") == 0)
        printf("bluealsa:DEV=%s,PROFILE=sco\n", mac);
    else if (strcmp(dir, "out") == 0)
        printf("bluealsa:DEV=%s,PROFILE=a2dp\n", mac);
    else {
        fprintf(stderr, "direction: out or in\n");
        return 1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    const char *cmd;

    if (argc < 2) {
        usage();
        return 1;
    }
    cmd = argv[1];
    if (strcmp(cmd, "-h") == 0 || strcmp(cmd, "--help") == 0) {
        usage();
        return 0;
    }
    if (strcmp(cmd, "list") == 0)
        return cmd_list();
    if (strcmp(cmd, "scan") == 0)
        return cmd_scan(argc > 2 ? atoi(argv[2]) : 8);
    if (strcmp(cmd, "info") == 0) {
        char mac[32], out[65536];

        if (argc < 3 || resolve(argv[2], mac, sizeof(mac)) < 0)
            return 1;
        ar_run_timeout((char *const[]){ "bluetoothctl", "info", mac, NULL },
                       out, sizeof(out), 10);
        printf("%s", out);
        return 0;
    }
    if (strcmp(cmd, "pair") == 0) {
        if (argc < 3) {
            usage();
            return 1;
        }
        return cmd_pair(argv[2]);
    }
    if (strcmp(cmd, "connect") == 0) {
        if (argc < 3) {
            usage();
            return 1;
        }
        return cmd_connect(argv[2]);
    }
    if (strcmp(cmd, "disconnect") == 0) {
        if (argc < 3) {
            usage();
            return 1;
        }
        return cmd_disconnect(argv[2]);
    }
    if (strcmp(cmd, "remove") == 0) {
        int yes = argc > 3 && strcmp(argv[3], "-y") == 0;
        if (argc < 3) {
            usage();
            return 1;
        }
        return cmd_remove(argv[2], yes);
    }
    if (strcmp(cmd, "pcm") == 0) {
        if (argc < 3) {
            usage();
            return 1;
        }
        return cmd_pcm(argv[2], argc > 3 ? argv[3] : "out");
    }
    usage();
    return 1;
}
