#ifndef AUDIROUTE_COMMON_H
#define AUDIROUTE_COMMON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define AR_VERSION "0.1.0"

#define AR_MAX_NAME 128
#define AR_MAX_PCM 256
#define AR_MAX_LINE 4096
#define AR_MAX_SINKS 16
#define AR_MAX_SOURCES 16
#define AR_MAX_ROUTES 64
#define AR_MAX_DEVICES 64

#ifndef AR_SOCKET_ENV
#define AR_SOCKET_ENV "AUDIOROUTE_SOCKET"
#endif

void ar_logf(const char *fmt, ...);
void ar_dbgf(const char *fmt, ...);
void ar_set_verbose(int on);

/* Socket path: $AUDIOROUTE_SOCKET, else $XDG_RUNTIME_DIR/audioroute.sock,
 * else /tmp/audioroute-$UID.sock. */
const char *ar_socket_path(char *buf, size_t cap);

/* Connect to the daemon. Returns fd or -1. */
int ar_connect(void);

/* Send one command, read the whole response. Returns 0 when the first word is
 * "ok", -1 otherwise. resp is always NUL-terminated. */
int ar_request(const char *cmd, char *resp, size_t cap);

/* Start arouted if it is not reachable. Returns 0 on success. */
int ar_ensure_daemon(void);

typedef struct {
    char pcm[AR_MAX_PCM];
    char desc[AR_MAX_PCM];
    int capture;
} ArDevice;

/* Enumerate hardware PCMs via the ALSA control API and Bluetooth devices
 * via bluetoothctl. Returns the number of devices written to out (at most
 * max), or -1 on error. */
int ar_scan_devices(ArDevice *out, int max);

/* Print playback/capture device list (used by `aroute devices`). */
int ar_print_devices(FILE *f);

/* Run argv and capture combined stdout/stderr. Returns exit status (or -1).
 * timeout_s > 0 kills the child after that many seconds (alarm). */
int ar_run(char *const argv[], char *out, size_t cap);
int ar_run_timeout(char *const argv[], char *out, size_t cap, int timeout_s);

/* Small helpers. */
char *ar_trim(char *s);
int ar_parse_gain(const char *s, float *db);
int ar_valid_mac(const char *s);

#endif
