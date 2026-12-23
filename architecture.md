# architecture.md - audioroute for alsa 0.1.0

## 1. Goal and scope

`audioroute for alsa` is a local ALSA router for a single machine/user. It
intercepts application audio through a Loopback card, mixes and distributes it
to outputs, can combine several inputs into a virtual microphone, and switch
routes on the fly. Control is via CLI, TUI, and unix socket.

Out of scope:

- PulseAudio/PipeWire, D-Bus mixer, systemd;
- network audio;
- its own resampler/ASRC (conversion is done by ALSA);
- hardware mixer (`amixer`/`alsamixer` is used);
- multi-user system service.

## 2. Overall topology

### 2.1. Application audio -> outputs

```
 application
    |  open("default")
    v
 pcm.!default  (plug)
    |
    v
 pcm.dmix_master (dmix, 48k S16 stereo)
    |
    v
 hw:Loopback,0,0  --loop-->  hw:Loopback,1,0
                                   |
                                   v
                             pcm.loopback_tap (plug->dsnoop)
                                   |  (readers other than the router are allowed)
                                   v
                              arouted
                          +-------+--------+
                          v       v        v
                       USB DAC  HDMI   Bluetooth (bluealsa)
```

The application knows nothing about the router: it writes to the usual
`default`. `dmix` allows several applications to write simultaneously.
`loopback_tap` is a `dsnoop`, so the router, cava, QEMU, etc. can connect to
one capture.

### 2.2. Sources -> one input (`virtmic`)

```
 microphone 1 -+
 microphone 2 -+-> arouted --> hw:Loopback,0,1 --loop--> hw:Loopback,1,1
 loopback   ---+                                              |
                                                              v
                                                      pcm.virtmic (dsnoop)
                                                              |
                                                              v
                                                    application: arecord -D virtmic
```

`virtmic` is an N:1 mixer on the input side. The router writes the mix to the
playback side of the second loop, and applications read the capture side
through `dsnoop`.

### 2.3. Loopback loops

The `snd-aloop` card consists of pairs:

- playback `hw:Loopback,0,N` -> capture `hw:Loopback,1,N`;
- playback `hw:Loopback,1,N` -> capture `hw:Loopback,0,N`.

In the project:

| channel | playback | capture | purpose |
|---|---|---|---|
| 0 | `hw:Loopback,0,0` | `hw:Loopback,1,0` | application audio (`loopback_tap`) |
| 1 | `hw:Loopback,0,1` | `hw:Loopback,1,1` | virtual microphone (`virtmic`) |

Subdevice 0 is occupied by `dmix`/`loopback_tap`; subdevice 1 is given to
`virtmic`. Other subdevices are free for tests.

## 3. Components

### 3.1. `arouted` - daemon

One process, one thread, one `poll()` loop. Inside:

- `Sink[]` / `Source[]` / `Route[]` graph;
- open `snd_pcm_t *` for active devices;
- rings per route;
- unix-socket listener;
- retry timers for failed devices.

#### Structures

```c
struct Route {
    int src, sink;
    float gain_db;
    int gain_q16;
    int16_t *buf;
    ArRing ring;
};

struct Source {
    char pcm[256];
    snd_pcm_t *h;
    int routes;
    int16_t *block;
    int block_cap;
    int buffer_ms;
    int64_t retry_at;
    char err[256];
};

struct Sink {
    char name[128];
    char pcm[256];
    snd_pcm_t *h;
    int routes;
    int16_t *mix;
    int mix_cap;
    int buffer_ms;
    int64_t retry_at;
    char err[256];
};
```

Limits: 16 sinks, 16 sources, 64 routes. Names contain no spaces.

#### Opening PCM

`open_one()` tries:

1. the name as is;
2. if it starts with `hw:` - `plughw:<rest>`;
3. otherwise - `plug:"<name>"`.

Then `setup_pcm()`:

- `SND_PCM_ACCESS_RW_INTERLEAVED`;
- `SND_PCM_FORMAT_S16_LE`;
- 2 channels;
- exact `st.rate` (if the device does not allow it - fallback/error);
- `period_time = latency_ms/2`, `buffer_time = latency_ms`;
- `start_threshold = 1` for playback;
- `avail_min = min(device_period, pump_frames)`;
- `snd_pcm_prepare`, for capture - `snd_pcm_start`;
- nonblocking.

The driver may choose a larger buffer/period; the actual `buffer_ms` ends up
in `status`.

#### Audio loop

```
sync_graph()                 open required PCMs, close unneeded ones
build_pollfds()              listener + PCM descriptors
poll(timeout ~ period/2)
handle_client()              if listener
pump_source(i) for all i     avail -> read -> into all route rings
pump_sink(i) for all i       avail -> mix rings -> write
sync_graph()                 again, the graph could have changed
```

`pump_source`:

1. `snd_pcm_avail_update`;
2. `chunk = min(avail, period)`;
3. `snd_pcm_readi(block, chunk)`;
4. for each route with this source - `ar_ring_write`.

`pump_sink`:

1. `snd_pcm_avail_update`;
2. `chunk = min(avail, period)`;
3. `mix = 0`;
4. for each route with this sink - `ar_ring_read(tmp, chunk)` +
   `ar_mix_add(mix, tmp, gain_q16)`;
5. `snd_pcm_writei(mix, chunk)`.

A route ring is an elastic buffer. On overflow old frames are dropped, on
underrun silence is added. This compensates for clock drift without a
resampler. Capacity: `max(8*period, rate/20)` frames (minimum ~50 ms).

#### Errors and recovery

- `snd_pcm_recover` for EPIPE/ESTRPIPE/SUSPEND; for capture - a repeated
  `start`;
- on an unrecoverable error the PCM is closed, routes remain, state
  `error`, retry after 1-2 s;
- when a source is reopened its rings are cleared;
- on a sink error its rings are cleared;
- when the last route is removed the PCM is closed and buffers are freed;
- when a sink's PCM changes its rings are cleared.

This replaces `alsa-watchdog`: there is no need to restart the process.

#### Changing latency

`aroute latency N`:

- if N matches - does nothing;
- otherwise `graph_resize`: close all PCMs, free block/mix/ring/tmp,
  recalculate `period = rate*N/2000`, `ring_cap = max(8*period, rate/20)`,
  reopen active devices.

#### Config and save

The config uses the same command language:

```conf
sink usb plughw:CARD=CODEC,DEV=0
latency 20
out usb
group add R3
group route R3 plughw:CARD=CODEC,DEV=0 aux 0
route plughw:CARD=PCH,DEV=2 usb -6
```

`save` writes atomically:

1. `mkdir -p` parent;
2. `<config>.tmp.<pid>`;
3. sinks, latency, `out`;
4. routes;
5. `rename`.

Config-line errors are logged:
`config: <line> -> <error>`.

#### Lifecycle

- by default double-fork + `setsid`;
- `-f` - foreground;
- log: `$XDG_STATE_HOME/audioroute/arouted.log` or
  `~/.cache/arouted.log`;
- socket: `$AUDIOROUTE_SOCKET` -> `$XDG_RUNTIME_DIR/audioroute.sock` ->
  `~/.cache/audioroute.sock` -> `/tmp/audioroute-$UID.sock`;
- on start it checks whether another instance is already responding on this
  socket; otherwise unlink and bind;
- `chmod 0600`;
- SIGINT/SIGTERM -> clean shutdown, unlink socket.

### 3.2. `aroute` - CLI

Commands:

```sh
aroute devices
aroute status
aroute out <output|off>
aroute in <source|off>
aroute route <source> <output> [dB]
aroute unroute <source> <output>
aroute sink add <name> <pcm>
aroute sink del <name>
aroute latency <ms>
aroute save
aroute setup [--system] [--force] [--no-check]
aroute stop
aroute ping
```

Behavior:

- `status` and mutating commands auto-start `arouted`;
- `ping`/`stop` do not;
- `out` switches **application audio** (`loopback_tap`); the old loopback
  route is removed;
- `in` switches the **input** on the current primary: removes all non-loopback
  routes to it and adds the selected one;
- `route` adds/changes gain, can mix N:1;
- `sink add` sets an alias; if the alias already exists, the PCM is updated;
- `latency` warns at <5 ms.

#### `setup`

Target is `~/.asoundrc` or `/etc/asound.conf` (`--system`).

Algorithm:

1. Check the XDG config `~/.config/alsa/asoundrc` for conflicting
   `pcm.!default`/`pcm.dmix_master`/`pcm.loopback_tap`; if present - refuse
   (ALSA reads XDG after `~/.asoundrc`).
2. If the target is a symlink, resolve `realpath` and write to the target.
3. Read the file.
4. If a marker block `# >>> audioroute ... # <<< audioroute` exists -
   cut it out and add a new block at the **end** of the file.
5. Otherwise, if there are foreign definitions from the list and no
   `--force` - refuse.
6. Otherwise - back up to `<file>.bak.<YYYYmmdd-HHMMSS>` and append the block
   to the end.
7. Write atomically (tmp + rename).
8. If not `--no-check`, open `loopback_tap`; on error - a hint about
   `snd-aloop` and possible busy state.

The block contains:

- `dmix_master` - `hw:Loopback,0,0`, ipc_key 1024;
- `pcm.!default` - plug -> `dmix_master`;
- `loopback_tap` - plug -> dsnoop `hw:Loopback,1,0`, ipc_key 1025;
- `virtmic` - plug -> dsnoop `hw:Loopback,1,1`, ipc_key 1026;
- `monitor` - plug -> dsnoop `hw:Loopback,1,2`, ipc_key 1027
  (monitoring bus for cava/recording).

### 3.3. `atui` - TUI

termbox2, three panels and a chain:

```
+--INPUTS------+ +--ROUTES--------+ +--OUTPUTS-----+
| [x] [DO] apps| | > R1 [DO] 2->2 | | [ ] [DI] apps|
| [x] i4 PCH   | |   R2 [DI] 1->1 | | [x] o5 HDMI  |
| [ ] i5 CODEC | |   R3      1->1 | | [x] o9 USB   |
+--------------+ +----------------+ +--------------+
+--CHAIN R1 [DO]----------------------------------+
|  [DO] apps -+                                   |
|  i4 PCH    -+--+-> o9 USB Audio CODEC           |
|                 +-> o5 HDMI 0 [DELL U2410]      |
+-------------------------------------------------+
```

- Inputs on the left, routes in the center, outputs on the right, chain of the
  selected route at the bottom. `[x]` - the device is part of the route.
- `Left`/`Right` - panel, `Up`/`Down` - row, `Enter` - select route /
  enable-disable element, `Ins`/`a` - new route, `Del`/`d` - delete an extra
  route or element.
- `R1 [DO]` - always-existing application audio bus; `R2 [DI]` -
  always-existing application microphone bus. They are not deleted.
- `R3+` - extra routes; these are explicit groups in the daemon (`group add`),
  can be empty, are saved in the config, and have stable names. The engine
  still stores pairwise edges, but they are tied to a group.
- `+/-` - gain of the selected input in the selected route; `[`/`]` -
  latency; `s` - save; `t` - theme; `r` - reload devices; `?` - help.
- `Ins` creates an empty `R#` in the daemon (`group add`), not a selection
  wizard: the user fills it through the panels. An empty route is saved.
- The line between the panels and the chain shows the full device name under
  the cursor. On a short terminal the chain switches to a compact line
  `i#+i# -> o#+o#` so it does not overflow the frame.
- Status updates once per second; when the daemon is unavailable, auto-start
  is attempted no more than about once per 10 s.
- Long PCM names are truncated in the panels; full names are in the
  picker/help.

### 3.3.1. `ui_model` and `agui` - shared model and X11 GUI

`src/ui_model.c` is one `status` parser and one inventory/graph builder for
the TUI and GUI. `UiModel` stores sinks/sources/edges/groups, results of
`ar_scan_devices`, and the `in[] / out[] / routes[]` representation.
`ui_model_fetch()` keeps the device list between status updates,
`ui_model_scan()` re-reads ALSA + Bluetooth, `ui_model_build()` rebuilds buses
and routes. `atui` and `agui` use only this layer, so the panels and graph do
not diverge.

`agui` is a separate optional unix-socket client (not part of `arouted`).
Stack: X11 + Xext (XShm) + nuklear software rasterizer (`x11_rawfb`), without
OpenGL/GLX/Xft. Nuklear and the Roboto font live in `vendor/nuklear`; the
font is baked into an atlas at startup and contains Cyrillic and typographic
characters. The GUI draws three columns (inputs -> routes -> outputs) and the
edges of the selected graph:

- devices and routes are linear rows inside frames; active devices
  (participating in routes) and connected Bluetooth rise to the top, inactive
  ones are dimmed. Inputs/outputs use the full column height; routes at the
  bottom leave a strip for `[+]`;
- clicking an input/output opens a menu: add/remove from the selected route,
  mute, volume slider (for input), buffer value; clicking `[DI]` immediately
  opens input selection for DI;
- a route row only selects the active route. `[~]` next to it - settings
  (inputs with sliders, latency, "Add input/output"); `R3+` have `[del]`, a
  new route is `[+]` in the lower right corner;
- links are cut by intersection points into free segments. For a
  route->output link the segment closest to the output is chosen; for an
  input->route link - the longest one. On hover a circle appears in the middle
  of the selected segment; clicking opens the link dialog (volume, latency,
  "Break link"). Only the nearest circle is shown;
- an empty `R#` is assembled through a pending set: the first selected input
  or output rises to the top and is drawn dashed, the second creates edges;
  the new route automatically scrolls into the visible area;
- the Bluetooth tab launches `abt scan/pair/connect/disconnect` through
  `fork/exec` in a child process; the window remains responsive.

Volume in the link dialog is the route input gain (as in the TUI/CLI), and
latency is global; there is no separate per-edge `src->sink` gain in the UI
model yet.

The GUI build is separate (`make gui`, install `make install-gui`), so the
headless build does not require X11. `arouted` remains without X11/nuklear.

### 3.4. `abt` - Bluetooth

Does not require libasound. Calls `bluetoothctl` via fork/exec while capturing
stdout+stderr.

Commands:

```sh
abt list
abt scan [sec]
abt info <mac|name>
abt connect <mac|name>
abt disconnect <mac|name>
abt remove <mac|name> [-y]
abt pcm <mac|name> [out|in]
```

- MAC is validated (17 characters, hex/colons), the name is resolved by exact
  match/substring;
- `connect`/`disconnect` check the actual `Connected: yes/no` through `info`;
- `pcm out` -> `bluealsa:DEV=MAC,PROFILE=a2dp`;
- `pcm in` -> `bluealsa:DEV=MAC,PROFILE=sco`;
- `remove` asks for confirmation; `-y` - without a question.

BlueALSA must be running locally (runit/openrc/manually); `abt` does not start
it and does not use systemd.

### 3.5. `common` - shared layer

- `ar_socket_path`: unified logic for the client and daemon.
- `ar_request`: connect -> write(command + `\n`) -> shutdown(WR) -> read until
  EOF. The first reply is `ok`/`err`.
- `ar_ensure_daemon`: ping; if none - fork/exec `arouted` (next to the client
  or in PATH), wait up to 2 s. `AUDIOROUTE_NO_START=1` - disable.
- `ar_scan_devices`: ALSA control API (`snd_card_next`, `snd_ctl_*`,
  `snd_pcm_info_*`) gives card ID/name, PCM id/name, and subdevice name (for
  HDMI - the monitor name from ELD). The full USB name is taken from
  `/sys/class/sound/cardN/device/../product`. Bluetooth devices are added from
  `bluetoothctl devices` as `bluealsa:DEV=...`.
  Name: `plughw:CARD=<ID>,DEV=<N>`; fallback `plughw:<card>,<dev>`.
- `ar_run`: fork/exec, pipe, capture stdout+stderr, status.
- `ar_trim`, `ar_parse_gain` (-60..+12), `ar_valid_mac`.
- Logs with timestamps, `ar_dbgf` with `-v`.

### 3.6. `audio.h` - DSP primitives

- `ArRing`: an `int16_t` array (interleaved stereo), capacity in frames,
  `r`/`count`.
- `ar_ring_write`: on overflow shifts `r`, keeps the new frames; copies in
  1-2 `memcpy` calls (wrap).
- `ar_ring_read`: reads up to `count`, fills the remainder with `memset` to 0.
- `ar_mix_add`: `dst += src * gain_q16 >> 16` on `int64`, clamp to int16.
- `ar_db_to_q16`: `10^(db/20)*65536`, clamp to [-60,+12] dB.

### 3.7. Scripts

- `alsa-discover` - `aroute devices`;
- `alsa-switcher` - fzf/rofi/dmenu/number -> `aroute out`;
- `alsa-input` - choose capture -> `aroute in`;
- `aurouter` - `exec atui`;
- `alsa-watchdog` - local supervisor: if `aroute ping` does not respond, it
  starts `arouted -f`, otherwise sleeps.

## 4. Unix-socket protocol

One request - one connection. The client writes a line, closes write; the
daemon writes a reply and closes the connection.

Success:

```
ok [message]
```

Error:

```
err <message>
```

Commands:

| command | arguments | meaning |
|---|---|---|
| `ping` | - | check |
| `status` | - | state |
| `sink add` | `<name> <pcm>` | output alias |
| `sink del` | `<name>` | remove output and its routes |
| `route` | `<source> <output> [dB]` | add/change route |
| `unroute` | `<source> <output>` | remove route |
| `out` | `<output|off>` | primary (application audio) |
| `in` | `<source|off>` | input on primary |
| `latency` | `<ms>` | per-side buffer |
| `save` | - | write config |
| `group add` | `<name>` | create empty route |
| `group del` | `<name>` | remove extra route |
| `group route` | `<name> <src> <sink> [dB]` | add/move edge to route |
| `group unroute` | `<name> <src> <sink>` | remove edge from route |
| `shutdown` | - | stop daemon |

`status` (raw socket response):

```
ok
version 0.1.0
primary usb
latency 20 480 48000
group DO
group DI
group R3
sink usb plughw:CARD=CODEC,DEV=0 2 open 20 1
sink hdmi plughw:CARD=NVidia,DEV=3 0 idle 0 0
source loopback_tap 1 open 21
source plughw:CARD=PCH,DEV=2 1 open 20
route loopback_tap usb 0.0 DO
route plughw:CARD=PCH,DEV=2 usb -6.0 DO
route plughw:CARD=CODEC,DEV=0 aux 0.0 R3
```

On a device error, ` | <ALSA text>` is added to the `sink`/`source` line.

The socket is created with permissions `0600`; another user cannot connect.
There is no authentication beyond file permissions.

## 5. Configuration

Path: `$XDG_CONFIG_HOME/audioroute/router.conf` or
`~/.config/audioroute/router.conf`. Override: `arouted -c FILE`.

Language - CLI commands:

```conf
sink builtin plughw:CARD=PCH,DEV=0
sink hdmi    plughw:CARD=NVidia,DEV=3
sink usb     plughw:CARD=CODEC,DEV=0
sink bt      bluealsa:DEV=5C:EB:68:E2:C8:75,PROFILE=a2dp
sink aux     plughw:CARD=Loopback,DEV=1
latency 20
out usb
group add R3
group route R3 plughw:CARD=CODEC,DEV=0 aux 0
route plughw:CARD=PCH,DEV=2 usb -6
```

`out` must come after the sink definition (or it will create a sink with a
name equal to the PCM). `save` writes in an order that is guaranteed to load.

## 6. Latency

Notation:

- `L` - `aroute latency` (ms), buffer **per side**;
- `P = rate * L / 2000` - frames in one pump chunk (half of `L`);
- ALSA buffer ~ `L` ms, period ~ `L/2` ms (the driver may increase them);
- route ring >= 50 ms (elastic, does not add latency until it is filled).

Full application path:

```
dmix/dsnoop buffer (asound.conf, 1024 frames ~ 21 ms at 48k)
  + loopback_tap buffer (usually 10-21 ms)
  + ring/scheduler arouted (a few ms)
  + sink buffer (L ms)
  + card/BT latency
```

`status` shows the **actual** buffer_ms of each device, not only the requested
one.

Measured on the test machine:

- 20 ms - safe, RMS/frequency without distortion;
- 10 ms - clean;
- 5 ms - clean (Loopback, sine 440 Hz);
- 2 ms - clicks; the `loopback_tap` source itself has a minimum of ~10 ms,
  plus QEMU/system load. 2 ms requires realtime and an unloaded machine.

Clock drift: a ring per route. On overflow - old frames are lost, on underrun
- silence. There is no resampling. Enough for consumer USB/HDMI/BT; studio
synchronization needs ASRC.

## 7. Data flows and scenarios

### 7.1. Start

```
aroute out usb
  -> ar_ensure_daemon (if not running)
  -> arouted:
      setup_socket
      load_config (if present)
      loop:
        sync_graph -> open loopback_tap + usb
        poll/pump
  -> out usb:
      find/add sink usb (pcm)
      remove loopback_tap -> old primary
      add loopback_tap -> usb gain 0
      primary = usb
```

### 7.2. Switching the output

`out hdmi`:

- only `loopback_tap -> old primary` is removed;
- microphone routes of the old output remain;
- `loopback_tap -> hdmi` is added;
- `primary = hdmi`.

For the microphone to move, `in <pcm>` is needed (or `route`).

### 7.3. Switching the input

`in plughw:CARD=PCH,DEV=2`:

- all routes to primary except `loopback_tap` are removed;
- the selected source is added/kept;
- sources with `routes == 0` are removed;
- the gain of an existing route is not reset.

`in off` - remove all non-loopback routes to primary.

### 7.4. N:1 and 1:N

N:1 (several sources into one output):

```sh
aroute route mic1 usb -6
aroute route mic2 usb -3
aroute route loopback_tap usb 0
```

1:N (one source to several outputs):

```sh
aroute out usb
aroute route loopback_tap hdmi 0
```

N:1 on the input:

```sh
aroute sink add virtmic plughw:CARD=Loopback,DEV=0,SUBDEV=1
aroute route mic1 virtmic -3
aroute route mic2 virtmic -3
arecord -D virtmic ...
```

### 7.5. Device loss

```
pump_sink -> EPIPE/ENODEV
  -> recover or close
  -> state=error, retry_at=now+1..2s
  -> rings of this sink cleared
  -> sync_graph tries to open again
  -> success -> state=open, err=""
```

Routes are not removed: the device may return (BT, USB).

### 7.6. Auto-start

`aroute out ...` / `atui`:

1. `ar_request("ping")`;
2. if none - fork/exec `arouted` (next to the client or from PATH);
3. wait for ping up to 2 s;
4. repeat the command.

`AUDIOROUTE_NO_START=1` disables step 2 (for watchdog/diagnostics).
`aroute ping` and `aroute stop` do not auto-start.

## 8. Security and reliability

- socket `0600`, created in runtime/cache/tmp; authentication is file
  permissions;
- commands are not passed to a shell; `abt` uses fork/exec with argv;
- MAC is validated, device names contain no spaces;
- all strings are bounded (`AR_MAX_NAME`, `AR_MAX_PCM`, `AR_MAX_LINE`);
- config and save - no shell; writes are atomic;
- `aroute setup` does not overwrite a foreign config without `--force`, makes
  a backup, follows symlinks, checks for an XDG conflict;
- ASan/UBSan/LSan and valgrind: 0 errors, 0 definite leaks;
- known limitation: the log is not rotated; during long runs rotate it
  externally.

## 9. Why this works: key decisions

1. **One daemon instead of `alsaloop` per route.** The graph lives in memory;
   switching is changing a route, not kill/exec. N:M, fan-out, and predictable
   latency appear.

2. **Loopback + dmix/dsnoop as the application boundary.** This is the only
   way without PA/PW to intercept arbitrary application audio without changing
   the applications. `dmix` gives multi-client playback, `dsnoop` gives
   multiple readers.

3. **Fixed internal format.** The router does not implement a resampler:
   `plughw`/`plug` bring everything to S16_LE/stereo/48k at the input and
   output. The engine code stays small.

4. **A ring per route, not a shared buffer.** The source is read once and
   distributed into rings; each sink consumes its own ring. This is both
   fan-out and clock decoupling.

5. **Nonblocking PCM + poll + one thread.** No mutexes or races; commands are
   processed between audio chunks; latency is determined by buffers, not
   locks.

6. **Asynchronous retry in the event loop.** A device may disappear/appear
   (USB, BT); the daemon does not crash and does not need a watchdog process.

7. **A second Loopback loop for `virtmic`.** Gives N:1 on the input without
   adding a virtual sound card and without PA/PW.

8. **Stable names `plughw:CARD=...`.** Card numbers change between boots;
   card IDs do not.

9. **Sink aliases + auto-add.** The CLI/TUI can work with short names, while
   `route`/`out` do not overwrite the PCM of an existing alias (a found defect
   was fixed).

10. **Config = CLI commands.** One parser, `save`/load are symmetric, the user
    can copy lines from the documentation.

11. **Marker block + backup in `setup`.** Automation must not break dotfiles;
    questionable configs require `--force`.

12. **Testing on a real Loopback, not just unit tests.** It caught subdevice
    pairs, the impact of an existing dmix/alsaloop, and real latency.

## 10. Limitations and future directions

- The internal format is fixed: S16_LE/stereo/48k; everything else goes
  through ALSA plugins.
- No ASRC: drift is compensated by drop/insert in the ring.
- 2 ms is unstable on a loaded machine; realtime/less load is needed.
- `virtmic` occupies subdevice 1 of the Loopback card; it cannot be used for
  other purposes.
- PCM/alias names cannot contain spaces.
- `~/.asoundrc` with a foreign `pcm.!default` requires `--force`; an XDG
  conflict must be removed manually.
- `bluealsa` must be running; profiles depend on the device.
- The log is not rotated.
- No hardware mixer in the UI (use `amixer`).
- No multi-user/system-wide mode.
- No config `reload` without restart (planned).

Future steps: automatic Loopback card detection, config validation/reload,
realtime option, BT auto-route, hardware volume, ASRC, packaging, and man
pages.

## 11. Future: virtual buses, chains, and route merging

The current engine stores pairwise `source -> sink` edges; the TUI groups
them into routes. This is enough for DO/DI and independent routes, but not
for a chain `microphone -> R1 -> bus -> R2 -> speakers`.

Proposed model:

- A **virtual bus** (`b1`, `b2`, ...) is simultaneously the output of one
  route and the input of another. It is not a physical device.
- A route can write to a physical output **or** to a bus. A bus can be the
  input of any number of downstream routes.
- Example chain: `i1 mic -> R1 -> b1 -> R2 -> o1 USB`.
- **Temporary merge**: several routes write to one bus
  (`R1 mic -> b1`, `R2 music -> b1`, `R3 b1 -> USB`), and a group/scene
  enables and disables a set of such routes.
- **Cycles are forbidden by default**. Feedback requires controlled
  latency/limiter; for the MVP it is better to reject it with a message.
- **UI**: a bus is displayed as `b#` in both the inputs and outputs panels;
  the chain is drawn as `R1 -> b1 -> R2 -> o1`; later - a separate topology
  view. `DO`/`DI` are special buses: `DO` is the application source, `DI` is
  their microphone input.
- **Implementation**: internal buses in `arouted` are preferable (buffer per
  bus, topological processing order, cycle check), rather than another
  Loopback subdevice: there are only 8 subdevices in total, and they are
  already partially occupied by `loopback_tap`/`virtmic`. An internal bus adds
  roughly one period of latency per hop.
- **Config**: `bus b1`, `route mic b1`, `route b1 usb`; `save` stores buses
  and edges. Groups/scenes: `group practice`, `group add R1 R2`, then
  `group on/off` (temporary merge).

### 7.7. Monitoring: a tap, not a route

`cava`, `arecord`, recorders, and other readers **are not routes**. They open
the capture PCM directly. The project has three standard taps:

- `loopback_tap` - a copy of DO: everything applications play to `default`.
  Cava for music reads exactly this; no route and no loop are needed.
- `virtmic` - DI: what applications read as a microphone. If you add `[DO]`
  and a microphone there, cava sees music + microphone. This is a **second
  copy of the mix**, not feedback of the output to the input. In the TUI this
  is visible in the `R2 [DI]` chain.
- `monitor` - a separate bus for cava/recording: the router writes to
  `plughw:CARD=Loopback,DEV=0,SUBDEV=2`, read back as `monitor`. Add `[MON]`
  to R1/an extra route; DI remains the clean application microphone.

The TUI shows the tap in the header (`DO ... tap loopback_tap`,
`DI ... tap virtmic`, `[MON] monitor tap`) and in the selected route line. An
external reader (cava) does not appear as `R#` because it is not in the edge
graph: it passively reads the bus.

The internal bus `b#` for route chains is the next layer (section 11).
