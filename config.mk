# audioroute for alsa build configuration (suckless style)
VERSION = 0.1.0

PREFIX = /usr/local
BINDIR = $(PREFIX)/bin
SHAREDIR = $(PREFIX)/share/audioroute

CC = cc
CFLAGS = -std=c11 -O2 -g -Wall -Wextra -Wshadow
CPPFLAGS = -D_GNU_SOURCE -Isrc -Ivendor/termbox2 -Ivendor/nuklear
LDFLAGS =
LDLIBS = -lasound -lm
GUI_LDLIBS = -lX11 -lXext -lasound -lm
