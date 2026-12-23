#include "common.h"

#include <alsa/asoundlib.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

static const char ASOUND_BLOCK[] =
    "# >>> audioroute (managed block; edit outside the markers)\n"
    "pcm.dmix_master {\n"
    "    type dmix\n"
    "    ipc_key 1024\n"
    "    ipc_perm 0666\n"
    "    slave {\n"
    "        pcm \"hw:Loopback,0,0\"\n"
    "        rate 48000\n"
    "        format S16_LE\n"
    "        period_size 256\n"
    "        buffer_size 1024\n"
    "    }\n"
    "}\n"
    "\n"
    "pcm.!default {\n"
    "    type plug\n"
    "    slave.pcm \"dmix_master\"\n"
    "}\n"
    "\n"
    "pcm.loopback_tap {\n"
    "    type plug\n"
    "    slave.pcm {\n"
    "        type dsnoop\n"
    "        ipc_key 1025\n"
    "        ipc_perm 0666\n"
    "        slave {\n"
    "            pcm \"hw:Loopback,1,0\"\n"
    "            rate 48000\n"
    "            format S16_LE\n"
    "            channels 2\n"
    "            period_size 256\n"
    "            buffer_size 1024\n"
    "        }\n"
    "    }\n"
    "}\n"
    "\n"
    "# Virtual microphone: several sources into one input.\n"
    "# The router writes to plughw:CARD=Loopback,DEV=0,SUBDEV=1,\n"
    "# applications capture from: arecord -D virtmic (or rec -D virtmic).\n"
    "pcm.virtmic {\n"
    "    type plug\n"
    "    slave.pcm {\n"
    "        type dsnoop\n"
    "        ipc_key 1026\n"
    "        ipc_perm 0666\n"
    "        slave {\n"
    "            pcm \"hw:Loopback,1,1\"\n"
    "            rate 48000\n"
    "            format S16_LE\n"
    "            channels 2\n"
    "            period_size 256\n"
    "            buffer_size 1024\n"
    "        }\n"
    "    }\n"
    "}\n"
    "\n"
    "# Monitor for cava/recording: the router writes to\n"
    "# plughw:CARD=Loopback,DEV=0,SUBDEV=2, captured as monitor.\n"
    "pcm.monitor {\n"
    "    type plug\n"
    "    slave.pcm {\n"
    "        type dsnoop\n"
    "        ipc_key 1027\n"
    "        ipc_perm 0666\n"
    "        slave {\n"
    "            pcm \"hw:Loopback,1,2\"\n"
    "            rate 48000\n"
    "            format S16_LE\n"
    "            channels 2\n"
    "            period_size 256\n"
    "            buffer_size 1024\n"
    "        }\n"
    "    }\n"
    "}\n"
    "# <<< audioroute\n";

static void usage(void)
{
    fprintf(stderr,
            "audioroute for alsa %s\n"
            "usage: aroute <command> [args]\n"
            "\n"
            "  devices                     list ALSA inputs/outputs\n"
            "  status                      router status\n"
            "  out <sink|off>              switch the primary output\n"
            "  in <source|off>             switch the input on the primary output\n"
            "  route <source> <sink> [dB]      add/change a route\n"
            "  unroute <source> <sink>         remove a route\n"
            "  sink add <name> <pcm>       give an output a name\n"
            "  sink del <name>             remove an output\n"
            "  group add|del <name>        create/remove a route group\n"
            "  group route <name> <src> <sink> [dB]\n"
            "  group unroute <name> <src> <sink>\n"
            "  latency <ms>                per-side buffer (2..1000)\n"
            "  save                        save the router config\n"
            "  setup [--system] [--force] [--no-check]\n"
            "                              install ~/.asoundrc (loopback)\n"
            "  stop                        stop the daemon\n"
            "  ping                        check the daemon\n",
            AR_VERSION);
}

static int has_space(const char *s)
{
    return strpbrk(s, " \t\r\n") != NULL;
}

static void print_reply(const char *resp)
{
    if (strncmp(resp, "ok", 2) == 0) {
        const char *m = resp + 2;
        while (*m == ' ')
            m++;
        if (*m && *m != '\n')
            printf("%s", m);
        return;
    }
    if (strncmp(resp, "err ", 4) == 0)
        fprintf(stderr, "%s", resp + 4);
    else
        fprintf(stderr, "%s", resp);
    if (!strchr(resp, '\n'))
        fputc('\n', stderr);
}

static int run_cmd(const char *fmt, ...)
{
    char cmd[AR_MAX_LINE];
    char resp[65536];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(cmd, sizeof(cmd), fmt, ap);
    va_end(ap);
    if (ar_ensure_daemon() < 0) {
        fprintf(stderr, "failed to start arouted\n");
        return -1;
    }
    ar_request(cmd, resp, sizeof(resp));
    print_reply(resp);
    return strncmp(resp, "ok", 2) == 0 ? 0 : -1;
}

static void print_status(const char *resp)
{
    const char *p = resp;
    char version[64] = "";
    char primary[AR_MAX_NAME] = "none";
    int latency = 0, period = 0, rate = 0;
    char groups[32][32];
    int ngroups = 0;
    int header = 0;

    while (*p) {
        char line[AR_MAX_LINE];
        size_t n = strcspn(p, "\n");
        snprintf(line, sizeof(line), "%.*s", (int)n, p);
        if (strncmp(line, "ok", 2) == 0) {
            /* skip */
        } else if (sscanf(line, "version %63s", version) == 1) {
            /* parsed */
        } else if (sscanf(line, "primary %127s", primary) == 1) {
            /* parsed */
        } else if (sscanf(line, "latency %d %d %d", &latency, &period,
                          &rate) == 3) {
            /* parsed */
        } else if (strncmp(line, "group ", 6) == 0 && ngroups < 32) {
            sscanf(line, "group %31s", groups[ngroups]);
            if (groups[ngroups][0])
                ngroups++;
        }
        p += n;
        if (*p == '\n')
            p++;
    }

    printf("audioroute for alsa %s\n", version);
    printf("Primary output: %s\n", primary);
    printf("Latency: %d ms (period %d frames @ %d Hz)\n", latency, period,
           rate);
    if (ngroups) {
        printf("Groups: ");
        for (int i = 0; i < ngroups; i++)
            printf("%s%s", groups[i], i + 1 < ngroups ? " " : "");
        printf("\n");
    }

    p = resp;
    while (*p) {
        char line[AR_MAX_LINE];
        size_t n = strcspn(p, "\n");
        snprintf(line, sizeof(line), "%.*s", (int)n, p);
        p += n;
        if (*p == '\n')
            p++;

        if (strncmp(line, "sink ", 5) == 0) {
            char name[AR_MAX_NAME], pcm[AR_MAX_PCM], state[16];
            int routes, buf, prim;
            if (sscanf(line, "sink %127s %255s %d %15s %d %d", name, pcm,
                       &routes, state, &buf, &prim) == 6) {
                if (!header) {
                    printf("\nOutputs:\n");
                    header = 1;
                }
                printf("  %c %-14s %-32s routes:%d %-6s %d ms\n",
                       prim ? '*' : ' ', name, pcm, routes, state, buf);
                {
                    char *bar = strstr(line, " | ");
                    if (bar)
                        printf("      ! %s\n", bar + 3);
                }
            }
        }
    }

    header = 0;
    p = resp;
    while (*p) {
        char line[AR_MAX_LINE];
        size_t n = strcspn(p, "\n");
        snprintf(line, sizeof(line), "%.*s", (int)n, p);
        p += n;
        if (*p == '\n')
            p++;

        if (strncmp(line, "source ", 7) == 0) {
            char pcm[AR_MAX_PCM], state[16];
            int routes, buf;
            if (sscanf(line, "source %255s %d %15s %d", pcm, &routes,
                       state, &buf) == 4) {
                if (!header) {
                    printf("\nSources:\n");
                    header = 1;
                }
                printf("    %-36s routes:%d %-6s %d ms\n", pcm, routes,
                       state, buf);
                {
                    char *bar = strstr(line, " | ");
                    if (bar)
                        printf("      ! %s\n", bar + 3);
                }
            }
        }
    }

    header = 0;
    p = resp;
    while (*p) {
        char line[AR_MAX_LINE];
        size_t n = strcspn(p, "\n");
        snprintf(line, sizeof(line), "%.*s", (int)n, p);
        p += n;
        if (*p == '\n')
            p++;

        if (strncmp(line, "route ", 6) == 0) {
            char src[AR_MAX_PCM], sink[AR_MAX_NAME], group[32] = "";
            float gain;
            if (sscanf(line, "route %255s %127s %f %31s", src, sink, &gain,
                       group) >= 3) {
                if (!header) {
                    printf("\nRoutes:\n");
                    header = 1;
                }
                printf("    %-36s -> %-14s %+5.1f dB%s%s%s\n", src, sink,
                       gain, group[0] ? "  [" : "", group,
                       group[0] ? "]" : "");
            }
        }
    }
}

static int run_direct(const char *cmd)
{
    char resp[65536];

    ar_request(cmd, resp, sizeof(resp));
    print_reply(resp);
    return strncmp(resp, "ok", 2) == 0 ? 0 : -1;
}

static int run_status(void)
{
    char resp[65536];

    if (ar_ensure_daemon() < 0) {
        fprintf(stderr, "failed to start arouted\n");
        return -1;
    }
    if (ar_request("status", resp, sizeof(resp)) < 0) {
        print_reply(resp);
        return -1;
    }
    print_status(resp);
    return 0;
}

/* ---------------- ALSA setup ---------------- */

static char *read_file(const char *path, size_t *len)
{
    FILE *f;
    char *buf = NULL;
    size_t cap = 0, n = 0;

    f = fopen(path, "r");
    if (!f)
        return NULL;
    for (;;) {
        size_t got;
        if (n + 4096 + 1 > cap) {
            char *nb;
            cap = cap ? cap * 2 : 8192;
            nb = realloc(buf, cap);
            if (!nb) {
                free(buf);
                fclose(f);
                return NULL;
            }
            buf = nb;
        }
        got = fread(buf + n, 1, 4096, f);
        n += got;
        if (got < 4096) {
            if (ferror(f)) {
                free(buf);
                fclose(f);
                return NULL;
            }
            break;
        }
        if (n > 4 * 1024 * 1024) {
            free(buf);
            fclose(f);
            return NULL;
        }
    }
    fclose(f);
    if (!buf) {
        buf = calloc(1, 1);
        if (!buf)
            return NULL;
    }
    buf[n] = '\0';
    *len = n;
    return buf;
}

static int write_file(const char *path, const char *data, size_t len)
{
    char tmp[PATH_MAX + 32];
    int fd;
    size_t off = 0;

    snprintf(tmp, sizeof(tmp), "%s.tmp.%u", path, (unsigned)getpid());
    fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        return -1;
    while (off < len) {
        ssize_t w = write(fd, data + off, len - off);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            close(fd);
            unlink(tmp);
            return -1;
        }
        off += (size_t)w;
    }
    if (close(fd) != 0 || rename(tmp, path) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

static void print_loopback_hint(void)
{
    FILE *f = fopen("/proc/asound/cards", "r");
    char line[256];
    int found = 0;

    if (f) {
        while (fgets(line, sizeof(line), f))
            if (strstr(line, "Loopback"))
                found = 1;
        fclose(f);
    }
    if (!found)
        fprintf(stderr,
                "WARNING: Loopback card not found. Load the module "
                "locally: modprobe snd-aloop\n");
}

static int check_loopback(void)
{
    snd_pcm_t *pcm = NULL;
    int rc = snd_pcm_open(&pcm, "loopback_tap", SND_PCM_STREAM_CAPTURE,
                          SND_PCM_NONBLOCK);

    if (rc < 0) {
        fprintf(stderr, "loopback_tap cannot be opened yet: %s\n",
                snd_strerror(rc));
        print_loopback_hint();
        return -1;
    }
    snd_pcm_close(pcm);
    printf("Check: loopback_tap opens.\n");
    return 0;
}

static int file_has_conflict(const char *path)
{
    size_t len = 0;
    char *data = read_file(path, &len);
    int conflict;

    if (!data)
        return 0;
    conflict = len > 0 && !strstr(data, "# >>> audioroute") &&
               (strstr(data, "pcm.!default") ||
                strstr(data, "pcm.dmix_master") ||
                strstr(data, "pcm.loopback_tap"));
    free(data);
    return conflict;
}

static int cmd_setup(int argc, char **argv)
{
    int system_scope = 0, no_check = 0, force = 0, i;
    char path[PATH_MAX];
    char *old;
    size_t oldlen = 0;
    const char *tag_start = "# >>> audioroute";
    const char *tag_end = "# <<< audioroute";
    char stamp[32];
    time_t t = time(NULL);
    struct tm tm;
    char *out;
    size_t outcap, olen = 0;
    int replaced = 0;

    for (i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--system") == 0)
            system_scope = 1;
        else if (strcmp(argv[i], "--no-check") == 0)
            no_check = 1;
        else if (strcmp(argv[i], "--force") == 0 || strcmp(argv[i], "-f") == 0)
            force = 1;
        else {
            fprintf(stderr, "unknown setup argument: %s\n", argv[i]);
            return -1;
        }
    }
    if (system_scope) {
        snprintf(path, sizeof(path), "/etc/asound.conf");
        if (geteuid() != 0) {
            fprintf(stderr, "--system requires root\n");
            return -1;
        }
    } else {
        const char *home = getenv("HOME");
        if (!home || !*home) {
            fprintf(stderr, "HOME is not set\n");
            return -1;
        }
        snprintf(path, sizeof(path), "%s/.asoundrc", home);
    }

    if (!system_scope) {
        const char *xdg = getenv("XDG_CONFIG_HOME");
        const char *home = getenv("HOME");
        char xdg_path[PATH_MAX];

        if (xdg && *xdg)
            snprintf(xdg_path, sizeof(xdg_path), "%s/alsa/asoundrc", xdg);
        else if (home && *home)
            snprintf(xdg_path, sizeof(xdg_path), "%s/.config/alsa/asoundrc",
                     home);
        else
            xdg_path[0] = '\0';
        if (xdg_path[0] && file_has_conflict(xdg_path)) {
            fprintf(stderr,
                    "ALSA loads %s after ~/.asoundrc and it overrides our default.\n"
                    "Remove pcm.!default/pcm.dmix_master/"
                    "pcm.loopback_tap from there manually.\n", xdg_path);
            return -1;
        }
    }
    {
        struct stat stbuf;
        if (lstat(path, &stbuf) == 0 && S_ISLNK(stbuf.st_mode)) {
            char real[PATH_MAX];
            if (!realpath(path, real)) {
                fprintf(stderr, "%s is a symlink, target not found\n",
                        path);
                return -1;
            }
            snprintf(path, sizeof(path), "%s", real);
        }
    }
    old = read_file(path, &oldlen);
    if (old && oldlen > 0) {
        int ours = strstr(old, tag_start) != NULL;
        int conflict = !ours &&
            (strstr(old, "pcm.!default") || strstr(old, "pcm.dmix_master") ||
             strstr(old, "pcm.loopback_tap"));
        if (conflict && !force) {
            fprintf(stderr,
                    "%s already contains pcm.!default/dmix_master/"
                    "loopback_tap definitions.\n"
                    "Nothing changed. Re-run with --force "
                    "(a backup will be created).\n", path);
            free(old);
            return -1;
        }
    }
    outcap = oldlen + sizeof(ASOUND_BLOCK) + 512;
    out = malloc(outcap);
    if (!out) {
        free(old);
        return -1;
    }

    if (old && oldlen > 0) {
        localtime_r(&t, &tm);
        strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &tm);
        {
            char bak[PATH_MAX + 64];
            snprintf(bak, sizeof(bak), "%s.bak.%s", path, stamp);
            if (write_file(bak, old, oldlen) == 0)
                printf("Backup: %s\n", bak);
            else
                fprintf(stderr, "failed to create backup %s\n", bak);
        }
    }

    if (old) {
        char *s = strstr(old, tag_start);
        char *e = s ? strstr(s, tag_end) : NULL;
        if (s && e) {
            size_t prefix = (size_t)(s - old);
            size_t suffix;
            e += strlen(tag_end);
            if (*e == '\n')
                e++;
            suffix = oldlen - (size_t)(e - old);
            memcpy(out, old, prefix);
            memcpy(out + prefix, e, suffix);
            olen = prefix + suffix;
            if (olen > 0 && out[olen - 1] != '\n')
                out[olen++] = '\n';
            /* keep one blank line before the block, don't grow on each run */
            if (olen > 0 && (olen == 1 || out[olen - 2] != '\n'))
                out[olen++] = '\n';
            memcpy(out + olen, ASOUND_BLOCK, sizeof(ASOUND_BLOCK) - 1);
            olen += sizeof(ASOUND_BLOCK) - 1;
            replaced = 1;
        }
    }
    if (!replaced) {
        if (old && oldlen > 0) {
            memcpy(out, old, oldlen);
            olen = oldlen;
            if (out[olen - 1] != '\n')
                out[olen++] = '\n';
            out[olen++] = '\n';
        }
        memcpy(out + olen, ASOUND_BLOCK, sizeof(ASOUND_BLOCK) - 1);
        olen += sizeof(ASOUND_BLOCK) - 1;
    }
    out[olen] = '\0';

    if (write_file(path, out, olen) < 0) {
        fprintf(stderr, "failed to write %s: %s\n", path,
                strerror(errno));
        free(out);
        free(old);
        return -1;
    }
    printf("%s: %s\n", replaced ? "audioroute block updated" : "Installed",
           path);
    if (!replaced && old && oldlen > 0)
        printf("Existing config preserved; audioroute block appended at the end "
               "and overrides pcm.!default.\n");
    free(out);
    free(old);

    if (!no_check)
        return check_loopback();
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
    if (strcmp(cmd, "-V") == 0 || strcmp(cmd, "--version") == 0) {
        printf("audioroute for alsa %s\n", AR_VERSION);
        return 0;
    }
    if (strcmp(cmd, "devices") == 0)
        return ar_print_devices(stdout) < 0 ? 1 : 0;
    if (strcmp(cmd, "setup") == 0)
        return cmd_setup(argc - 2, argv + 2) < 0 ? 1 : 0;
    if (strcmp(cmd, "status") == 0)
        return run_status() < 0 ? 1 : 0;
    if (strcmp(cmd, "ping") == 0)
        return run_direct("ping") < 0 ? 1 : 0;
    if (strcmp(cmd, "out") == 0 || strcmp(cmd, "switch") == 0) {
        if (argc < 3 || has_space(argv[2])) {
            fprintf(stderr, "usage: aroute out <sink|off>\n");
            return 1;
        }
        return run_cmd("out %s", argv[2]) < 0 ? 1 : 0;
    }
    if (strcmp(cmd, "in") == 0 || strcmp(cmd, "mic") == 0) {
        if (argc < 3 || has_space(argv[2])) {
            fprintf(stderr, "usage: aroute in <source|off>\n");
            return 1;
        }
        return run_cmd("in %s", argv[2]) < 0 ? 1 : 0;
    }
    if (strcmp(cmd, "route") == 0) {
        float gain = 0.0f;
        if (argc < 4 || has_space(argv[2]) || has_space(argv[3])) {
            fprintf(stderr,
                    "usage: aroute route <source> <sink> [dB]\n");
            return 1;
        }
        if (argc >= 5 && ar_parse_gain(argv[4], &gain) < 0) {
            fprintf(stderr, "gain: -60..+12 dB\n");
            return 1;
        }
        return run_cmd("route %s %s %.2f", argv[2], argv[3], gain) < 0 ? 1 : 0;
    }
    if (strcmp(cmd, "unroute") == 0) {
        if (argc < 4 || has_space(argv[2]) || has_space(argv[3])) {
            fprintf(stderr,
                    "usage: aroute unroute <source> <sink>\n");
            return 1;
        }
        return run_cmd("unroute %s %s", argv[2], argv[3]) < 0 ? 1 : 0;
    }
    if (strcmp(cmd, "sink") == 0) {
        if (argc == 2)
            return run_status() < 0 ? 1 : 0;
        if (argc == 5 && strcmp(argv[2], "add") == 0 &&
            !has_space(argv[3]) && !has_space(argv[4]))
            return run_cmd("sink add %s %s", argv[3], argv[4]) < 0 ? 1 : 0;
        if (argc == 4 && strcmp(argv[2], "del") == 0 &&
            !has_space(argv[3]))
            return run_cmd("sink del %s", argv[3]) < 0 ? 1 : 0;
        fprintf(stderr,
                "usage: aroute sink add <name> <pcm> | "
                "aroute sink del <name>\n");
        return 1;
    }
    if (strcmp(cmd, "group") == 0) {
        char line[AR_MAX_LINE];
        int n = 0;

        if (argc < 4) {
            fprintf(stderr,
                    "usage: aroute group add|del <name> | "
                    "group route <name> <src> <sink> [dB] | "
                    "group unroute <name> <src> <sink>\n");
            return 1;
        }
        n = snprintf(line, sizeof(line), "group");
        for (int i = 2; i < argc; i++) {
            if (has_space(argv[i])) {
                fprintf(stderr, "arguments must not contain spaces\n");
                return 1;
            }
            n += snprintf(line + n, sizeof(line) - (size_t)n, " %s",
                          argv[i]);
            if (n >= (int)sizeof(line))
                break;
        }
        return run_cmd("%s", line) < 0 ? 1 : 0;
    }
    if (strcmp(cmd, "latency") == 0) {
        if (argc < 3) {
            fprintf(stderr, "usage: aroute latency <ms>\n");
            return 1;
        }
        if (atoi(argv[2]) < 5)
            fprintf(stderr,
                    "warning: <5 ms may cause clicks; start with 5-10 ms\n");
        return run_cmd("latency %s", argv[2]) < 0 ? 1 : 0;
    }
    if (strcmp(cmd, "save") == 0)
        return run_cmd("save") < 0 ? 1 : 0;
    if (strcmp(cmd, "stop") == 0)
        return run_direct("shutdown") < 0 ? 1 : 0;

    usage();
    return 1;
}
