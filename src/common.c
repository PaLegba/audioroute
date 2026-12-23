#include "common.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int verbose;

void ar_set_verbose(int on) { verbose = on; }

static void log_prefix(void)
{
    struct timespec ts;
    struct tm tm;

    clock_gettime(CLOCK_REALTIME, &ts);
    localtime_r(&ts.tv_sec, &tm);
    fprintf(stderr, "%02d:%02d:%02d.%03ld ", tm.tm_hour, tm.tm_min,
            tm.tm_sec, ts.tv_nsec / 1000000);
}

void ar_logf(const char *fmt, ...)
{
    va_list ap;

    log_prefix();
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    fflush(stderr);
}

void ar_dbgf(const char *fmt, ...)
{
    va_list ap;

    if (!verbose)
        return;
    log_prefix();
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    fflush(stderr);
}

const char *ar_socket_path(char *buf, size_t cap)
{
    const char *env = getenv(AR_SOCKET_ENV);
    const char *run;
    const char *home;

    if (env && *env) {
        snprintf(buf, cap, "%s", env);
        return buf;
    }
    run = getenv("XDG_RUNTIME_DIR");
    if (run && *run) {
        snprintf(buf, cap, "%s/audioroute.sock", run);
        return buf;
    }
    home = getenv("HOME");
    if (home && *home) {
        snprintf(buf, cap, "%s/.cache/audioroute.sock", home);
        return buf;
    }
    snprintf(buf, cap, "/tmp/audioroute-%u.sock", (unsigned)getuid());
    return buf;
}

int ar_connect(void)
{
    struct sockaddr_un addr;
    char path[PATH_MAX];
    int fd;

    ar_socket_path(path, sizeof(path));
    if (strlen(path) >= sizeof(addr.sun_path))
        return -1;
    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, path, strlen(path) + 1);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int write_all(int fd, const char *buf, size_t len)
{
    while (len > 0) {
        ssize_t n = write(fd, buf, len);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        buf += n;
        len -= (size_t)n;
    }
    return 0;
}

int ar_request(const char *cmd, char *resp, size_t cap)
{
    int fd;
    size_t n = 0;

    if (cap == 0)
        return -1;
    resp[0] = '\0';
    fd = ar_connect();
    if (fd < 0) {
        snprintf(resp, cap, "err daemon not running");
        return -1;
    }
    if (write_all(fd, cmd, strlen(cmd)) < 0 ||
        write_all(fd, "\n", 1) < 0) {
        close(fd);
        snprintf(resp, cap, "err cannot send command");
        return -1;
    }
    shutdown(fd, SHUT_WR);
    while (n + 1 < cap) {
        ssize_t r = read(fd, resp + n, cap - n - 1);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (r == 0)
            break;
        n += (size_t)r;
    }
    resp[n] = '\0';
    close(fd);
    if (n == 0) {
        snprintf(resp, cap, "err empty response");
        return -1;
    }
    return strncmp(resp, "ok", 2) == 0 ? 0 : -1;
}

static int ping_daemon(void)
{
    char buf[128];

    return ar_request("ping", buf, sizeof(buf)) == 0;
}

int ar_ensure_daemon(void)
{
    char exe[PATH_MAX + 16];
    char self[PATH_MAX];
    char *slash;
    pid_t pid;
    int i;

    if (getenv("AUDIOROUTE_NO_START"))
        return ping_daemon() ? 0 : -1;
    if (ping_daemon())
        return 0;

    strcpy(exe, "arouted");
    if (readlink("/proc/self/exe", self, sizeof(self) - 1) > 0) {
        self[sizeof(self) - 1] = '\0';
        slash = strrchr(self, '/');
        if (slash) {
            *slash = '\0';
            snprintf(exe, sizeof(exe), "%.*s/arouted",
                     (int)(sizeof(exe) - 16), self);
            if (access(exe, X_OK) != 0)
                strcpy(exe, "arouted");
        }
    }

    pid = fork();
    if (pid < 0)
        return -1;
    if (pid == 0) {
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > 2)
                close(devnull);
        }
        setsid();
        execl(exe, "arouted", (char *)NULL);
        execlp("arouted", "arouted", (char *)NULL);
        _exit(127);
    }
    /* The child daemonizes quickly; wait for it to detach. */
    waitpid(pid, NULL, 0);
    for (i = 0; i < 100; i++) {
        if (ping_daemon())
            return 0;
        usleep(20000);
    }
    return -1;
}

char *ar_trim(char *s)
{
    char *end;

    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n')
        s++;
    end = s + strlen(s);
    while (end > s && (end[-1] == ' ' || end[-1] == '\t' ||
                       end[-1] == '\r' || end[-1] == '\n'))
        *--end = '\0';
    return s;
}

int ar_parse_gain(const char *s, float *db)
{
    char *end;
    float v;

    errno = 0;
    v = strtof(s, &end);
    if (errno || end == s || *end != '\0')
        return -1;
    if (!(v >= -60.0f && v <= 12.0f))
        return -1;
    *db = v;
    return 0;
}

int ar_valid_mac(const char *s)
{
    int i, digits = 0;

    if (strlen(s) != 17)
        return 0;
    for (i = 0; i < 17; i++) {
        if (i % 3 == 2) {
            if (s[i] != ':')
                return 0;
        } else {
            if (!((s[i] >= '0' && s[i] <= '9') ||
                  (s[i] >= 'a' && s[i] <= 'f') ||
                  (s[i] >= 'A' && s[i] <= 'F')))
                return 0;
            digits++;
        }
    }
    return digits == 12;
}

int ar_run_timeout(char *const argv[], char *out, size_t cap, int timeout_s)
{
    int pipefd[2];
    pid_t pid;
    size_t n = 0;
    int status;

    if (cap)
        out[0] = '\0';
    if (pipe(pipefd) < 0)
        return -1;
    pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return -1;
    }
    if (pid == 0) {
        int devnull = open("/dev/null", O_RDONLY);

        close(pipefd[0]);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            if (devnull > 2)
                close(devnull);
        }
        dup2(pipefd[1], STDOUT_FILENO);
        dup2(pipefd[1], STDERR_FILENO);
        if (pipefd[1] > 2)
            close(pipefd[1]);
        if (timeout_s > 0)
            alarm((unsigned)timeout_s);
        execvp(argv[0], argv);
        _exit(127);
    }
    close(pipefd[1]);
    for (;;) {
        char tmp[512];
        ssize_t r = read(pipefd[0], tmp, sizeof(tmp));
        if (r < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (r == 0)
            break;
        if (n + 1 < cap) {
            size_t take = (size_t)r;
            if (take > cap - n - 1)
                take = cap - n - 1;
            memcpy(out + n, tmp, take);
            n += take;
        }
    }
    if (cap)
        out[n] = '\0';
    close(pipefd[0]);
    if (waitpid(pid, &status, 0) < 0)
        return -1;
    if (WIFEXITED(status))
        return WEXITSTATUS(status);
    if (WIFSIGNALED(status))
        return 128 + WTERMSIG(status);
    return -1;
}

int ar_run(char *const argv[], char *out, size_t cap)
{
    return ar_run_timeout(argv, out, cap, 0);
}
