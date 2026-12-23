# USAGE_EXAMPLE.md - audioroute for alsa: one real scenario

This is not a reference for all features. This is one specific path:

- **one entry point:** `scripts/audioroute-start`;
- **one control panel:** `bin/atui`;
- **one result:** application audio goes to the USB DAC, the microphone is
  mixed into it, microphone volume is adjustable, state is saved.

The device names below are an example from the test machine. Yours will be
different; the startup script will show them.

## What we consider "devices" in the example

- `plughw:CARD=CODEC,DEV=0` - USB DAC/speakers (output).
- `plughw:CARD=NVidia,DEV=3` - HDMI (second output).
- `plughw:CARD=PCH,DEV=2` - built-in microphone (input).
- `plughw:CARD=Loopback,DEV=...` - service card, do not touch it.

## Step 0. Build and configure once

Open a terminal and run:

```sh
cd audioroute
make
```

Load the required modules once:

```sh
sudo modprobe snd-pcm-oss
sudo modprobe snd-aloop
```

Check that the card appeared:

```sh
aplay -l | grep -i loopback
```

There should be a line containing `Loopback`.

Now install the ALSA config once:

```sh
./bin/aroute setup
```

If the terminal said that `~/.asoundrc` already has `pcm.!default` /
`pcm.dmix_master` / `pcm.loopback_tap` (for example, from an old prototype),
run:

```sh
./bin/aroute setup --force
```

`--force` will back up the old file and append the router block to the end.
After that, **restart applications** that are already playing sound so they
pick up the new `default`.

Never repeat the setup again.

## Step 1. Start everything with one command

```sh
./scripts/audioroute-start
```

If installed via `make install`, the same command is called
`audioroute-start`.

The script itself:

1. checks that the Loopback card exists;
2. checks that the ALSA config is installed;
3. starts the `arouted` daemon;
4. asks the system for devices;
5. prints the device list and the current status.

You will see approximately this:

```
=== Devices found ===
playback HDA Intel PCH - ALC887-VD Analog  (plughw:CARD=PCH,DEV=0)
capture  HDA Intel PCH - ALC887-VD Alt Analog  (plughw:CARD=PCH,DEV=2)
playback HDA NVidia - HDMI 0 [DELL U2410]  (plughw:CARD=NVidia,DEV=3)
playback HDA NVidia - HDMI 1  (plughw:CARD=NVidia,DEV=7)
playback USB Audio CODEC - USB Audio  (plughw:CARD=CODEC,DEV=0)
capture  USB Audio CODEC - USB Audio  (plughw:CARD=CODEC,DEV=0)
playback MONITOR BLUETOOTH [5C:EB:68:E2:C8:75] Bluetooth a2dp not connected  (bluealsa:DEV=5C:EB:68:E2:C8:75,PROFILE=a2dp)
...

On the left is the human-readable name: card, device, and (for HDMI) the
monitor name. In parentheses is the ready PCM name for `aroute`. Bluetooth
devices are already shown as `bluealsa:...`.

=== Router status ===
audioroute for alsa 0.1.0
Primary output: none
Latency: 20 ms (period 480 frames @ 48000 Hz)

Controls: audioroute/bin/atui
  o - primary output, i - input, a - route, s - save, q - quit
```

`Primary output: none` is normal on first launch: no output is selected yet.
We do nothing now, just look at the list.

## Step 2. Open the panel

```sh
./bin/atui
```

The screen consists of three panels and a bottom chain:

```
 audioroute for alsa                              terminal  latency 20 ms  daemon ok
  DO: apps -> outputs (tap loopback_tap)   DI: inputs -> apps (tap virtmic)   [MON] monitor tap   [x] in route   Left/Right panel
+--INPUTS-------------+ +--ROUTES-------------+ +--OUTPUTS------------+
| [x] [DO] apps       | | > R1 [DO] 1->0      | | [ ] [DI] apps       |
| [ ] i1 Loopback PCM | |   R2 [DI] 0->1      | | [ ] [MON] monitor (cava) |
| [ ] i3 ALC887...    | |                     | | [ ] o1 Loopback PCM |
| [ ] i4 ALC887...    | |                     | | [ ] o5 HDMI 0       |
|                     | |                     | | [ ] o9 USB Audio    |
+---------------------+ +---------------------+ +---------------------+
 ROUTE  R1  [DO]  tap loopback_tap  inputs 1, outputs 0
+--CHAIN--------------------------------------------------------+
| R1  [DO]  default output                                     |
| [DO] apps                         +0.0 dB -> (no outputs; o) |
+---------------------------------------------------------------+
R1 [DO] always exists; Left/Right panels, Enter selects/toggles
```

- **INPUTS** - microphones, loopback, Bluetooth sco.
- **ROUTES** - `R1 [DO]`, `R2 [DI]` and extra `R3+`.
- **OUTPUTS** - USB, HDMI, Bluetooth a2dp, Loopback.
- **CHAIN** - the selected route: inputs -> `R#` -> outputs.
- `[x]` - the device is part of the selected route.
- `DO`/`DI` always exist; `R3+` can be created with `Ins` and deleted with
  `Del`.
- The line between the panels and the chain shows the full device name under
  the cursor (and the current route group).

Focus starts in the ROUTES panel, with `R1 [DO]` selected.

## Step 3. Connect the output to DO

Press `Right` - focus moves to OUTPUTS.

Use `Down`/`Up` to select the USB DAC row:

```
[ ] o9 USB Audio CODEC
```

Press `Enter`. The row becomes:

```
[x] o9 USB Audio CODEC
```

At the bottom the chain updates:

```
R1  [DO]  default output
[DO] apps                         +0.0 dB --+
                                            +-> o9 USB Audio CODEC
```

This means: **all application audio** (`default`) now goes to the USB DAC.
`R1 [DO]` is the always-existing application route.

Check:

```sh
speaker-test -D default -t sine -l 1
```

## Step 4. Mix the microphone into DO

Press `Left` - focus returns from OUTPUTS to ROUTES, press `Left` once more -
to INPUTS, and use `Up`/`Down` to select the built-in microphone:

```
[ ] i4 ALC887-VD Alt Analog
```

Press `Enter`:

```
[x] i4 ALC887-VD Alt Analog
```

The `R1` chain:

```
[DO] apps                         +0.0 dB --+
i4 ALC887-VD Alt Analog           +0.0 dB --+--+
                                               +-> o9 USB Audio CODEC
```

Now the microphone is audible in headphones/speakers along with the music.

## Step 5. Connect the microphone to DI

`DI` is what applications read as the "default microphone".

1. `Right` - go to ROUTES.
2. `Down` - select `R2 [DI] 0->1`.
3. `Enter` - select the route and go to inputs.
4. `Down` - select `i5 USB Audio CODEC`.
5. `Enter` - set `[x]`.

The `R2` chain:

```
i5 USB Audio CODEC                 +0.0 dB ----+
                                               +-> [DI] apps
```

Now an application that reads `virtmic`/`default` as a microphone gets this
input.

## Step 6. Adjust input volume

Focus should be in INPUTS (if not - `Left` from ROUTES). Select
`i4 ALC887-VD Alt Analog` and press `+`/`-`.

In the `R1` chain the volume of this input changes, for example:

```
i4 ALC887-VD Alt Analog           -3.0 dB --+--+
```

Volume changes **for the selected route**. If the same microphone belongs to
`R1` and `R3`, each route has its own volume.

## Step 7. Save and exit

Press `s` - at the bottom appears:

```
configuration saved: /home/.../.config/audioroute/router.conf
```

Press `q`.

## Step 8. Next launch and switching

```sh
./scripts/audioroute-start
./bin/atui
```

Everything is already selected: `R1 [DO]` with the USB output and microphone,
`R2 [DI]` with the microphone for applications.

To switch the **application output** to HDMI:

1. In ROUTES select `R1 [DO]`.
2. `Right` - go to OUTPUTS.
3. On `o9 USB Audio CODEC` press `Enter` - `[x]` is removed.
4. Select `o5 HDMI 0 [DELL U2410]`, press `Enter` - `[x]` appears.
5. `s`, then `q`.

The `R1` chain now ends at HDMI. The other routes do not change.

`R1 [DO]` and `R2 [DI]` are **never deleted**. `Del` on them only shows a
message.

## Extra route R3

`Ins` creates an **empty** route, not a device selection wizard:

1. In ROUTES press `Ins`.
2. `R3 0->0` appears; focus stays in routes.
3. `Left` - go to inputs, select `i6 USB3.0 Video`, press `Enter` (`[x]`
   appears, in the chain - `i6 -> (no outputs)`).
4. `Right` twice - to outputs, select `o1 Loopback PCM`, press `Enter`.
5. The route is assembled: `R3 1->1`, chain `i6 -> R3 -> o1`.
6. `Del` on `R3` deletes it entirely; `R1`/`R2` cannot be deleted this way.

An empty route is also saved with `s` and restored after a restart.

## Connecting cava

Cava reads one capture PCM. Important: **cava is a tap reader, not a route
participant**. Therefore it does not appear in ROUTES as `R#`, and a loop for
it is usually not needed.

In the TUI header you can now see:

```
DO:  apps -> outputs        (tap loopback_tap)
DI:  inputs -> apps         (tap virtmic)
MON: separate mix           (tap monitor)
```

`loopback_tap` is a copy of DO (what applications play). `virtmic` is DI
(what applications read as a microphone). `monitor` is a separate mix for
cava/recording that does not affect DI. Cava reads the needed tap directly,
like a normal ALSA client.

If in your experiment cava read the "default" capture and everything worked,
most likely it was `loopback_tap`/Loopback: no route was created because cava
simply read the existing DO tap.

### Variant 1: visualize only the music

Nothing needs to be changed in the router: `loopback_tap` already contains
application audio and allows multiple readers (`dsnoop`).

Create a separate cava config:

```sh
cat > ~/.config/cava/config.audioroute <<'EOF'
[general]
framerate = 60
[input]
method = alsa
source = loopback_tap
[output]
method = ncurses
EOF
cava -p ~/.config/cava/config.audioroute
```

Cava reads the config at startup: after changing `source` (to `loopback_tap`
or `monitor`) the old process must be restarted, otherwise it will keep
reading the previous PCM.

The microphone is not visible in this variant - cava looks only at the music.

### Variant 2: monitor (music + microphone) - recommended

This is a separate monitoring bus, not DI: applications continue to read
`virtmic` as a clean microphone, and cava reads `monitor`.

`pcm.monitor` is added to `~/.asoundrc` by the `aroute setup --force` command
(or by the block from `config/asound.conf`). After that, the OUTPUTS panel has
an entry:

```
[ ] [MON] monitor (cava)
```

Then in the TUI:

1. In ROUTES press `Ins` - an empty `R3` appears.
2. In INPUTS mark `[DO] apps` and the microphone (`Enter`).
3. In OUTPUTS mark `[MON] monitor (cava)` and press `Enter`.
4. The route is assembled: `[DO] + mic -> R3 -> [MON]`.

`[MON]` is an output/tap, not a separate `R#`. It is not in the ROUTES panel;
it appears in the selected route chain after being added.

Or the same in the CLI (correct sink first, otherwise `monitor` will be a
capture PCM):

```sh
aroute sink add monitor plughw:CARD=Loopback,DEV=0,SUBDEV=2
aroute group add R3
aroute group route R3 loopback_tap monitor 0
aroute group route R3 plughw:CARD=PCH,DEV=2 monitor -3
```

Cava config:

```sh
cat > ~/.config/cava/config.audioroute <<'EOF'
[general]
framerate = 60
[input]
method = alsa
source = monitor
[output]
method = ncurses
EOF
cava -p ~/.config/cava/config.audioroute
```

After changing `source`, restart cava: the config is read only at startup.

Check:

```sh
arecord -D monitor -f S16_LE -r 48000 -c 2 -d 3 /tmp/check.wav
```

`monitor` is the same kind of `dsnoop` as `virtmic`: cava, recording, and
other readers can connect simultaneously. DI is not affected.

If only application audio is needed (without the microphone), you can avoid
creating R3 and simply add `[MON]` to `R1 [DO]` - that is the "output
splitting" that was in your experiment, only now explicitly visible in the
interface.

### Variant 3: music in DI (for voice chat)

If the task is to send music to the application microphone
(Discord/Telegram), use DI. This deliberately affects `virtmic`:

```sh
aroute sink add virtmic plughw:CARD=Loopback,DEV=0,SUBDEV=1
aroute route loopback_tap virtmic 0
aroute route plughw:CARD=PCH,DEV=2 virtmic -3
```

In the TUI select `R2 [DI]` - the chain will show the copy:

```
[DO] apps -+
i4 mic    -+--> R2 [DI] --> [DI] apps
```

Cava config: `source = virtmic`.

If there is audio in the file, cava will see it too. If it is silent - check
that `virtmic` in `aroute status` is in state `open`, and that routes into it
were added.

## If something is wrong

| What you see | What to do |
|---|---|
| `Loopback card not found` | `sudo modprobe snd-aloop`, repeat `./scripts/audioroute-start` |
| `ALSA config ... is not installed` | `./bin/aroute setup` (or `--force` if an old `~/.asoundrc` exists) |
| `Primary output: none` after start | open `atui`, press `o`, select an output |
| Device `error` in status | look at the text after `!`; check whether the device is busy: `fuser -v /dev/snd/pcmC...`; stop an old `alsaloop`/`alsa-watchdog` |
| No application audio | applications must play to `default`; after `aroute setup` they need to be restarted |
| TUI does not open | run from a real terminal, `TERM` must be set; check `./bin/atui` |
| Clicks | do not set 2 ms latency; in the TUI `[`/`]` return to 5-20 ms |

## If you want a mouse: X11 GUI

```sh
make gui
./bin/agui
```

The window repeats the three panels: inputs -> routes -> outputs, and draws
link lines. Lists are linear rows inside frames; active and connected devices
are at the top. Clicking an input/output opens a menu (add/remove, mute,
volume, latency). A route row selects the active route; `[~]` - settings
(there is also a compact device list), `[del]` on added `R3+` - delete, `[+]`
in the lower right corner - new route. While an empty R# has only an input or
only an output selected, it is shown dashed; after the second selection - with
a normal line. When hovering over a link, a circle appears in the middle of a
segment free of intersections: for an output - the one closest to the outputs
list, for an input - the longest one. Clicking the circle opens the link
dialog (volume, latency, break). The **Bluetooth** tab can
`scan/pair/connect/disconnect` via `abt` in the background. OpenGL is not
needed: only X11/Xext (XShm).

An empty `R3` is assembled in two clicks: first select an input or output - it
is remembered, then the second one, and the route appears in the daemon.
Everything else is done the same way as in the TUI; state is shared.

## If you do not need the TUI

The same actions in three commands:

```sh
./bin/aroute out plughw:CARD=CODEC,DEV=0
./bin/aroute in plughw:CARD=PCH,DEV=2
./bin/aroute route plughw:CARD=PCH,DEV=2 plughw:CARD=CODEC,DEV=0 -3
./bin/aroute save
```

But the main scenario is the startup script + `atui`.

## What next

Once this scenario works, you can add:

- a second output/mixing: `a` in the TUI or `aroute route`;
- virtual microphone: `virtmic` (see `README.RU.md`);
- Bluetooth: `abt connect`, then `aroute sink add bt ...` (see
  `README.RU.md`);
- latency: `[`/`]` in the TUI.

Full reference - [README.RU.md](README.RU.md). This file is only the first
working scenario.
