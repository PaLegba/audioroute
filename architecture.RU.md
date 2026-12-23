# architecture.RU.md - audioroute for alsa 0.1.0

## 1. Задача и границы

`audioroute for alsa` - локальный ALSA-роутер для одной машины/пользователя. Он
перехватывает звук приложений через Loopback-карту, смешивает и раздаёт его
по выходам, умеет собирать несколько входов в виртуальный микрофон и
переключать маршруты на лету. Управление - CLI, TUI и unix-socket.

Не входит в границы:

- PulseAudio/PipeWire, D-Bus-микшер, systemd;
- сетевой звук;
- собственный ресемплер/ASRC (конверсию делает ALSA);
- аппаратный микшер (используется `amixer`/`alsamixer`);
- многопользовательский системный сервис.

## 2. Общая топология

### 2.1. Звук приложений -> выходы

```
 приложение
    |  open("default")
    v
 pcm.!default  (plug)
    |
    v
 pcm.dmix_master (dmix, 48k S16 stereo)
    |
    v
 hw:Loopback,0,0  --петля-->  hw:Loopback,1,0
                                   |
                                   v
                             pcm.loopback_tap (plug->dsnoop)
                                   |  (может читать не только роутер)
                                   v
                              arouted
                          +-------+--------+
                          v       v        v
                       USB DAC  HDMI   Bluetooth (bluealsa)
```

Приложение ничего не знает о роутере: оно пишет в обычный `default`.
`dmix` позволяет нескольким приложениям писать одновременно.
`loopback_tap` - `dsnoop`, поэтому к одному захвату могут подключаться
роутер, cava, QEMU и т.п.

### 2.2. Источники -> один вход (`virtmic`)

```
 микрофон 1 -+
 микрофон 2 -+-> arouted -> hw:Loopback,0,1 --петля--> hw:Loopback,1,1
 loopback ---+                                              |
                                                            v
                                                     pcm.virtmic (dsnoop)
                                                            |
                                                            v
                                                   приложение: arecord -D virtmic
```

`virtmic` - это N:1-микшер на входе. Роутер пишет смесь в playback-сторону
второй петли, приложения читают capture-сторону через `dsnoop`.

### 2.3. Петли Loopback

Карта `snd-aloop` представляет собой пары:

- playback `hw:Loopback,0,N` -> capture `hw:Loopback,1,N`;
- playback `hw:Loopback,1,N` -> capture `hw:Loopback,0,N`.

В проекте:

| канал | playback | capture | назначение |
|---|---|---|---|
| 0 | `hw:Loopback,0,0` | `hw:Loopback,1,0` | звук приложений (`loopback_tap`) |
| 1 | `hw:Loopback,0,1` | `hw:Loopback,1,1` | виртуальный микрофон (`virtmic`) |

Subdevice 0 занят `dmix`/`loopback_tap`; subdevice 1 отдан `virtmic`.
Другие subdevice-ы свободны для тестов.

## 3. Компоненты

### 3.1. `arouted` - демон

Один процесс, один поток, один `poll()`-цикл. Внутри:

- граф `Sink[]` / `Source[]` / `Route[]`;
- открытые `snd_pcm_t *` для активных устройств;
- кольца на каждый маршрут;
- unix-socket listener;
- таймеры retry для упавших устройств.

#### Структуры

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

Лимиты: 16 sink, 16 source, 64 route. Имена - без пробелов.

#### Открытие PCM

`open_one()` пробует:

1. имя как есть;
2. если начинается с `hw:` - `plughw:<остаток>`;
3. иначе - `plug:"<имя>"`.

Затем `setup_pcm()`:

- `SND_PCM_ACCESS_RW_INTERLEAVED`;
- `SND_PCM_FORMAT_S16_LE`;
- 2 канала;
- точный `st.rate` (если устройство не даёт - fallback/ошибка);
- `period_time = latency_ms/2`, `buffer_time = latency_ms`;
- `start_threshold = 1` для playback;
- `avail_min = min(device_period, pump_frames)`;
- `snd_pcm_prepare`, для capture - `snd_pcm_start`;
- nonblocking.

Драйвер может выбрать больший buffer/period; фактический `buffer_ms`
попадает в `status`.

#### Аудио-цикл

```
sync_graph()                 открыть нужные PCM, закрыть лишние
build_pollfds()              listener + PCM-дескрипторы
poll(timeout ~ period/2)
handle_client()              если listener
pump_source(i) для всех i    avail -> read -> во все кольца маршрутов
pump_sink(i) для всех i      avail -> mix колец -> write
sync_graph()                 повторно, граф мог измениться
```

`pump_source`:

1. `snd_pcm_avail_update`;
2. `chunk = min(avail, period)`;
3. `snd_pcm_readi(block, chunk)`;
4. для каждого маршрута с этим источником - `ar_ring_write`.

`pump_sink`:

1. `snd_pcm_avail_update`;
2. `chunk = min(avail, period)`;
3. `mix = 0`;
4. для каждого маршрута с этим sink - `ar_ring_read(tmp, chunk)` +
   `ar_mix_add(mix, tmp, gain_q16)`;
5. `snd_pcm_writei(mix, chunk)`.

Кольцо маршрута - эластичный буфер. При переполнении выбрасываются старые
кадры, при недоборе добавляется тишина. Это компенсирует дрейф часов без
ресемплера. Ёмкость: `max(8*period, rate/20)` кадров (минимум ~50 мс).

#### Ошибки и восстановление

- `snd_pcm_recover` для EPIPE/ESTRPIPE/SUSPEND; для capture -
  повторный `start`;
- при неустранимой ошибке PCM закрывается, маршруты остаются, состояние
  `error`, retry через 1-2 с;
- при повторном открытии кольца источника очищаются;
- при ошибке sink его кольца очищаются;
- при удалении последнего маршрута PCM закрывается, буферы освобождаются;
- при смене PCM sink его кольца очищаются.

Это заменяет `alsa-watchdog`: не нужно перезапускать процесс.

#### Смена latency

`aroute latency N`:

- если N совпадает - ничего не делает;
- иначе `graph_resize`: закрыть все PCM, освободить block/mix/ring/tmp,
  пересчитать `period = rate*N/2000`, `ring_cap = max(8*period, rate/20)`,
  переоткрыть активные устройства.

#### Конфиг и save

Конфиг - тот же язык команд:

```conf
sink usb plughw:CARD=CODEC,DEV=0
latency 20
out usb
group add R3
group route R3 plughw:CARD=CODEC,DEV=0 aux 0
route plughw:CARD=PCH,DEV=2 usb -6
```

`save` пишет атомарно:

1. `mkdir -p` родителя;
2. `<config>.tmp.<pid>`;
3. sink-и, latency, `out`;
4. маршруты;
5. `rename`.

Ошибки строк конфига логируются:
`config: <строка> -> <ошибка>`.

#### Lifecycle

- по умолчанию double-fork + `setsid`;
- `-f` - foreground;
- лог: `$XDG_STATE_HOME/audioroute/arouted.log` или
  `~/.cache/arouted.log`;
- сокет: `$AUDIOROUTE_SOCKET` -> `$XDG_RUNTIME_DIR/audioroute.sock` ->
  `~/.cache/audioroute.sock` -> `/tmp/audioroute-$UID.sock`;
- при старте проверяет, не отвечает ли уже другой экземпляр на этот сокет;
  иначе unlink и bind;
- `chmod 0600`;
- SIGINT/SIGTERM -> корректное закрытие, unlink сокета.

### 3.2. `aroute` - CLI

Команды:

```sh
aroute devices
aroute status
aroute out <выход|off>
aroute in <источник|off>
aroute route <источник> <выход> [дБ]
aroute unroute <источник> <выход>
aroute sink add <имя> <pcm>
aroute sink del <имя>
aroute latency <мс>
aroute save
aroute setup [--system] [--force] [--no-check]
aroute stop
aroute ping
```

Поведение:

- `status` и мутирующие команды автостартуют `arouted`;
- `ping`/`stop` - нет;
- `out` переключает **звук приложений** (`loopback_tap`); старый
  loopback-маршрут удаляется;
- `in` переключает **вход** на текущем primary: удаляет все не-loopback
  маршруты к нему и добавляет выбранный;
- `route` добавляет/меняет gain, может микшировать N:1;
- `sink add` задаёт алиас; если алиас уже существует, PCM обновляется;
- `latency` предупреждает при <5 мс.

#### `setup`

Цель - `~/.asoundrc` или `/etc/asound.conf` (`--system`).

Алгоритм:

1. Проверить XDG-конфиг `~/.config/alsa/asoundrc` на конфликтующие
   `pcm.!default`/`pcm.dmix_master`/`pcm.loopback_tap`; если есть - отказ
   (ALSA читает XDG после `~/.asoundrc`).
2. Если цель - симлинк, разрешить `realpath` и писать в цель.
3. Прочитать файл.
4. Если есть маркерный блок `# >>> audioroute ... # <<< audioroute` -
   вырезать его и добавить новый блок в **конец** файла.
5. Иначе, если есть чужие определения из списка и нет `--force` - отказ.
6. Иначе - бэкап `<файл>.bak.<YYYYmmdd-HHMMSS>` и добавление блока в
   конец.
7. Записать атомарно (tmp + rename).
8. Если не `--no-check`, открыть `loopback_tap`; при ошибке - подсказка
   про `snd-aloop` и возможную занятость.

Блок содержит:

- `dmix_master` - `hw:Loopback,0,0`, ipc_key 1024;
- `pcm.!default` - plug -> `dmix_master`;
- `loopback_tap` - plug -> dsnoop `hw:Loopback,1,0`, ipc_key 1025;
- `virtmic` - plug -> dsnoop `hw:Loopback,1,1`, ipc_key 1026;
- `monitor` - plug -> dsnoop `hw:Loopback,1,2`, ipc_key 1027
  (шина мониторинга для cava/записи).

### 3.3. `atui` - TUI

termbox2, три панели и цепочка:

```
+-INPUTS-----++-ROUTES------++-OUTPUTS-----+
|[x] [DO] apps||> R1 [DO] 2->2 ||[ ] [DI] apps|
|[x] i4 PCH  ||  R2 [DI] 1->1 ||[x] o5 HDMI  |
|[ ] i5 CODEC||  R3      1->1 ||[x] o9 USB   |
+-------------++---------------++-------------+
+-CHAIN R1 [DO]-----------------------------+
| [DO] apps -+                              |
| i4 PCH    -+--+-> o9 USB Audio CODEC      |
|               +-> o5 HDMI 0 [DELL U2410]  |
+-------------------------------------------+
```

- Слева входы, в центре маршруты, справа выходы, снизу цепочка выбранного
  маршрута. `[x]` - устройство входит в маршрут.
- `Left/Right` - панель, `Up/Down` - строка, `Enter` - выбрать маршрут / включить-
  выключить элемент, `Ins`/`a` - новый маршрут, `Del`/`d` - удалить
  дополнительный маршрут или элемент.
- `R1 [DO]` - всегда существующая шина звука приложений; `R2 [DI]` - всегда
  существующая шина микрофона приложений. Они не удаляются.
- `R3+` - дополнительные маршруты; это явные группы в демоне (`group add`),
  могут быть пустыми, сохраняются в конфиге и имеют стабильные имена.
  Движок по-прежнему хранит попарные рёбра, но они привязаны к группе.
- `+/-` - gain выбранного входа в выбранном маршруте; `[ ]` - latency;
  `s` - save; `t` - тема; `r` - перечитать устройства; `?` - помощь. Интерфейс TUI - на английском.
- `Ins` создаёт пустой `R#` в демоне (`group add`), а не мастер выбора:
  пользователь заполняет его через панели. Пустой маршрут сохраняется.
- Строка между панелями и цепочкой показывает полное имя устройства под
  курсором. На низком терминале цепочка переходит в компактную строку
  `i#+i# -> o#+o#`, чтобы не выходить за рамку.
- Статус обновляется раз в секунду; при недоступном демоне автостарт
  пробуется не чаще ~раза в 10 с.
- В панелях длинные PCM сокращаются; полные имена - в picker/help.

### 3.3.1. `ui_model` и `agui` - общая модель и X11 GUI

`src/ui_model.c` - один парсер `status` и одна сборка инвентаря/графа для
TUI и GUI. `UiModel` хранит sinks/sources/edges/groups, результаты
`ar_scan_devices` и представление `in[] / out[] / routes[]`.
`ui_model_fetch()` сохраняет список устройств между обновлениями статуса,
`ui_model_scan()` перечитывает ALSA + Bluetooth, `ui_model_build()`
пересобирает шины и маршруты. `atui` и `agui` используют только этот
слой, поэтому панели и граф не расходятся.

`agui` - отдельный optional-клиент unix-socket (не часть `arouted`).
Стек: X11 + Xext (XShm) + программный растеризатор nuklear
(`x11_rawfb`), без OpenGL/GLX/Xft. Nuklear и шрифт Roboto лежат в
`vendor/nuklear`; шрифт запекается в атлас при старте и содержит
кириллицу и типографские знаки. GUI рисует три колонки (входы -> маршруты -> выходы) и рёбра выбранного
графа:

- устройства и маршруты - линейные строки в рамках; активные устройства
  (участвующие в маршрутах) и connected Bluetooth поднимаются наверх,
  неактивные приглушены. Входы/выходы используют всю высоту колонки, у
  маршрутов внизу оставлена полоска под `[+]`;
- клик по входу/выходу открывает меню: добавить/убрать из выбранного
  маршрута, заглушить, ползунок громкости (для входа), значение буфера;
  клик по `[DI]` сразу открывает выбор входа для DI;
- строка маршрута только выбирает активный маршрут. `[~]` рядом -
  настройки (входы с ползунками, задержка, "Добавить вход/выход");
  у `R3+` есть `[del]`, новый маршрут - `[+]` в правом нижнем углу;
- связи режутся точками пересечения на свободные отрезки. Для
  маршрут->выход выбирается отрезок, ближайший к выходу; для
  вход->маршрут - самый длинный. По hover в середине выбранного отрезка
  появляется кружок; клик открывает диалог связи (громкость, задержка,
  "Break link"). Показывается только ближайший кружок;
- пустой `R#` собирается через pending-набор: первый выбранный вход или
  выход поднимается наверх и рисуется пунктиром, второй создаёт рёбра;
  новый маршрут автоматически прокручивается в видимую область;
- вкладка Bluetooth запускает `abt scan/pair/connect/disconnect` через
  `fork/exec` в дочернем процессе; окно остаётся отзывчивым.

Громкость в диалоге связи - это gain входа маршрута (как в TUI/CLI), а
задержка - глобальная; отдельного gain на конкретное ребро `src->sink` в
UI-модели пока нет.

Сборка GUI отдельная (`make gui`, установка `make install-gui`), чтобы
headless-сборка не требовала X11. `arouted` остаётся без X11/nuklear.

### 3.4. `abt` - Bluetooth

Не требует libasound. Вызывает `bluetoothctl` через fork/exec с захватом
stdout+stderr.

Команды:

```sh
abt list
abt scan [сек]
abt info <mac|имя>
abt connect <mac|имя>
abt disconnect <mac|имя>
abt remove <mac|имя> [-y]
abt pcm <mac|имя> [out|in]
```

- MAC валидируется (17 символов, hex/двоеточия), имя разрешается по
  точному совпадению/подстроке;
- `connect`/`disconnect` проверяют фактическое `Connected: yes/no`
  через `info`;
- `pcm out` -> `bluealsa:DEV=MAC,PROFILE=a2dp`;
- `pcm in` -> `bluealsa:DEV=MAC,PROFILE=sco`;
- `remove` спрашивает подтверждение; `-y` - без вопроса.

BlueALSA должен быть запущен локально (runit/openrc/вручную); `abt` его не
поднимает и systemd не использует.

### 3.5. `common` - общий слой

- `ar_socket_path`: единая логика для клиента и демона.
- `ar_request`: connect -> write(command + `\n`) -> shutdown(WR) -> read до
  EOF. Первый ответ `ok`/`err`.
- `ar_ensure_daemon`: ping; если нет - fork/exec `arouted` (рядом с
  клиентом или в PATH), ожидание до 2 с. `AUDIOROUTE_NO_START=1` - запрет.
- `ar_scan_devices`: ALSA control API (`snd_card_next`, `snd_ctl_*`,
  `snd_pcm_info_*`) даёт card ID/name, PCM id/name и subdevice name
  (для HDMI - имя монитора из ELD). Полное USB-имя берётся из
  `/sys/class/sound/cardN/device/../product`. Bluetooth-устройства
  добавляются из `bluetoothctl devices` как `bluealsa:DEV=...`.
  Имя: `plughw:CARD=<ID>,DEV=<N>`; fallback `plughw:<card>,<dev>`.
- `ar_run`: fork/exec, pipe, захват stdout+stderr, статус.
- `ar_trim`, `ar_parse_gain` (-60..+12), `ar_valid_mac`.
- Логи с timestamp, `ar_dbgf` при `-v`.

### 3.6. `audio.h` - DSP-примитивы

- `ArRing`: массив `int16_t` (interleaved stereo), ёмкость в кадрах,
  `r`/`count`.
- `ar_ring_write`: при переполнении сдвигает `r`, сохраняет новые кадры;
  копирует в 1-2 `memcpy` (wrap).
- `ar_ring_read`: читает до `count`, остаток `memset` в 0.
- `ar_mix_add`: `dst += src * gain_q16 >> 16` на `int64`, clamp в int16.
- `ar_db_to_q16`: `10^(db/20)*65536`, clamp [-60,+12] дБ.

### 3.7. Скрипты

- `alsa-discover` - `aroute devices`;
- `alsa-switcher` - fzf/rofi/dmenu/номер -> `aroute out`;
- `alsa-input` - выбор capture -> `aroute in`;
- `aurouter` - `exec atui`;
- `alsa-watchdog` - локальный супервизор: если `aroute ping` не отвечает,
  запускает `arouted -f`, иначе спит.

## 4. Протокол unix-socket

Один запрос - одно соединение. Клиент пишет строку, закрывает write;
демон пишет ответ и закрывает соединение.

Успех:

```
ok [сообщение]
```

Ошибка:

```
err <сообщение>
```

Команды:

| команда | аргументы | смысл |
|---|---|---|
| `ping` | - | проверка |
| `status` | - | состояние |
| `sink add` | `<имя> <pcm>` | алиас выхода |
| `sink del` | `<имя>` | удалить выход и его маршруты |
| `route` | `<источник> <выход> [дБ]` | добавить/изменить маршрут |
| `unroute` | `<источник> <выход>` | удалить маршрут |
| `out` | `<выход|off>` | primary (звук приложений) |
| `in` | `<источник|off>` | вход на primary |
| `latency` | `<мс>` | буфер на сторону |
| `save` | - | записать конфиг |
| `group add` | `<имя>` | создать пустой маршрут |
| `group del` | `<имя>` | удалить дополнительный маршрут |
| `group route` | `<имя> <src> <sink> [дБ]` | добавить/переместить ребро в маршрут |
| `group unroute` | `<имя> <src> <sink>` | убрать ребро из маршрута |
| `shutdown` | - | остановить демон |

`status`:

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

При ошибке устройства в строку `sink`/`source` добавляется
` | <текст ALSA>`.

Сокет создаётся с правами `0600`; другой пользователь подключиться не
может. Аутентификации сверх прав файла нет.

## 5. Конфигурация

Путь: `$XDG_CONFIG_HOME/audioroute/router.conf` или
`~/.config/audioroute/router.conf`. Переопределение: `arouted -c FILE`.

Язык - команды CLI:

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

`out` должен идти после определения sink-а (или создаст sink с именем,
равным PCM). `save` пишет в порядке, который гарантированно загружается.

## 6. Задержка

Обозначения:

- `L` - `aroute latency` (мс), буфер **на сторону**;
- `P = rate * L / 2000` - кадров в одном pump-чанке (половина `L`);
- ALSA buffer ~ `L` мс, period ~ `L/2` мс (драйвер может увеличить);
- ring маршрута >= 50 мс (эластичный, не добавляет задержку, пока не
  заполнен).

Полный путь приложения:

```
dmix/dsnoop buffer (asound.conf, 1024 кадра ~ 21 мс при 48k)
  + loopback_tap buffer (обычно 10-21 мс)
  + ring/планировщик arouted (несколько мс)
  + sink buffer (L мс)
  + задержка карты/BT
```

`status` показывает **фактический** buffer_ms каждого устройства, а не
только запрошенный.

Измерено на тестовой машине:

- 20 мс - безопасно, RMS/частота без искажений;
- 10 мс - чисто;
- 5 мс - чисто (Loopback, sine 440 Гц);
- 2 мс - щелчки; источник `loopback_tap` сам имеет минимум ~10 мс,
  плюс нагрузка QEMU/системы. Для 2 мс нужен realtime и разгруженная
  машина.

Дрейф часов: кольцо на маршрут. При переполнении - потеря старых кадров,
при недоборе - тишина. Ресемплирования нет. Для бытовых USB/HDMI/BT
достаточно; для студийной синхронизации нужен ASRC.

## 7. Потоки данных и сценарии

### 7.1. Старт

```
aroute out usb
  -> ar_ensure_daemon (если нет)
  -> arouted:
      setup_socket
      load_config (если есть)
      loop:
        sync_graph -> open loopback_tap + usb
        poll/pump
  -> out usb:
      find/add sink usb (pcm)
      remove loopback_tap -> старый primary
      add loopback_tap -> usb gain 0
      primary = usb
```

### 7.2. Переключение выхода

`out hdmi`:

- удаляется только `loopback_tap -> старый primary`;
- микрофонные маршруты старого выхода остаются;
- добавляется `loopback_tap -> hdmi`;
- `primary = hdmi`.

Чтобы микрофон переехал, нужен `in <pcm>` (или `route`).

### 7.3. Переключение входа

`in plughw:CARD=PCH,DEV=2`:

- удаляются все маршруты к primary, кроме `loopback_tap`;
- добавляется/сохраняется выбранный источник;
- источники с `routes == 0` удаляются;
- gain существующего маршрута не сбрасывается.

`in off` - удалить все не-loopback маршруты к primary.

### 7.4. N:1 и 1:N

N:1 (несколько источников в один выход):

```sh
aroute route mic1 usb -6
aroute route mic2 usb -3
aroute route loopback_tap usb 0
```

1:N (один источник на несколько выходов):

```sh
aroute out usb
aroute route loopback_tap hdmi 0
```

N:1 на вход:

```sh
aroute sink add virtmic plughw:CARD=Loopback,DEV=0,SUBDEV=1
aroute route mic1 virtmic -3
aroute route mic2 virtmic -3
arecord -D virtmic ...
```

### 7.5. Потеря устройства

```
pump_sink -> EPIPE/ENODEV
  -> recover или close
  -> state=error, retry_at=now+1..2s
  -> кольца этого sink очищены
  -> sync_graph пытается открыть снова
  -> успех -> state=open, err=""
```

Маршруты не удаляются: устройство может вернуться (BT, USB).

### 7.6. Автостарт

`aroute out ...` / `atui`:

1. `ar_request("ping")`;
2. если нет - fork/exec `arouted` (рядом с клиентом или из PATH);
3. ждать ping до 2 с;
4. повторить команду.

`AUDIOROUTE_NO_START=1` отключает шаг 2 (для watchdog/диагностики).
`aroute ping` и `aroute stop` не автостартуют.

## 8. Безопасность и надёжность

- сокет `0600`, создаётся в runtime/cache/tmp; аутентификация - права
  файла;
- команды не передаются в shell; `abt` использует fork/exec с argv;
- MAC валидируется, имена устройств не содержат пробелов;
- все строки ограничены (`AR_MAX_NAME`, `AR_MAX_PCM`, `AR_MAX_LINE`);
- конфиг и save - без shell; запись атомарная;
- `aroute setup` не перезаписывает чужой конфиг без `--force`, делает
  бэкап, следует симлинкам, проверяет XDG-конфликт;
- ASan/UBSan/LSan и valgrind: 0 ошибок, 0 определённых утечек;
- известное ограничение: лог не ротируется; при долгой работе ротировать
  внешне.

## 9. Почему это работает: ключевые решения

1. **Один демон вместо `alsaloop` на маршрут.** Граф живёт в памяти;
   переключение - изменение маршрута, а не kill/exec. Появляются N:M,
   fan-out и предсказуемая задержка.

2. **Loopback + dmix/dsnoop как граница приложений.** Это единственный
   способ без PA/PW перехватить звук произвольных приложений, не меняя их.
   `dmix` даёт многопоточность, `dsnoop` - нескольких читателей.

3. **Фиксированный внутренний формат.** Роутер не пишет ресемплер:
   `plughw`/`plug` приводят всё к S16_LE/stereo/48k на входе и выходе.
   Код движка остаётся маленьким.

4. **Кольцо на маршрут, а не общий буфер.** Источник читается один раз и
   раскладывается в кольца; каждый sink потребляет своё кольцо. Это
   одновременно fan-out и развязка часов.

5. **Nonblocking PCM + poll + один поток.** Нет мьютексов и гонок; команды
   обрабатываются между аудио-чанками; задержка определяется буферами, а не
   блокировками.

6. **Асинхронный retry в event loop.** Устройство может исчезнуть/появиться
   (USB, BT); демон не падает и не требует watchdog-процесса.

7. **Вторая петля Loopback для `virtmic`.** Даёт N:1 на вход, не добавляя
   виртуальную звуковую карту и не используя PA/PW.

8. **Стабильные имена `plughw:CARD=...`.** Номера карт меняются между
   загрузками; ID карты - нет.

9. **Алиасы sink-ов + auto-add.** CLI/TUI могут работать короткими именами,
   но при этом `route`/`out` не затирают PCM существующего алиаса
   (найденный дефект исправлен).

10. **Конфиг = команды CLI.** Один парсер, `save`/load симметричны,
    пользователь может копировать строки из документации.

11. **Маркерный блок + бэкап в `setup`.** Автоматизация не должна ломать
    dotfiles; спорные конфиги требуют `--force`.

12. **Проверка на реальном Loopback, а не только unit-тесты.** Позволила
    поймать subdevice-пары, влияние существующего dmix/alsaloop и
    реальную задержку.

## 10. Ограничения и направления развития

- Внутренний формат фиксирован: S16_LE/stereo/48k; всё остальное - через
  ALSA-плагины.
- Нет ASRC: дрейф компенсируется drop/insert в кольце.
- 2 мс нестабильны на нагруженной машине; нужен realtime/меньше нагрузка.
- `virtmic` занимает subdevice 1 карты Loopback; нельзя использовать его
  для других целей.
- Имена PCM/алиасов не могут содержать пробелы.
- `~/.asoundrc` с чужими `pcm.!default` требует `--force`; XDG-конфликт
  нужно убирать вручную.
- `bluealsa` должен быть запущен; профили зависят от устройства.
- Лог не ротируется.
- Нет аппаратного микшера в UI (используйте `amixer`).
- Нет многопользовательского/system-wide режима.
- Нет `reload` конфига без рестарта (планируется).

Будущие шаги: автоопределение карты Loopback, валидация/reload конфига,
realtime-опция, BT-автомаршрут, аппаратная громкость, ASRC, упаковка и
man-страницы.

## 11. Будущее: виртуальные шины, цепочки и слияние маршрутов

Текущий движок хранит попарные рёбра `source -> sink`; TUI группирует их в
маршруты. Этого достаточно для DO/DI и независимых маршрутов, но не для
цепочки `микрофон -> R1 -> шина -> R2 -> колонки`.

Предлагаемая модель:

- **Виртуальная шина** (`b1`, `b2`, ...) - это одновременно выход одного
  маршрута и вход другого. Она не является физическим устройством.
- Маршрут может писать в физический выход **или** в шину. Шина может быть
  входом любого числа downstream-маршрутов.
- Пример цепочки: `i1 mic -> R1 -> b1 -> R2 -> o1 USB`.
- **Временное объединение**: несколько маршрутов пишут в одну шину
  (`R1 mic -> b1`, `R2 music -> b1`, `R3 b1 -> USB`), а группа/сцена
  включает и выключает набор таких маршрутов.
- **Циклы запрещены по умолчанию**. Обратная связь требует управляемой
  задержки/лимитера; для MVP её лучше отклонять с сообщением.
- **UI**: шина отображается как `b#` и в панели входов, и в панели выходов;
  цепочка рисуется как `R1 -> b1 -> R2 -> o1`; позже - отдельный topology
  view. `DO`/`DI` - особые шины: `DO` - источник приложений, `DI` - их
  микрофонный вход.
- **Реализация**: предпочтительнее внутренние шины в `arouted` (буфер на
  шину, топологический порядок обработки, проверка циклов), а не ещё один
  Loopback-subdevice: subdevice-ов всего 8, и они уже частично заняты
  `loopback_tap`/`virtmic`. Внутренняя шина добавляет примерно один период
  задержки на переход.
- **Конфиг**: `bus b1`, `route mic b1`, `route b1 usb`; `save` сохраняет
  шины и рёбра. Группы/сцены: `group practice`, `group add R1 R2`, затем
  `group on/off` (временное объединение).

### 7.7. Мониторинг: tap, а не маршрут

`cava`, `arecord`, рекордеры и другие читатели **не являются маршрутами**.
Они открывают capture-PCM напрямую. В проекте есть три стандартных tap'а:

- `loopback_tap` - копия DO: всё, что приложения играют в `default`.
  Cava для музыки читает именно его; никакой маршрут и никакая петля не
  нужны.
- `virtmic` - DI: то, что приложения читают как микрофон. Если туда
  добавить `[DO]` и микрофон, cava увидит музыку + микрофон. Это **вторая
  копия микса**, а не закольцовка выхода на вход. В TUI это видно в
  цепочке `R2 [DI]`.
- `monitor` - отдельная шина для cava/записи: роутер пишет в
  `plughw:CARD=Loopback,DEV=0,SUBDEV=2`, читается как `monitor`. Добавьте
  `[MON]` в R1/дополнительный маршрут; DI остаётся чистым микрофоном
  приложений.

TUI показывает tap в шапке (`DO ... tap loopback_tap`, `DI ... tap virtmic`,
`[MON] monitor tap`) и в строке выбранного маршрута. Внешний читатель
(cava) не появляется как `R#`, потому что его нет в графе рёбер: он
пассивно читает шину.

Внутренняя шина `b#` для цепочек маршрутов - следующий слой (раздел 11).
