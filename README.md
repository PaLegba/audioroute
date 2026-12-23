# audioroute for alsa

[Russian](README.RU.md) | English

audioroute for alsa is a minimal local ALSA audio router: several sources into
one output, one source into several outputs, a virtual microphone,
input/output switching, and Bluetooth. No PipeWire, PulseAudio, or systemd.
One daemon, a CLI, a TUI, an optional X11 GUI, and a unix socket. Everything
runs as a normal user.

This guide is a step-by-step scenario you can reproduce on your machine.
For the shortest path "run one script -> open the panel -> switch", see
[USAGE_EXAMPLE.md](USAGE_EXAMPLE.md). Technical details are in
[architecture.md](architecture.md). All user-facing CLI, TUI, and GUI messages
are in English.

## Contents

1. [What you get](#1-what-you-get)
2. [Requirements](#2-requirements)
3. [Installation](#3-installation)
4. [Quick start in 5 minutes](#4-quick-start-in-5-minutes)
5. [Daily use](#5-daily-use)
6. [Latency](#6-latency)
7. [TUI](#7-tui)
8. [Bluetooth](#8-bluetooth)
9. [Who starts arouted and when](#9-who-starts-arouted-and-when)
10. [Configuration](#10-configuration)
11. [Files, paths, socket](#11-files-paths-socket)
12. [Troubleshooting](#12-troubleshooting)
13. [Limitations](#13-limitations)
14. [Verification and tests](#14-verification-and-tests)
15. [Mapping to the old prototype](#15-mapping-to-the-old-prototype)

## 1. What you get

Topology:

```
applications --> default (dmix) --> hw:Loopback,0,0
                                        |
                                  hw:Loopback,1,0
                                        |
                                  loopback_tap
                                        |
microphone --+                  +------+-------+
loopback ----+--> arouted ------+--> USB DAC
bluetooth ---+   (N:M mixer)    +--> HDMI
                                 +--> Bluetooth (bluealsa)

microphone 1 --+
microphone 2 --+--> arouted --> hw:Loopback,0,1 --> virtmic --> application
```

Components:

| file | purpose |
|---|---|
| `arouted` | daemon: owns PCMs, mixes N sources into M outputs, reopens lost devices |
| `aroute` | CLI: `devices`, `out`, `in`, `route`, `unroute`, `sink`, `latency`, `save`, `setup`, `status`, `stop` |
| `atui` | interactive terminal panel built on termbox2 |
| `agui` | optional X11 GUI (X11/XShm, no OpenGL): route graph and Bluetooth |
| `abt` | Bluetooth: `list`, `scan`, `pair`, `connect`, `disconnect`, `remove`, `pcm` |
| `scripts/alsa-*` | thin sh wrappers with the old names |
| `scripts/audioroute-start` | one entry point: checks, starts the daemon, prints devices and status |
| `USAGE_EXAMPLE.md` | first working scenario, step by step |

## 2. Requirements

- Linux with ALSA.
- `libasound` (ALSA) and `libm`.
- A C11 compiler (`cc`/`gcc`), `make`, `pkg-config` (recommended).
- The `snd-aloop` kernel module (Loopback card) and `snd-pcm-oss` (OSS PCM compatibility).
- `termbox2` - single-header, vendored in `vendor/termbox2`.
- For the optional GUI: `libX11` and `libXext` with headers. OpenGL, GLX,
  Xft, GTK/Qt are not required. Nuklear and the Roboto font are vendored in
  `vendor/nuklear`.
- For Bluetooth: `bluetoothctl` (BlueZ) and a running `bluealsa`.
- For the wrapper scripts, optionally `fzf`, `rofi`, `dmenu`,
  `notify-send`.

`picoc`, D-Bus, JSON libraries, and systemd are not needed.

Check the environment:

```sh
cc --version
pkg-config --modversion alsa
aplay -l
ls /dev/snd
```

The user must have access to `/dev/snd` (usually the `audio` group).

## 3. Installation

### Kernel modules

audioroute for alsa requires the `snd-pcm-oss` and `snd-aloop` kernel modules.
Create `/etc/modules-load.d/audioroute.conf`:

```
snd-pcm-oss
snd-aloop
```

Load them immediately without rebooting:

```sh
sudo modprobe snd-pcm-oss
sudo modprobe snd-aloop
```

`snd-aloop` provides the Loopback card used by the router. `snd-pcm-oss`
provides the OSS PCM compatibility path.

### Build

```sh
cd audioroute
make
make test
```

`make test` should print:

```
test_audio: ok
```

The GUI is a separate target so a headless build does not need X11:

```sh
make gui
sudo make install-gui   # agui + vendor/nuklear/Roboto-Regular.ttf
# without root: make install-gui PREFIX=$HOME/.local
```

Install CLI/TUI (default prefix `/usr/local`):

```sh
sudo make install
```

Without root:

```sh
make install PREFIX=$HOME/.local
```

Build settings live in `config.mk` (suckless style). For example, another
compiler:

```sh
make CC=clang
```

### Bluetooth audio (bluez-alsa)

Bluetooth audio requires BlueZ (`bluetoothctl`) and `bluealsa` from
bluez-alsa. Start `bluealsa` with the profiles you need (A2DP for playback,
HFP/HSP for a headset microphone):

```sh
bluealsa -p a2dp-sink -p a2dp-source -p hfp-hf -p hfp-ag
```

Distributions usually provide a service or launcher for `bluealsa`; use
whatever your init system offers. audioroute for alsa does not manage
Bluetooth services and does not require systemd. See [Bluetooth](#8-bluetooth)
for `abt` commands and PCM names.

## 4. Quick start in 5 minutes

### Step 1. Load Loopback

```sh
sudo modprobe snd-aloop
aplay -l | grep -i loopback
```

Expected: a `Loopback` card with playback/capture devices.

Without this card, capturing system audio will not work. Loading the module
is local and does not involve systemd. If needed, add
`modprobe snd-aloop` to your local startup (runit/openrc/.xinitrc/rc.local).

### Step 2. Install the ALSA config

```sh
aroute setup
```

What the command does:

- writes a block into `~/.asoundrc`;
- backs up an existing file;
- if the file already contains foreign `pcm.!default`, `pcm.dmix_master`,
  or `pcm.loopback_tap`, it **changes nothing** without `--force`;
- if `~/.config/alsa/asoundrc` (which ALSA loads after `~/.asoundrc`)
  contains a conflicting definition, it refuses to write and asks you to
  remove the conflict;
- follows symlinks (dotfiles are not broken);
- verifies that `loopback_tap` opens.

If you already have the prototype config (as on the test machine), run:

```sh
aroute setup --force
```

`--force` makes a backup and appends the managed block at the end. After
installation, **restart the applications** that already hold the old
`default`/dmix.

Other variants:

```sh
aroute setup --system      # /etc/asound.conf, requires root
aroute setup --no-check    # do not verify loopback_tap
```

The installed block:

- `pcm.dmix_master` - `hw:Loopback,0,0`, ipc_key 1024;
- `pcm.!default` - `plug -> dmix_master`;
- `pcm.loopback_tap` - `plug -> dsnoop` over `hw:Loopback,1,0`, ipc_key 1025;
- `pcm.virtmic` - `plug -> dsnoop` over `hw:Loopback,1,1`, ipc_key 1026;
- `pcm.monitor` - `plug -> dsnoop` over `hw:Loopback,1,2`, ipc_key 1027
  (monitoring bus for cava/recording).

The reference copy is in [config/asound.conf](config/asound.conf).

### Step 3. List devices

```sh
aroute devices
```

Example:

```
playback HDA Intel PCH - ALC887-VD Analog  (plughw:CARD=PCH,DEV=0)
capture  HDA Intel PCH - ALC887-VD Alt Analog  (plughw:CARD=PCH,DEV=2)
playback HDA NVidia - HDMI 0 [DELL U2410]  (plughw:CARD=NVidia,DEV=3)
playback HDA NVidia - HDMI 1  (plughw:CARD=NVidia,DEV=7)
playback USB Audio CODEC - USB Audio  (plughw:CARD=CODEC,DEV=0)
capture  USB Audio CODEC - USB Audio  (plughw:CARD=CODEC,DEV=0)
playback MONITOR BLUETOOTH [5C:EB:68:E2:C8:75] Bluetooth a2dp not connected  (bluealsa:DEV=5C:EB:68:E2:C8:75,PROFILE=a2dp)
...
```

On the left is the human name: card, device, and (for HDMI) monitor name.
The PCM name for `aroute` is in parentheses. Bluetooth devices are already
shown as `bluealsa:...`.

Use `plughw:CARD=...,DEV=...` names: they are more stable than card numbers.

### Step 4. Define outputs and the primary output

```sh
aroute sink add usb  plughw:CARD=CODEC,DEV=0
aroute sink add hdmi plughw:CARD=NVidia,DEV=3
aroute out usb
```

`aroute out usb`:

- creates/finds the `usb` output;
- removes the old `loopback_tap -> old primary` route;
- adds `loopback_tap -> usb`;
- makes `usb` the primary output.

Check:

```sh
aroute status
```

Expected structure:

```
Primary output: usb
Latency: 20 ms ...
Outputs:
  * usb   plughw:CARD=CODEC,DEV=0  routes:1 open  20 ms
Sources:
    loopback_tap  routes:1 open  21 ms
Routes:
    loopback_tap -> usb  +0.0 dB
```

Devices open asynchronously: right after the command the state may be
`idle`; after a fraction of a second it becomes `open`.

### Step 5. Verify application audio

```sh
speaker-test -D default -t sine -l 1
```

or any WAV:

```sh
aplay -D default /path/to/test.wav
```

If you hear it, the path `default -> dmix -> Loopback -> loopback_tap ->
arouted -> usb` works.

A no-headphones check over Loopback is described in
[section 14](#14-verification-and-tests).

## 5. Daily use

### 5.1. Switching the output

```sh
aroute out hdmi
aroute out usb
aroute out off        # stop application audio
```

`out` switches only **application audio** (`loopback_tap`). Microphone
routes stay on the old output; use `in` or `route` to move them as well.

### 5.2. Switching the input

```sh
aroute in plughw:CARD=CODEC,DEV=0
aroute in plughw:CARD=PCH,DEV=2
aroute in off
```

`in`:

- removes all non-loopback routes to the current primary output;
- adds the selected source;
- removes sources that no longer have routes;
- does not reset gain if the route already existed.

### 5.3. Several sources into one output (N:1)

```sh
aroute route plughw:CARD=PCH,DEV=2 usb -6
aroute route plughw:CARD=CODEC,DEV=0 usb -3
aroute route loopback_tap usb 0
```

Sources are summed with saturation. Each route gain is in dB, from `-60`
to `+12`.

### 5.4. One source into several outputs (1:N)

```sh
aroute out usb
aroute route loopback_tap hdmi 0
```

The same applications go to both USB and HDMI.

### 5.5. Virtual microphone (N:1 into an input)

`aroute setup` adds the `virtmic` PCM. The router can mix several inputs into
one stream that applications can read:

```sh
aroute sink add virtmic plughw:CARD=Loopback,DEV=0,SUBDEV=1
aroute route plughw:CARD=PCH,DEV=2 virtmic -3
aroute route plughw:CARD=CODEC,DEV=0 virtmic -3
```

Check:

```sh
arecord -D virtmic -f S16_LE -r 48000 -c 2 -d 5 test.wav
```

`virtmic` occupies Loopback subdevice 1. Do not use it for anything else.

### 5.6. Removing a route/output

```sh
aroute unroute loopback_tap hdmi
aroute sink del hdmi
aroute group add R3                # empty extra route
aroute group route R3 <src> <sink> # fill it manually
aroute group del R3
```

`unroute` removes one route. `sink del` removes the output and all its
routes; if it was the primary output, `primary` is cleared.

### 5.7. Saving state

```sh
aroute save
```

File: `~/.config/audioroute/router.conf` (or `$XDG_CONFIG_HOME/...`).
`arouted` loads it on the next start.

## 6. Latency

```sh
aroute latency 20    # default
aroute latency 10
aroute latency 5
aroute latency 2     # not recommended without realtime
```

`N` is the buffer **per side**: source and output. The end-to-end latency
from application to speakers is roughly:

```
dmix/dsnoop buffer in asound.conf (~21 ms by default)
  + source buffer in arouted
  + output buffer in arouted
  + card/Bluetooth latency
```

`aroute status` shows the **actual** buffer of each device, not only the
requested one.

Measured on the test machine:

| Setting | Result |
|---|---|
| 20 ms | safe default |
| 10 ms | clean |
| 5 ms | clean |
| 2 ms | clicks on a loaded machine; needs realtime |

`aroute latency` warns when the value is below 5 ms.

You can also lower application latency in `asound.conf`: change
`buffer_size 1024` to `512`. Check for clicks.

## 7. TUI

```sh
atui
```

Three panels: **INPUTS** on the left, **ROUTES** in the centre, **OUTPUTS**
on the right. Below them is the selected route's **CHAIN**:
`i# -> R# -> o#`.

`R1 [DO]` and `R2 [DI]` always exist and are never deleted: they are the
application buses. The outputs panel also has `[MON] monitor`, a separate
tap for cava/recording that does not touch DI. It is **not a route**: it
does not appear in the routes panel until you attach it to `R1` or an extra
`R#`. `R3+` are extra routes you can create and remove. `Ins`
creates an empty `R#` (e.g. `R3 0->0`); mark inputs and outputs in the side
panels and the route is assembled. `[x]` marks a device that belongs to the
selected route. The line between the panels and the chain shows the full name
of the device under the cursor.

| key | action |
|---|---|
| `Left` `Right` | move between inputs / routes / outputs panels |
| `Up` `Down` | select a row in the current panel |
| `Enter` | routes: select and jump to inputs; inputs/outputs: toggle `[x]` |
| `Ins` / `a` | create an **empty** extra route `R#`; fill it via the panels |
| `Del` / `d` | delete an extra route or remove a member |
| `+` `-` | gain of the selected input in the route +/-1 dB |
| `[` `]` | latency -5 / +5 ms |
| `Tab` | next panel |
| `s` | save config |
| `t` | next theme |
| `r` | refresh device list |
| `?` | help |
| `q` | quit |

DO/DI are never deleted; `Del` on them shows a message.
`atui` starts `arouted` itself if it is not running.

Monitoring (cava, recording) is a **tap**, not a route: `loopback_tap` reads
a copy of DO (music), `virtmic` reads DI, `monitor` is a separate mix for
cava/recording. For cava, prefer `monitor`: add `[MON]` to R1 or to an extra
route. The DO->DI loop is only for "music into voice chat".
See [USAGE_EXAMPLE.md](USAGE_EXAMPLE.md).

### 7.1. X11 GUI (no OpenGL)

```sh
make gui
bin/agui
```

`agui` is a thin client of the same unix socket as `atui`. Inputs are on the
left, routes in the centre, outputs on the right; lines show the selected
graph's edges. Devices and routes are drawn as linear rows in separate
frames; active devices (used by routes) and connected Bluetooth devices are
moved to the top of the list, inactive ones are dimmed.

- Click an input/output node for a menu: attach/detach from the selected
  route, mute, volume slider (inputs), buffer latency. Clicking `[DI]`
  opens the DI input picker directly (microphone), without selecting R2
  first.
- Hover a link to reveal a circle. The link is split by crossings into
  free pieces: for a route->output link the piece nearest the output is
  used; for an input->route link the longest piece is used. The circle is
  placed in the middle of that piece, not at a crossing. Clicking it opens
  that link's dialog with volume, latency and "break link".
- Clicking a route row only selects the active route (highlight). The
  `[~]` button next to it opens settings: inputs with volume sliders,
  latency, and "Add input/output" (a compact device picker).
- Added `R3+` routes also get a `[del]` button to delete the route. DO/DI
  cannot be deleted and show only `[~]`.
- New route: the `[+]` button in the bottom-right corner of the routes
  area; the new row is scrolled into view.
- While an empty `R#` has only one end chosen (input or output), that device
  is moved to the top and the link is drawn dashed. After the second end
  is chosen, it becomes a normal line.
- An empty `R#` is assembled in two steps: the first chosen input/output is
  remembered, the second one creates the edges.
- The **Bluetooth** tab lists devices from the shared scan and runs
  `Scan`/`Pair`/`Connect`/`Disconnect`; `abt` runs as a
  child process, so the window stays responsive.
- Toolbar buttons: `Refresh`, `Save`, `Exit`. The mouse wheel
  scrolls a column when it has more devices than fit in the window. Inputs
  and outputs use the full column height; routes reserve the bottom strip
  for `[+]`.

Dependencies are only `libX11` + `libXext` (XShm) plus the usual `libasound`
for device scanning. Rendering is software; the TUI remains the faster
fallback. Override the font with `AUDIOROUTE_FONT=/path/to/font.ttf bin/agui`.
The font is searched in `vendor/nuklear`, next to the binary
(`bin/../vendor/nuklear`), in `$PREFIX/share/audioroute`, and finally in the
system DejaVu/Roboto directories. If none is found, the GUI falls back to the
built-in ASCII font (Cyrillic shows as `?????`) and prints a warning in the
status line.

## 8. Bluetooth

Requires a running `bluealsa`, for example:

```sh
bluealsa -p a2dp-sink -p a2dp-source -p hfp-hf -p hfp-ag
```

`abt` does not manage services and does not use systemd.

```sh
abt list
abt scan 10
abt pair "MONITOR BLUETOOTH"      # pair + trust + connect
abt connect "MONITOR BLUETOOTH"
abt pcm "MONITOR BLUETOOTH" out   # bluealsa:DEV=...,PROFILE=a2dp
abt pcm "MONITOR BLUETOOTH" in    # bluealsa:DEV=...,PROFILE=sco
abt disconnect "MONITOR BLUETOOTH"
abt remove "MONITOR BLUETOOTH"    # asks for confirmation; -y skips it

After `bluetoothctl connect`, `abt connect` polls `Connected: yes` for up to
~2 seconds (10 tries, 200 ms apart), so a slow controller or BlueALSA does
not cause a false "cannot connect".
```

Output to headphones/speakers:

```sh
aroute sink add bt bluealsa:DEV=5C:EB:68:E2:C8:75,PROFILE=a2dp
aroute out bt
```

Input from a headset:

```sh
aroute in bluealsa:DEV=5C:EB:68:E2:C8:75,PROFILE=sco
```

`a2dp` is output, `sco` is input. A particular headset may support only some
profiles. If `bluealsa` is not running, `arouted` reports `error` and retries
opening every 1-2 seconds; once `bluealsa` starts, the route recovers
automatically.

## 9. Who starts arouted and when

There are three paths.

### 9.1. Autostart from clients (the main path)

Function `ar_ensure_daemon()` in `src/common.c`.

Who starts it:

- `aroute` - commands `status`, `out`, `in`, `route`, `unroute`,
  `sink add/del`, `latency`, `save`;
- `atui` - at startup (the first `fetch("status")`) and on actions if the
  daemon disappeared.

When:

- before the first command, if `ping` over the socket does not respond;
- `atui` retries about once every 10 seconds after a failure;
- `aroute ping`, `aroute stop`, `aroute devices`, `aroute setup` do **not**
  start the daemon.

How:

```c
fork();
execl("<client directory>/arouted", "arouted", NULL);
// or execlp("arouted", "arouted", NULL)
```

That is, **with no command-line arguments**. The client waits for `ping` for
up to 2 seconds. `arouted` itself double-forks + `setsid` and goes to the
background; the client waits only for the first child.

What is passed through the environment:

| Variable | Effect |
|---|---|
| `AUDIOROUTE_SOCKET` | socket path |
| `HOME`, `XDG_CONFIG_HOME` | config path `.../audioroute/router.conf` |
| `XDG_STATE_HOME`, `HOME` | log path `.../audioroute/arouted.log` |
| `AUDIOROUTE_NO_START=1` | disable autostart |

Autostart defaults:

- rate `48000`;
- latency `20` ms;
- config `~/.config/audioroute/router.conf` (or `$XDG_CONFIG_HOME/...`);
  if the file is missing, an empty graph;
- socket `$XDG_RUNTIME_DIR/audioroute.sock`, otherwise
  `~/.cache/audioroute.sock`, otherwise `/tmp/audioroute-$UID.sock`;
- log `~/.cache/arouted.log` (or
  `$XDG_STATE_HOME/audioroute/arouted.log`).

Autostart has no `-r`, `-t`, `-c`, `-s`, `-l`. Latency can be set with the
`latency N` line in the config; rate can only be changed by a manual `-r`.

Sequence for `aroute out usb`:

1. the client cannot find the daemon;
2. it starts `arouted` without flags;
3. it waits for `ping`;
4. it sends `out usb`;
5. the daemon updates the graph and replies `ok`;
6. on the next event-loop iteration `sync_graph()` opens the PCM.

So `out` may return before the device is actually open; `status`/the TUI
show `open` a fraction of a second later.

### 9.2. Manual start

```sh
arouted [-f] [-v] [-c config] [-s socket] [-l log] [-r rate] [-t latency_ms]
```

- `-f` - foreground, no double-fork;
- `-v` - verbose log;
- `-c` - config;
- `-s` - socket;
- `-l` - log;
- `-r` - rate (default 48000);
- `-t` - initial latency (default 20 ms, clamped to 2..1000).

Example:

```sh
arouted -f -v -c /tmp/router.conf -s /tmp/router.sock -t 10
```

### 9.3. Supervisor script

`scripts/alsa-watchdog`:

```sh
if AUDIOROUTE_NO_START=1 aroute ping; then
    sleep 5
else
    arouted -f
    sleep 2
fi
```

It starts `arouted -f` **with no parameters**, only when the daemon does not
respond. This is a local replacement for the old watchdog, without systemd.

## 10. Configuration

File `~/.config/audioroute/router.conf` (or `$XDG_CONFIG_HOME/...`) is
loaded at startup. The format is the same commands, one per line:

```conf
# ~/.config/audioroute/router.conf
sink usb  plughw:CARD=CODEC,DEV=0
sink hdmi plughw:CARD=NVidia,DEV=3
latency 20
out usb
route plughw:CARD=PCH,DEV=2 usb -6
```

`aroute save` rewrites the file with the current state. If you do not need a
config, do not create it: the daemon starts with an empty graph.

Override the path:

```sh
arouted -c /path/to/router.conf
```

Example: [config/router.conf.example](config/router.conf.example).

## 11. Files, paths, socket

| Item | Default path |
|---|---|
| Config | `$XDG_CONFIG_HOME/audioroute/router.conf` or `~/.config/audioroute/router.conf`, otherwise `/etc/audioroute.conf` |
| Socket | `$XDG_RUNTIME_DIR/audioroute.sock`, otherwise `~/.cache/audioroute.sock`, otherwise `/tmp/audioroute-$UID.sock` |
| Log | `$XDG_STATE_HOME/audioroute/arouted.log`, otherwise `~/.cache/arouted.log`, otherwise `/tmp/arouted-$UID.log` |
| ALSA config | `~/.asoundrc` (or `/etc/asound.conf` with `--system`) |

Overrides:

```sh
AUDIOROUTE_SOCKET=/tmp/router.sock aroute status
AUDIOROUTE_NO_START=1 aroute status
```

The socket is created with mode `0600`. The protocol is one command per
connection, response `ok`/`err` (details in
[architecture.md](architecture.md)).

## 12. Troubleshooting

```sh
aroute ping                  # check only, do not start
aroute status                # state, buffers, errors
tail -f ~/.cache/arouted.log
```

Common problems:

| Symptom | What to check |
|---|---|
| `daemon not running` | run `arouted -f -v` manually; check PATH and `AUDIOROUTE_NO_START` |
| `loopback_tap` does not open | `modprobe snd-aloop`; `aroute setup`; conflict in `~/.config/alsa/asoundrc` |
| `Device or resource busy` | the device is held by another process: `fuser /dev/snd/pcmC...`; old `alsaloop`/`arouted` |
| No application audio | applications must write to `default`; restart them after `aroute setup`; test `speaker-test -D default` |
| `error` on an output | `aroute status` prints the ALSA error after `!`; check the PCM name, `aroute devices`, and whether it is busy |
| Bluetooth `error` | is `bluealsa` running; does the headset support the profile; `abt connect` |
| `virtmic` is silent | the sink must be `plughw:CARD=Loopback,DEV=0,SUBDEV=1`; subdevice 1 must be free |
| Clicks at 2 ms | raise to 5-10 ms; realtime/less load |
| Old watchdog interferes | stop `alsa-watchdog` and `alsaloop` before `arouted` |

Useful:

```sh
ps -o pid,args -C arouted,alsaloop
fuser -v /dev/snd/pcmC0D0p
aroute devices
```

## 13. Limitations

- The internal format is fixed: S16_LE, stereo, 48 kHz. Everything else is
  converted by ALSA via `plughw:`/`plug:`.
- No ASRC/resampler: clock drift is compensated by drop/insert in the ring.
- 2 ms is unstable on a loaded machine; it needs realtime.
- `virtmic` occupies Loopback subdevice 1.
- PCM/alias names cannot contain spaces.
- One daemon per socket/user; there is no system-wide multi-user mode.
- Hardware volume is controlled via `amixer`/`alsamixer`, not the TUI.
- `bluealsa` must be running; profiles depend on the device.
- The log is not rotated.
- There is no config `reload` without a restart.
- Loading `snd-aloop` and starting the daemon at login are left to the user,
  without systemd.

## 14. Verification and tests

### Unit test

```sh
make test
# test_audio: ok
```

It tests the ring buffers (wrap, overflow, underrun) and the mixer (gain,
saturation, dB).

### End-to-end test over Loopback (no headphones)

Use a temporary `HOME` so the user config is not modified:

```sh
rm -rf /tmp/arhome && mkdir -p /tmp/arhome
HOME=/tmp/arhome aroute setup

cat >/tmp/e2e.conf <<'EOF'
sink lb plughw:CARD=Loopback,DEV=1
latency 5
out lb
EOF

HOME=/tmp/arhome arouted -f -s /tmp/e2e.sock -c /tmp/e2e.conf &
sleep 1

# application audio -> default -> loopback_tap -> arouted -> Loopback/DEV1
HOME=/tmp/arhome arecord -D plughw:CARD=Loopback,DEV=0 \
    -f S16_LE -r 48000 -c 2 -d 2 /tmp/rec.wav &
HOME=/tmp/arhome speaker-test -D default -t sine -l 1

AUDIOROUTE_SOCKET=/tmp/e2e.sock aroute stop
```

`/tmp/rec.wav` should contain sound. For a quantitative check, use `sox stat`
or Python/numpy: 440 Hz, non-zero RMS, no long zero gaps.

### Sanitizers

```sh
make clean
make CFLAGS='-std=c11 -O1 -g -Wall -Wextra -Wshadow -fsanitize=address,undefined -fno-omit-frame-pointer' \
     LDFLAGS='-fsanitize=address,undefined'
make test
```

Then restore the release build:

```sh
make clean && make -j4
```

Result for this iteration: ASan/UBSan/LSan - 0 reports, valgrind - 0
definite leaks and 0 errors.

## 15. Mapping to the old prototype

| before | now |
|---|---|
| `alsa-discover` | `aroute devices` / `scripts/alsa-discover` |
| `alsa-switcher` | `aroute out <pcm>` / `scripts/alsa-switcher` |
| `alsa-watchdog` | `arouted` itself (retry) + `scripts/alsa-watchdog` |
| `aurouter` | `atui` / `agui` / `scripts/aurouter` |
| `bt-loop-*.sh` | `abt connect <mac\|name>` + `abt pcm` |

Before the first `arouted` start, stop the old `alsa-watchdog` and
`alsaloop` if they are still running: they will share `loopback_tap`.

## Documentation

- [architecture.md](architecture.md) - detailed components, protocol,
  ALSA topology, latency, and architectural decisions.
- [USAGE_EXAMPLE.md](USAGE_EXAMPLE.md) - first working scenario.
- [README.RU.md](README.RU.md) - Russian translation.

## License

audioroute for alsa is dual-licensed:

- GNU General Public License version 3 (GPL-3.0) for general use;
- BSD 3-Clause License for the original author and separately agreed cases.

See [LICENSE](LICENSE), [LICENSE.GPL-3.0](LICENSE.GPL-3.0), and
[LICENSE.BSD-3-Clause](LICENSE.BSD-3-Clause).
