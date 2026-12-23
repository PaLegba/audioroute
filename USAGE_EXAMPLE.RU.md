# USAGE_EXAMPLE.RU.md - audioroute for alsa: один реальный сценарий

Это не справочник по всем функциям. Это один конкретный путь:

- **одна точка входа:** `scripts/audioroute-start`;
- **один пульт управления:** `bin/atui`;
- **один результат:** звук приложений идёт в USB-ЦАП, микрофон подмешивается
  туда же, громкость микрофона регулируется, состояние сохраняется.

Названия устройств ниже - пример с тестовой машины. У вас будут свои; их
покажет стартовый скрипт.

## Что считаем "устройствами" в примере

- `plughw:CARD=CODEC,DEV=0` - USB-ЦАП/колонки (выход).
- `plughw:CARD=NVidia,DEV=3` - HDMI (второй выход).
- `plughw:CARD=PCH,DEV=2` - встроенный микрофон (вход).
- `plughw:CARD=Loopback,DEV=...` - служебная карта, её трогать не надо.

## Шаг 0. Один раз собрать и настроить

Открыть терминал и выполнить:

```sh
cd audioroute
make
```

Один раз загрузить нужные модули:

```sh
sudo modprobe snd-pcm-oss
sudo modprobe snd-aloop
```

Проверить, что карта появилась:

```sh
aplay -l | grep -i loopback
```

Должна быть строка с `Loopback`.

Теперь один раз установить ALSA-конфиг:

```sh
./bin/aroute setup
```

Если терминал ответил, что в `~/.asoundrc` уже есть `pcm.!default` /
`pcm.dmix_master` / `pcm.loopback_tap` (например, от старого прототипа),
выполнить:

```sh
./bin/aroute setup --force
```

`--force` сделает бэкап старого файла и добавит блок роутера в конец.
После этого **перезапустить приложения**, которые уже играют звук, чтобы
они взяли новый `default`.

Больше настройку никогда не повторять.

## Шаг 1. Запустить всё одной командой

```sh
./scripts/audioroute-start
```

Если установлено через `make install`, та же команда называется
`audioroute-start`.

Скрипт сам:

1. проверит, что есть карта Loopback;
2. проверит, что установлен ALSA-конфиг;
3. поднимет демона `arouted`;
4. спросит у системы устройства;
5. напечатает список устройств и текущий статус.

Вы увидите примерно это:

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

Слева - человеческое имя: карта, устройство и (для HDMI) имя монитора.
В скобках - готовое PCM-имя для `aroute`. Bluetooth-устройства уже
показаны как `bluealsa:...`.

=== Router status ===
audioroute for alsa 0.1.0
Primary output: none
Latency: 20 ms (period 480 frames @ 48000 Hz)

Controls: audioroute/bin/atui
  o - primary output, i - input, a - route, s - save, q - quit
```

`Primary output: none` - это нормально при первом запуске: выход ещё не
выбран. Сейчас ничего не делаем, просто смотрим список.

## Шаг 2. Открыть пульт

```sh
./bin/atui
```

Экран состоит из трёх панелей и нижней цепочки:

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

- **INPUTS** - микрофоны, loopback, Bluetooth sco.
- **ROUTES** - `R1 [DO]`, `R2 [DI]` и дополнительные `R3+`.
- **OUTPUTS** - USB, HDMI, Bluetooth a2dp, Loopback.
- **CHAIN** - выбранный маршрут: входы -> `R#` -> выходы.
- `[x]` - устройство входит в выбранный маршрут.
- `DO`/`DI` есть всегда; `R3+` можно создавать `Ins` и удалять `Del`.
- Строка между панелями и цепочкой показывает полное имя устройства
  под курсором (и группу текущего маршрута).

Фокус стартует в панели ROUTES, выбран `R1 [DO]`.

## Шаг 3. Подключить выход к DO

Нажать `Right` - фокус перейдёт в OUTPUTS.

Стрелками `Down`/`Up` выбрать строку USB-ЦАПа:

```
[ ] o9 USB Audio CODEC
```

Нажать `Enter`. Строка станет:

```
[x] o9 USB Audio CODEC
```

Внизу цепочка обновится:

```
R1  [DO]  default output
[DO] apps                         +0.0 dB --+
                                            +-> o9 USB Audio CODEC
```

Это значит: **весь звук приложений** (`default`) теперь идёт в USB-ЦАП.
`R1 [DO]` - всегда существующий маршрут приложений.

Проверить:

```sh
speaker-test -D default -t sine -l 1
```

## Шаг 4. Подмешать микрофон в DO

Нажать `Left` - из OUTPUTS фокус вернётся в ROUTES, ещё раз `Left` - в
INPUTS и `Up`/`Down` выбрать встроенный микрофон:

```
[ ] i4 ALC887-VD Alt Analog
```

Нажать `Enter`:

```
[x] i4 ALC887-VD Alt Analog
```

Цепочка `R1`:

```
[DO] apps                         +0.0 dB -+
i4 ALC887-VD Alt Analog           +0.0 dB -+--+
                                               +-> o9 USB Audio CODEC
```

Теперь микрофон слышен в наушниках/колонках вместе с музыкой.

## Шаг 5. Подключить микрофон к DI

`DI` - это то, что приложения читают как "микрофон по умолчанию".

1. `Right` - перейти в ROUTES.
2. `Down` - выбрать `R2 [DI] 0->1`.
3. `Enter` - выбрать маршрут и перейти к входам.
4. `Down` - выбрать `i5 USB Audio CODEC`.
5. `Enter` - поставить `[x]`.

Цепочка `R2`:

```
i5 USB Audio CODEC                 +0.0 dB ----+
                                               +-> [DI] apps
```

Теперь приложение, которое читает `virtmic`/`default` как микрофон, получает
этот вход.

## Шаг 6. Отрегулировать громкость входа

Фокус должен быть в INPUTS (если нет - `Left` из ROUTES).
Выбрать `i4 ALC887-VD Alt Analog` и нажимать `+`/`-`.

В цепочке `R1` громкость этого входа изменится, например:

```
i4 ALC887-VD Alt Analog           -3.0 dB -+--+
```

Громкость меняется **для выбранного маршрута**. Если один и тот же микрофон
входит в `R1` и `R3`, у каждого маршрута своя громкость.

## Шаг 7. Сохранить и выйти

Нажать `s` - внизу появится:

```
конфигурация сохранена: /home/.../.config/audioroute/router.conf
```

Нажать `q`.

## Шаг 8. Следующий запуск и переключение

```sh
./scripts/audioroute-start
./bin/atui
```

Всё уже выбрано: `R1 [DO]` с USB-выходом и микрофоном, `R2 [DI]` с
микрофоном для приложений.

Чтобы переключить **выход приложений** на HDMI:

1. В ROUTES выбрать `R1 [DO]`.
2. `Right` - перейти в OUTPUTS.
3. На `o9 USB Audio CODEC` нажать `Enter` - `[x]` снимется.
4. Выбрать `o5 HDMI 0 [DELL U2410]`, нажать `Enter` - появится `[x]`.
5. `s`, затем `q`.

Цепочка `R1` теперь заканчивается на HDMI. Остальные маршруты не меняются.

`R1 [DO]` и `R2 [DI]` **никогда не удаляются**. `Del` на них только
показывает сообщение.

## Дополнительный маршрут R3

`Ins` создаёт **пустой** маршрут, а не открывает мастер выбора устройств:

1. В ROUTES нажать `Ins`.
2. Появится `R3 0->0`; фокус останется в маршрутах.
3. `Left` - перейти к входам, выбрать `i6 USB3.0 Video`, нажать `Enter`
   (появится `[x]`, в цепочке - `i6 -> (no outputs)`).
4. `Right` два раза - к выходам, выбрать `o1 Loopback PCM`, нажать `Enter`.
5. Маршрут соберётся: `R3 1->1`, цепочка `i6 -> R3 -> o1`.
6. `Del` на `R3` удалит его целиком; `R1`/`R2` так удалить нельзя.

Пустой маршрут тоже сохраняется `s` и восстанавливается после рестарта.

## Подключить cava

Cava читает один capture-PCM. Важно: **cava - это читатель tap'а, а не
участник маршрута**. Поэтому в ROUTES она не появляется как `R#`, и
петля для неё обычно не нужна.

В шапке TUI теперь видно:

```
DO:  apps -> выходы        (tap loopback_tap)
DI:  входы -> apps         (tap virtmic)
MON: отдельный микс       (tap monitor)
```

`loopback_tap` - копия DO (то, что играют приложения). `virtmic` - DI (то,
что приложения читают как микрофон). `monitor` - отдельный микс для
cava/записи, не затрагивающий DI. Cava читает нужный tap напрямую, как
обычный ALSA-клиент.

Если в твоём эксперименте cava читала "default" capture и всё работало -
скорее всего, это и был `loopback_tap`/Loopback: маршрут не создавался,
потому что cava просто читала уже существующий tap DO.

### Вариант 1: визуализировать только музыку

Ничего в роутере менять не надо: `loopback_tap` уже содержит звук
приложений и допускает нескольких читателей (`dsnoop`).

Создать отдельный конфиг cava:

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

Cava читает конфиг при старте: после изменения `source` (на `loopback_tap`
или `monitor`) старый процесс надо перезапустить, иначе он продолжит читать
прежний PCM.

Микрофон в этом варианте не виден - cava смотрит только на музыку.

### Вариант 2: monitor (музыка + микрофон) - рекомендуется

Это отдельная шина мониторинга, не DI: приложения продолжают читать
`virtmic` как чистый микрофон, а cava читает `monitor`.

`pcm.monitor` добавляется в `~/.asoundrc` командой `aroute setup --force`
(или блоком из `config/asound.conf`). После этого в панели OUTPUTS
есть пункт:

```
[ ] [MON] monitor (cava)
```

Дальше в TUI:

1. В ROUTES нажать `Ins` - появится пустой `R3`.
2. В INPUTS отметить `[DO] apps` и микрофон (`Enter`).
3. В OUTPUTS отметить `[MON] monitor (cava)` и нажать `Enter`.
4. Маршрут соберётся: `[DO] + mic -> R3 -> [MON]`.

`[MON]` - это выход/tap, а не отдельный `R#`. В панели ROUTES его нет;
он появляется в цепочке выбранного маршрута после добавления.

Или то же в CLI (сначала правильный sink, иначе `monitor` будет
capture-PCM):

```sh
aroute sink add monitor plughw:CARD=Loopback,DEV=0,SUBDEV=2
aroute group add R3
aroute group route R3 loopback_tap monitor 0
aroute group route R3 plughw:CARD=PCH,DEV=2 monitor -3
```

Конфиг cava:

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

После изменения `source` перезапустите cava: конфиг читается только при
старте.

Проверка:

```sh
arecord -D monitor -f S16_LE -r 48000 -c 2 -d 3 /tmp/check.wav
```

`monitor` - такой же `dsnoop`, как `virtmic`: cava, запись и другие
читатели могут подключаться одновременно. DI при этом не затрагивается.

Если нужен только звук приложений (без микрофона), можно не создавать R3,
а просто добавить `[MON]` в `R1 [DO]` - это и есть "раздвоение выхода",
которое было в твоём эксперименте, только теперь явно видно в интерфейсе.

### Вариант 3: музыка в DI (для голосового чата)

Если задача - отправить музыку в микрофон приложений (Discord/Telegram),
используйте DI. Это осознанно влияет на `virtmic`:

```sh
aroute sink add virtmic plughw:CARD=Loopback,DEV=0,SUBDEV=1
aroute route loopback_tap virtmic 0
aroute route plughw:CARD=PCH,DEV=2 virtmic -3
```

В TUI выберите `R2 [DI]` - цепочка покажет копию:

```
[DO] apps -+
i4 mic    -+--> R2 [DI] --> [DI] apps
```

Конфиг cava: `source = virtmic`.

Если в файле есть звук, cava тоже его увидит. Если тишина - проверьте,
что `virtmic` в `aroute status` в состоянии `open`, а маршруты в него
добавлены.

## Если что-то не так

| Что видите | Что сделать |
|---|---|
| `Нет карты Loopback` | `sudo modprobe snd-aloop`, повторить `./scripts/audioroute-start` |
| `ALSA-конфиг ... не установлен` | `./bin/aroute setup` (или `--force`, если есть старый `~/.asoundrc`) |
| `Primary output: none` после старта | открыть `atui`, нажать `o`, выбрать выход |
| Устройство `error` в статусе | посмотреть текст после `!`; проверить, не занято ли устройство: `fuser -v /dev/snd/pcmC...`; остановить старый `alsaloop`/`alsa-watchdog` |
| Нет звука приложений | приложения должны играть в `default`; после `aroute setup` их надо перезапустить |
| TUI не открывается | запускать из настоящего терминала, `TERM` должен быть задан; проверить `./bin/atui` |
| Щелчки | не ставить задержку 2 мс; в TUI `[`/`]` вернуть 5-20 мс |

## Если хочется мышь: GUI на X11

```sh
make gui
./bin/agui
```

Окно повторяет три панели: входы -> маршруты -> выходы и рисует линии
связей. Списки - линейные строки в рамках; активные и подключённые
устройства сверху. Клик по входу/выходу открывает меню (добавить/убрать,
заглушить, громкость, latency). Строка маршрута выбирает активный маршрут;
`[~]` - настройки (там же компактный список устройств), `[del]` у
добавленных `R3+` - удалить, `[+]` в правом нижнем
углу - новый маршрут. Пока у пустого R# выбран только вход или только
выход, он показан пунктиром; после второго выбора - обычной линией.
При наведении на связь появляется кружок в середине
свободного от пересечений отрезка: у выхода - ближайшего к списку выходов,
у входа - самого длинного. Клик по кружку открывает диалог связи
(громкость, задержка, разорвать). Вкладка **Bluetooth** умеет `scan/pair/connect/disconnect`
через `abt` в фоне. OpenGL не нужен: только X11/Xext (XShm).

Пустой `R3` собирается в два клика: сначала выберите вход или выход -
он запомнится, затем второй, и маршрут появится в демоне. Всё остальное
делается так же, как в TUI; состояние общее.

## Если TUI не нужен

Те же действия в трёх командах:

```sh
./bin/aroute out plughw:CARD=CODEC,DEV=0
./bin/aroute in plughw:CARD=PCH,DEV=2
./bin/aroute route plughw:CARD=PCH,DEV=2 plughw:CARD=CODEC,DEV=0 -3
./bin/aroute save
```

Но основной сценарий - стартовый скрипт + `atui`.

## Что дальше

Когда этот сценарий заработал, можно добавить:

- второй выход/микширование: `a` в TUI или `aroute route`;
- виртуальный микрофон: `virtmic` (см. `README.RU.md`);
- Bluetooth: `abt connect`, затем `aroute sink add bt ...` (см.
  `README.RU.md`);
- задержку: `[`/`]` в TUI.

Полный справочник - [README.RU.md](README.RU.md). Этот файл - только
первый рабочий сценарий.
