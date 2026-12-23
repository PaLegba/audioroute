include config.mk

BINS = bin/arouted bin/aroute bin/atui bin/abt
GUI = bin/agui
SCRIPTS = scripts/alsa-discover scripts/alsa-switcher scripts/aurouter \
          scripts/alsa-watchdog scripts/alsa-input scripts/audioroute-start
DISTNAME = audioroute-for-alsa-V$(VERSION)

all: $(BINS)

gui: $(GUI)

bin:
	mkdir -p bin

bin/%: src/%.c src/common.c src/common.h src/audio.h | bin
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ src/$*.c src/common.c \
		$(LDFLAGS) $(LDLIBS)

bin/abt: LDLIBS =

bin/aroute: LDLIBS = -lasound

bin/aroute: src/aroute.c src/common.c src/devices.c src/common.h | bin
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ src/aroute.c src/common.c \
		src/devices.c $(LDFLAGS) $(LDLIBS)

bin/atui: src/atui.c src/common.c src/devices.c src/ui_model.c src/common.h \
          src/ui_model.h vendor/termbox2/termbox2.h | bin
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ src/atui.c src/common.c \
		src/devices.c src/ui_model.c $(LDFLAGS) $(LDLIBS)

bin/agui: src/agui.c src/common.c src/devices.c src/ui_model.c src/common.h \
          src/ui_model.h vendor/nuklear/nuklear.h vendor/nuklear/nuklear_rawfb.h \
          vendor/nuklear/nuklear_xlib.h vendor/nuklear/Roboto-Regular.ttf | bin
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ src/agui.c src/common.c \
		src/devices.c src/ui_model.c $(LDFLAGS) $(GUI_LDLIBS)

bin/test_audio: tests/test_audio.c src/audio.h | bin
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ tests/test_audio.c -lm

test: bin/test_audio
	./bin/test_audio

install: all
	mkdir -p $(DESTDIR)$(BINDIR) $(DESTDIR)$(SHAREDIR)
	for b in $(BINS); do install -m 755 $$b $(DESTDIR)$(BINDIR)/; done
	for s in $(SCRIPTS); do install -m 755 $$s $(DESTDIR)$(BINDIR)/; done
	install -m 644 config/asound.conf \
		$(DESTDIR)$(SHAREDIR)/asound.conf
	install -m 644 config/router.conf.example \
		$(DESTDIR)$(SHAREDIR)/router.conf.example

install-gui: gui
	mkdir -p $(DESTDIR)$(BINDIR) $(DESTDIR)$(SHAREDIR)
	install -m 755 bin/agui $(DESTDIR)$(BINDIR)/agui
	install -m 644 vendor/nuklear/Roboto-Regular.ttf \
		$(DESTDIR)$(SHAREDIR)/Roboto-Regular.ttf

uninstall:
	for b in $(BINS); do rm -f $(DESTDIR)$(BINDIR)/`basename $$b`; done
	rm -f $(DESTDIR)$(BINDIR)/agui
	for s in $(SCRIPTS); do rm -f $(DESTDIR)$(BINDIR)/`basename $$s`; done
	rm -rf $(DESTDIR)$(SHAREDIR)

dist:
	git archive --format=tar.gz --prefix=$(DISTNAME)/ -o $(DISTNAME).tar.gz HEAD

clean:
	rm -rf bin
	rm -f $(DISTNAME).tar.gz

.PHONY: all gui test install install-gui uninstall clean dist
