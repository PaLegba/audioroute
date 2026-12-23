# audioroute for alsa

[Русский](README.RU.md) | [English](README.md)

audioroute for alsa - минималистичный локальный роутер звука на ALSA:
несколько источников в один выход, один источник в несколько выходов,
виртуальный микрофон, переключение входов/выходов и Bluetooth. Без PipeWire,
PulseAudio и systemd. Один демон, CLI, TUI, опциональный X11 GUI и
unix-socket. Всё работает от обычного пользователя. Пользовательские
интерфейсы CLI, TUI и GUI - на английском.

Это руководство - пошаговый сценарий, который можно повторить на своей
машине. Если нужен самый короткий путь "запустил скрипт -> открыл пульт ->
переключил", начните с [USAGE_EXAMPLE.RU.md](USAGE_EXAMPLE.RU.md). Технические
детали - в [architecture.RU.md](architecture.RU.md), английская версия -
в [architecture.md](architecture.md).

## Содержание

1. [Что получится](#1-что-получится)
2. [Требования](#2-требования)
3. [Установка (Installation)](#3-установка-installation)
4. [Быстрый старт за 5 минут](#4-быстрый-старт-за-5-минут)
5. [Ежедневное использование](#5-ежедневное-использование)
6. [Задержка](#6-задержка)
7. [TUI](#7-tui)
8. [Bluetooth](#8-bluetooth)
9. [Кто и когда запускает arouted](#9-кто-и-когда-запускает-arouted)
10. [Конфигурация](#10-конфигурация)
11. [Файлы, пути, сокет](#11-файлы-пути-сокет)
12. [Диагностика](#12-диагностика)
13. [Ограничения](#13-ограничения)
14. [Проверка и тесты](#14-проверка-и-тесты)
15. [Соответствие старому прототипу](#15-соответствие-старому-прототипу)

## 1. Что получится

Топология:

```
приложения --> default (dmix) --> hw:Loopback,0,0
                                      |
                                hw:Loopback,1,0
                                      |
                                loopback_tap
                                      |
микрофон --+                  +------+-------+
loopback --+--> arouted ------+--> USB DAC
bluetooth -+   (N:M-микшер)   +--> HDMI
                               +--> Bluetooth (bluealsa)

микрофон 1 --+
микрофон 2 --+--> arouted --> hw:Loopback,0,1 --> virtmic --> приложение
```

Компоненты:

| файл | назначение |
|---|---|
| `arouted` | демон: держит PCM, микширует N источников в M выходов, сам переоткрывает пропавшие устройства |
| `aroute` | CLI: `devices`, `out`, `in`, `route`, `unroute`, `sink`, `latency`, `save`, `setup`, `status`, `stop` |
| `atui` | интерактивная панель на termbox2 |
| `agui` | опциональный X11 GUI (X11/XShm, без OpenGL): граф маршрутов и Bluetooth |
| `abt` | Bluetooth: `list`, `scan`, `pair`, `connect`, `disconnect`, `remove`, `pcm` |
| `scripts/alsa-*` | тонкие sh-обёртки под старые имена |
| `scripts/audioroute-start` | одна точка входа: проверка, запуск демона, устройства и статус |
| `USAGE_EXAMPLE.RU.md` | первый рабочий сценарий по шагам (русский) |

## 2. Требования

- Linux с ALSA.
- `libasound` (ALSA) и `libm`.
- Компилятор C11 (`cc`/`gcc`), `make`, `pkg-config` (желательно).
- Модули ядра `snd-pcm-oss` и `snd-aloop` (карта Loopback).
- `termbox2` - single-header, лежит в `vendor/termbox2`.
- Для GUI (опционально): `libX11` и `libXext` с заголовками. OpenGL,
  GLX, Xft, GTK/Qt не нужны. Nuklear и шрифт Roboto - в `vendor/nuklear`.
- Для Bluetooth: `bluetoothctl` (BlueZ) и запущенный `bluealsa`.
- Для скриптов-обёрток: по желанию `fzf`, `rofi`, `dmenu`,
  `notify-send`.

`picoc`, D-Bus, JSON-библиотеки, systemd не нужны.

Проверка окружения:

```sh
cc --version
pkg-config --modversion alsa
aplay -l
ls /dev/snd
```

Пользователь должен иметь доступ к `/dev/snd` (обычно группа `audio`).

## 3. Установка (Installation)

### Модули ядра

Для audioroute for alsa нужны модули `snd-pcm-oss` и `snd-aloop`. Создайте
`/etc/modules-load.d/audioroute.conf`:

```
snd-pcm-oss
snd-aloop
```

Загрузить их сразу, без перезагрузки:

```sh
sudo modprobe snd-pcm-oss
sudo modprobe snd-aloop
```

`snd-aloop` даёт карту Loopback, которую использует роутер. `snd-pcm-oss`
обеспечивает путь совместимости OSS PCM.

### Сборка

```sh
cd audioroute
make
make test
```

`make test` должен напечатать:

```
test_audio: ok
```

GUI собирается отдельно, чтобы headless-сборка не требовала X11:

```sh
make gui
sudo make install-gui   # agui + vendor/nuklear/Roboto-Regular.ttf
# без root: make install-gui PREFIX=$HOME/.local
```

Установка CLI/TUI (по умолчанию в `/usr/local`):

```sh
sudo make install
```

Без root:

```sh
make install PREFIX=$HOME/.local
```

Параметры сборки - в `config.mk` (suckless-схема). Например, другой
компилятор:

```sh
make CC=clang
```

### Bluetooth-звук (bluez-alsa)

Для Bluetooth-звука нужны BlueZ (`bluetoothctl`) и `bluealsa` из bluez-alsa.
Запустите `bluealsa` с нужными профилями (A2DP для вывода, HFP/HSP для
микрофона гарнитуры):

```sh
bluealsa -p a2dp-sink -p a2dp-source -p hfp-hf -p hfp-ag
```

Дистрибутивы обычно предоставляют сервис или launcher для `bluealsa`;
используйте то, что есть в вашей системе. audioroute for alsa не управляет
Bluetooth-сервисами и не требует systemd. Команды `abt` и имена PCM см. в
разделе [Bluetooth](#8-bluetooth).

## 4. Быстрый старт за 5 минут

### Шаг 1. Загрузить Loopback

```sh
sudo modprobe snd-aloop
aplay -l | grep -i loopback
```

Ожидаемо: карта `Loopback` с устройствами playback/capture.

Если карты нет - без неё перехват системного звука не заработает. Загрузка
модуля - локальная, без systemd. При необходимости добавьте `modprobe
snd-aloop` в свой локальный startup (runit/openrc/.xinitrc/rc.local).

### Шаг 2. Установить ALSA-конфиг

```sh
aroute setup
```

Что делает команда:

- пишет блок в `~/.asoundrc`;
- делает бэкап существующего файла;
- если в файле уже есть чужие `pcm.!default`, `pcm.dmix_master` или
  `pcm.loopback_tap`, **ничего не меняет** без `--force`;
- если есть конфликт в `~/.config/alsa/asoundrc` (ALSA читает его после
  `~/.asoundrc`), отказывается писать и просит убрать конфликт;
- следует символьным ссылкам (dotfiles не ломаются);
- проверяет, что `loopback_tap` открывается.

Если у вас уже лежит конфиг прототипа (как на тестовой машине), выполните:

```sh
aroute setup --force
```

`--force` сделает бэкап и добавит управляемый блок в конец. После установки
**перезапустите приложения**, которые уже держат старый `default`/dmix.

Другие варианты:

```sh
aroute setup --system      # /etc/asound.conf, нужен root
aroute setup --no-check    # не проверять loopback_tap
```

Блок, который устанавливается:

- `pcm.dmix_master` - `hw:Loopback,0,0`, ipc_key 1024;
- `pcm.!default` - `plug -> dmix_master`;
- `pcm.loopback_tap` - `plug -> dsnoop` над `hw:Loopback,1,0`, ipc_key 1025;
- `pcm.virtmic` - `plug -> dsnoop` над `hw:Loopback,1,1`, ipc_key 1026;
- `pcm.monitor` - `plug -> dsnoop` над `hw:Loopback,1,2`, ipc_key 1027
  (шина мониторинга для cava/записи).

Эталон лежит в [config/asound.conf](config/asound.conf).

### Шаг 3. Посмотреть устройства

```sh
aroute devices
```

Пример:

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

Слева - человеческое имя: карта, устройство и (для HDMI) имя монитора.
В скобках - готовое PCM-имя для `aroute`. Bluetooth-устройства уже
показаны как `bluealsa:...`.

Используйте имена `plughw:CARD=...,DEV=...`: они стабильнее номеров карт.

### Шаг 4. Задать выходы и основной выход

```sh
aroute sink add usb  plughw:CARD=CODEC,DEV=0
aroute sink add hdmi plughw:CARD=NVidia,DEV=3
aroute out usb
```

`aroute out usb`:

- создаёт/находит выход `usb`;
- удаляет старый маршрут `loopback_tap -> старый основной выход`;
- добавляет `loopback_tap -> usb`;
- делает `usb` основным.

Проверка:

```sh
aroute status
```

Ожидаемо:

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

Устройства открываются асинхронно: сразу после команды может быть `idle`,
через доли секунды - `open`.

### Шаг 5. Проверить звук приложений

```sh
speaker-test -D default -t sine -l 1
```

или любой WAV:

```sh
aplay -D default /path/to/test.wav
```

Если слышно - тракт `default -> dmix -> Loopback -> loopback_tap -> arouted ->
usb` работает.

Проверка без наушников (через Loopback) описана в
[разделе 14](#14-проверка-и-тесты).

## 5. Ежедневное использование

### 5.1. Переключение выхода

```sh
aroute out hdmi
aroute out usb
aroute out off        # отключить звук приложений
```

`out` переключает только **звук приложений** (`loopback_tap`). Микрофонные
маршруты остаются на старом выходе; чтобы переключить и их, используйте
`in` или `route`.

### 5.2. Переключение входа

```sh
aroute in plughw:CARD=CODEC,DEV=0
aroute in plughw:CARD=PCH,DEV=2
aroute in off
```

`in`:

- удаляет все не-loopback маршруты к текущему основному выходу;
- добавляет выбранный источник;
- удаляет источники, у которых не осталось маршрутов;
- не сбрасывает gain, если маршрут уже существовал.

### 5.3. Несколько источников в один выход (N:1)

```sh
aroute route plughw:CARD=PCH,DEV=2 usb -6
aroute route plughw:CARD=CODEC,DEV=0 usb -3
aroute route loopback_tap usb 0
```

Источники складываются с насыщением. Громкость каждого маршрута - в дБ,
от `-60` до `+12`.

### 5.4. Один источник на несколько выходов (1:N)

```sh
aroute out usb
aroute route loopback_tap hdmi 0
```

Те же приложения пойдут и в USB, и в HDMI.

### 5.5. Виртуальный микрофон (N:1 на вход)

`aroute setup` добавляет PCM `virtmic`. Роутер может смешать несколько
входов в один поток, который читают приложения:

```sh
aroute sink add virtmic plughw:CARD=Loopback,DEV=0,SUBDEV=1
aroute route plughw:CARD=PCH,DEV=2 virtmic -3
aroute route plughw:CARD=CODEC,DEV=0 virtmic -3
```

Проверка:

```sh
arecord -D virtmic -f S16_LE -r 48000 -c 2 -d 5 test.wav
```

`virtmic` занимает subdevice 1 карты Loopback. Не используйте его для других
целей.

### 5.6. Удаление маршрута/выхода

```sh
aroute unroute loopback_tap hdmi
aroute sink del hdmi
aroute group add R3                # пустой дополнительный маршрут
aroute group route R3 <src> <sink> # заполнить его вручную
aroute group del R3
```

`unroute` удаляет конкретный маршрут. `sink del` удаляет выход и все его
маршруты; если это был основной выход, `primary` очищается.

### 5.7. Сохранение состояния

```sh
aroute save
```

Файл: `~/.config/audioroute/router.conf` (или `$XDG_CONFIG_HOME/...`).
При следующем старте `arouted` загрузит его.

## 6. Задержка

```sh
aroute latency 20    # по умолчанию
aroute latency 10
aroute latency 5
aroute latency 2     # не рекомендуется без realtime
```

`N` - буфер **на одну сторону**: источник и выход. Фактическая задержка
приложения до колонок примерно:

```
буфер dmix/dsnoop в asound.conf (по умолчанию ~21 мс)
  + буфер источника в arouted
  + буфер выхода в arouted
  + задержка карты/Bluetooth
```

`aroute status` показывает фактический буфер каждого устройства, а не только
запрошенный.

Практика на тестовой машине:

| Настройка | Результат |
|---|---|
| 20 мс | безопасный дефолт |
| 10 мс | чисто |
| 5 мс | чисто |
| 2 мс | щелчки на нагруженной машине; нужен realtime |

`aroute latency` предупреждает при значении меньше 5 мс.

Уменьшить задержку приложений можно и в `asound.conf`: `buffer_size 1024`
-> `512`. Проверяйте на щелчки.

## 7. TUI

```sh
atui
```

Три панели: **INPUTS** слева, **ROUTES** в центре, **OUTPUTS** справа.
Внизу - **CHAIN** выбранного маршрута: `i# -> R# -> o#`.

`R1 [DO]` и `R2 [DI]` есть всегда и не удаляются: это шины приложений.
В панели "OUTPUTS" также есть `[MON] monitor` - отдельный tap для cava/записи,
не затрагивающий DI. Это **не маршрут**: `[MON]` не появится в панели
"ROUTES", пока вы не добавите его в `R1` или дополнительный `R#`.
`R3+` - дополнительные маршруты, которые можно создавать и удалять.
`Ins` создаёт пустой `R#` (например, `R3 0->0`), затем вы отмечаете входы
и выходы в боковых панелях, и маршрут собирается. `[x]` отмечает устройство,
входящее в выбранный маршрут. Строка между панелями и цепочкой показывает
полное имя устройства под курсором.

| клавиша | действие |
|---|---|
| `Left` `Right` | перейти между панелями входы / маршруты / выходы |
| `Up` `Down` | выбрать строку в текущей панели |
| `Enter` | в маршрутах: выбрать и перейти к входам; во входах/выходах: включить/выключить `[x]` |
| `Ins` / `a` | создать **пустой** дополнительный маршрут `R#`; заполнять через панели |
| `Del` / `d` | удалить дополнительный маршрут или убрать элемент |
| `+` `-` | громкость выбранного входа в маршруте +/-1 дБ |
| `[` `]` | задержка -5 / +5 мс |
| `Tab` | следующая панель |
| `s` | сохранить конфиг |
| `t` | следующая тема |
| `r` | обновить список устройств |
| `?` | помощь |
| `q` | выход |

DO/DI никогда не удаляются; `Del` на них показывает сообщение.
`atui` сам запускает `arouted`, если тот ещё не работает.

Мониторинг (cava, запись) - это **tap**, а не маршрут: `loopback_tap`
читает копию DO (музыку), `virtmic` - DI, `monitor` - отдельный микс для
cava/записи. Для cava рекомендуется `monitor`: добавьте `[MON]` в R1 или
отдельный маршрут. Петля DO->DI нужна только для "музыки в голосовой чат".
Подробности - в [USAGE_EXAMPLE.RU.md](USAGE_EXAMPLE.RU.md).

### 7.1. GUI на X11 (без OpenGL)

```sh
make gui
bin/agui
```

`agui` - тонкий клиент того же unix-socket, что `atui`. Слева входы, в
центре маршруты, справа выходы; линии показывают рёбра выбранного графа.
Устройства и маршруты выводятся линейными строками в отдельных рамках;
активные устройства (участвующие в маршрутах) и подключённые Bluetooth
поднимаются наверх списка, неактивные приглушены.

- Клик по входу/выходу открывает меню: добавить или убрать из выбранного
  маршрута, заглушить, ползунок громкости (для входа), буфер latency.
  Клик по `[DI]` сразу открывает выбор входа для DI (микрофон), без
  предварительного выбора R2.
- При наведении на связь появляется кружок. Связь режется точками
  пересечения на свободные отрезки: у связи маршрут->выход берётся
  отрезок, ближайший к выходу; у связи вход->маршрут - самый длинный.
  Кружок ставится в середину выбранного отрезка, а не в пересечение.
  Клик по кружку открывает диалог связи: громкость, задержка,
  "Break link".
- Клик по строке маршрута только выбирает активный маршрут (подсветка).
  Кнопка `[~]` рядом открывает настройки: входы с ползунками громкости,
  задержка, "Add input/output" (компактное меню выбора устройства).
- У добавленных маршрутов `R3+` рядом есть ещё `[del]` - удалить маршрут.
  DO/DI не удаляются, у них только `[~]`.
- Новый маршрут - кнопка `[+]` в правом нижнем углу области маршрутов;
  новый маршрут автоматически прокручивается в видимую область.
- Пока у пустого `R#` выбран только один конец (вход или выход), он
  поднимается наверх списка и связь рисуется пунктиром. После выбора
  второго конца пунктир становится обычной линией.
- Пустой `R#` собирается в два шага: первый выбранный вход/выход
  запоминается, второй создаёт рёбра и маршрут готов.
- Вкладка **Bluetooth**: список устройств из общего scan, `Scan`, `Pair`,
  `Connect`, `Disconnect`. Команды `abt` выполняются
  в дочернем процессе, окно не замирает.
- Кнопки `Refresh`, `Save`, `Exit`; задержка меняется в меню
  маршрута (`-5`/`+5 мс`). Колесо мыши прокручивает колонки, если устройств
  больше, чем помещается в окне. Входы и выходы занимают всю высоту
  колонки; маршруты оставляют внизу место под `[+]`.

Зависимости - только `libX11` + `libXext` (XShm) и обычный `libasound` для
сканирования устройств. Рендеринг программный, поэтому на слабой машине
окно может быть менее отзывчивым, чем TUI. Шрифт можно переопределить:
`AUDIOROUTE_FONT=/path/to/font.ttf bin/agui`.

Шрифт ищется в `vendor/nuklear`, рядом с бинарником
(`bin/../vendor/nuklear`), в `$PREFIX/share/audioroute`, затем в системных
DejaVu/Roboto. Если ничего не найдено, GUI запустится с ASCII-шрифтом
(кириллица будет в `?????`), а в строке статуса появится предупреждение.

## 8. Bluetooth

Требуется запущенный `bluealsa`, например:

```sh
bluealsa -p a2dp-sink -p a2dp-source -p hfp-hf -p hfp-ag
```

`abt` не управляет сервисами и не использует systemd.

```sh
abt list
abt scan 10
abt pair "MONITOR BLUETOOTH"      # pair + trust + connect
abt connect "MONITOR BLUETOOTH"
abt pcm "MONITOR BLUETOOTH" out   # bluealsa:DEV=...,PROFILE=a2dp
abt pcm "MONITOR BLUETOOTH" in    # bluealsa:DEV=...,PROFILE=sco
abt disconnect "MONITOR BLUETOOTH"
abt remove "MONITOR BLUETOOTH"    # спросит подтверждение; -y без вопроса

`abt connect` после `bluetoothctl connect` до ~2 секунд опрашивает
`Connected: yes` (10 попыток по 200 мс), поэтому медленный контроллер или
BlueALSA не дают ложного "не удалось подключить".
```

Выход на наушники/колонки:

```sh
aroute sink add bt bluealsa:DEV=5C:EB:68:E2:C8:75,PROFILE=a2dp
aroute out bt
```

Вход с гарнитуры:

```sh
aroute in bluealsa:DEV=5C:EB:68:E2:C8:75,PROFILE=sco
```

`a2dp` - выход, `sco` - вход. Конкретная гарнитура может поддерживать только
часть профилей. Если `bluealsa` не запущен, `arouted` покажет `error` и будет
повторять открытие раз в 1-2 секунды; после запуска `bluealsa` маршрут
восстановится сам.

## 9. Кто и когда запускает arouted

Есть три пути.

### 9.1. Автостарт из клиентов (основной)

Функция `ar_ensure_daemon()` в `src/common.c`.

Кто запускает:

- `aroute` - команды `status`, `out`, `in`, `route`, `unroute`,
  `sink add/del`, `latency`, `save`;
- `atui` - при старте (первый `fetch("status")`) и при действиях, если
  демон пропал.

Когда:

- перед первой командой, если `ping` по сокету не отвечает;
- `atui` при неудаче пробует снова примерно раз в 10 секунд;
- `aroute ping`, `aroute stop`, `aroute devices`, `aroute setup` демона
  **не** запускают.

Как:

```c
fork();
execl("<каталог клиента>/arouted", "arouted", NULL);
// или execlp("arouted", "arouted", NULL)
```

То есть **без аргументов командной строки**. Клиент ждёт `ping` до 2 секунд.
Сам `arouted` делает double-fork + `setsid` и уходит в фон; клиент
дожидается только первого child.

Что передаётся через окружение:

| Переменная | Влияние |
|---|---|
| `AUDIOROUTE_SOCKET` | путь сокета |
| `HOME`, `XDG_CONFIG_HOME` | путь конфига `.../audioroute/router.conf` |
| `XDG_STATE_HOME`, `HOME` | путь лога `.../audioroute/arouted.log` |
| `AUDIOROUTE_NO_START=1` | запрет автостарта |

Значения по умолчанию при автостарте:

- rate `48000`;
- latency `20` мс;
- конфиг `~/.config/audioroute/router.conf` (или `$XDG_CONFIG_HOME/...`);
  если файла нет - пустой граф;
- сокет `$XDG_RUNTIME_DIR/audioroute.sock`, иначе
  `~/.cache/audioroute.sock`, иначе `/tmp/audioroute-$UID.sock`;
- лог `~/.cache/arouted.log` (или
  `$XDG_STATE_HOME/audioroute/arouted.log`).

При автостарте нет `-r`, `-t`, `-c`, `-s`, `-l`. Latency можно задать
строкой `latency N` в конфиге; rate меняется только ручным `-r`.

Порядок при `aroute out usb`:

1. клиент не находит демона;
2. запускает `arouted` без флагов;
3. ждёт `ping`;
4. отправляет `out usb`;
5. демон обновляет граф и отвечает `ok`;
6. на следующей итерации event loop `sync_graph()` открывает PCM.

Поэтому `out` может вернуться раньше, чем устройство реально откроется;
`status`/TUI покажут `open` через доли секунды.

### 9.2. Ручной запуск

```sh
arouted [-f] [-v] [-c config] [-s socket] [-l log] [-r rate] [-t latency_ms]
```

- `-f` - foreground, без double-fork;
- `-v` - подробный лог;
- `-c` - конфиг;
- `-s` - сокет;
- `-l` - лог;
- `-r` - частота (по умолчанию 48000);
- `-t` - стартовая latency (по умолчанию 20 мс, clamp 2..1000).

Пример:

```sh
arouted -f -v -c /tmp/router.conf -s /tmp/router.sock -t 10
```

### 9.3. Скрипт-супервизор

`scripts/alsa-watchdog`:

```sh
if AUDIOROUTE_NO_START=1 aroute ping; then
    sleep 5
else
    arouted -f
    sleep 2
fi
```

Запускает `arouted -f` **без параметров**, только если демон не отвечает.
Это локальная замена старого watchdog, без systemd.

## 10. Конфигурация

Файл `~/.config/audioroute/router.conf` (или `$XDG_CONFIG_HOME/...`)
загружается при старте. Формат - те же команды, по одной на строку:

```conf
# ~/.config/audioroute/router.conf
sink usb  plughw:CARD=CODEC,DEV=0
sink hdmi plughw:CARD=NVidia,DEV=3
latency 20
out usb
route plughw:CARD=PCH,DEV=2 usb -6
```

`aroute save` перезаписывает файл текущим состоянием. Если конфиг не нужен,
не создавайте его: демон стартует пустым.

Путь можно переопределить:

```sh
arouted -c /path/to/router.conf
```

Пример: [config/router.conf.example](config/router.conf.example).

## 11. Файлы, пути, сокет

| Что | Путь по умолчанию |
|---|---|
| Конфиг | `$XDG_CONFIG_HOME/audioroute/router.conf` или `~/.config/audioroute/router.conf`, иначе `/etc/audioroute.conf` |
| Сокет | `$XDG_RUNTIME_DIR/audioroute.sock`, иначе `~/.cache/audioroute.sock`, иначе `/tmp/audioroute-$UID.sock` |
| Лог | `$XDG_STATE_HOME/audioroute/arouted.log`, иначе `~/.cache/arouted.log`, иначе `/tmp/arouted-$UID.log` |
| ALSA-конфиг | `~/.asoundrc` (или `/etc/asound.conf` при `--system`) |

Переопределения:

```sh
AUDIOROUTE_SOCKET=/tmp/router.sock aroute status
AUDIOROUTE_NO_START=1 aroute status
```

Сокет создаётся с правами `0600`. Формат протокола - одна команда на
соединение, ответ `ok`/`err` (детали в
[architecture.RU.md](architecture.RU.md)).

## 12. Диагностика

```sh
aroute ping                  # только проверить, не запуская
aroute status                # состояние, буферы, ошибки
tail -f ~/.cache/arouted.log
```

Типовые проблемы:

| Симптом | Что проверить |
|---|---|
| `daemon not running` | запустить `arouted -f -v` вручную; проверить PATH и `AUDIOROUTE_NO_START` |
| `loopback_tap` не открывается | `modprobe snd-aloop`; `aroute setup`; конфликт в `~/.config/alsa/asoundrc` |
| `Device or resource busy` | устройство занято другим процессом: `fuser /dev/snd/pcmC...`; старый `alsaloop`/`arouted` |
| Нет звука приложений | приложения должны писать в `default`; перезапустить их после `aroute setup`; проверить `speaker-test -D default` |
| `error` у выхода | `aroute status` печатает текст ошибки после `!`; проверить имя PCM, `aroute devices`, занятость |
| Bluetooth `error` | запущен ли `bluealsa`; поддерживает ли гарнитура профиль; `abt connect` |
| `virtmic` молчит | sink должен быть `plughw:CARD=Loopback,DEV=0,SUBDEV=1`; subdevice 1 не занят |
| Щелчки на 2 мс | поднять до 5-10 мс; realtime/меньше нагрузка |
| Старый watchdog мешает | остановить `alsa-watchdog` и `alsaloop` перед `arouted` |

Полезно:

```sh
ps -o pid,args -C arouted,alsaloop
fuser -v /dev/snd/pcmC0D0p
aroute devices
```

## 13. Ограничения

- Внутренний формат фиксирован: S16_LE, stereo, 48 кГц. Всё остальное
  приводит ALSA через `plughw:`/`plug:`.
- Нет ASRC/ресемплера: дрейф часов компенсируется drop/insert в кольце.
- 2 мс нестабильны на нагруженной машине; нужен realtime.
- `virtmic` занимает subdevice 1 карты Loopback.
- Имена PCM/алиасов не могут содержать пробелы.
- Один демон на сокет/пользователя; системного multi-user режима нет.
- Аппаратная громкость - через `amixer`/`alsamixer`, не через TUI/GUI.
- GUI: программный X11/XShm-рендеринг; нет drag-and-drop связей; pair
  только Just Works (passkey/PIN - вручную через `bluetoothctl`); под
  тайловым WM окно может быть небольшим.
- `bluealsa` должен быть запущен; профили зависят от устройства.
- Лог не ротируется.
- Нет `reload` конфига без рестарта.
- Автозагрузка `snd-aloop` и автозапуск демона - на выбор пользователя,
  без systemd.

## 14. Проверка и тесты

### Unit-тест

```sh
make test
# test_audio: ok
```

Проверяются кольцевые буферы (wrap, переполнение, недобор) и микшер
(усиление, насыщение, дБ).

### Сквозной тест через Loopback (без наушников)

Используйте временный `HOME`, чтобы не менять пользовательский конфиг:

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

# пишем звук приложения в default -> loopback_tap -> arouted -> Loopback/DEV1
HOME=/tmp/arhome arecord -D plughw:CARD=Loopback,DEV=0 \
    -f S16_LE -r 48000 -c 2 -d 2 /tmp/rec.wav &
HOME=/tmp/arhome speaker-test -D default -t sine -l 1

AUDIOROUTE_SOCKET=/tmp/e2e.sock aroute stop
```

В `/tmp/rec.wav` должен быть звук. Для количественной проверки можно
использовать `sox stat` или Python/numpy: частота 440 Гц, ненулевой RMS,
без длинных нулевых провалов.

### Санитайзеры

```sh
make clean
make CFLAGS='-std=c11 -O1 -g -Wall -Wextra -Wshadow -fsanitize=address,undefined -fno-omit-frame-pointer' \
     LDFLAGS='-fsanitize=address,undefined'
make test
```

Затем вернуть release-сборку:

```sh
make clean && make -j4
```

Результат на этой итерации: ASan/UBSan/LSan - 0 отчётов, valgrind - 0
определённых утечек и 0 ошибок.

## 15. Соответствие старому прототипу

| было | стало |
|---|---|
| `alsa-discover` | `aroute devices` / `scripts/alsa-discover` |
| `alsa-switcher` | `aroute out <pcm>` / `scripts/alsa-switcher` |
| `alsa-watchdog` | сам `arouted` (retry) + `scripts/alsa-watchdog` |
| `aurouter` | `atui` / `agui` / `scripts/aurouter` |
| `bt-loop-*.sh` | `abt connect <mac\|имя>` + `abt pcm` |

Перед первым запуском `arouted` остановите старые `alsa-watchdog` и
`alsaloop`, если они ещё работают: они будут делить `loopback_tap`.

## Документация

- [architecture.RU.md](architecture.RU.md) - детальное устройство, протокол,
  ALSA-схема, задержка, архитектурные решения.
- [README.md](README.md) - English guide.
- [USAGE_EXAMPLE.RU.md](USAGE_EXAMPLE.RU.md) - первый рабочий сценарий.

## Лицензия

audioroute for alsa распространяется по двойной лицензии:

- GNU General Public License version 3 (GPL-3.0) - для общего использования;
- BSD 3-Clause License - для автора и отдельно согласованных случаев.

См. [LICENSE](LICENSE), [LICENSE.GPL-3.0](LICENSE.GPL-3.0) и
[LICENSE.BSD-3-Clause](LICENSE.BSD-3-Clause).
