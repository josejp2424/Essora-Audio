CC ?= gcc
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2 -pipe -std=gnu11
CPPFLAGS ?=
LDFLAGS ?=
PREFIX ?= /usr
BINDIR ?= $(PREFIX)/bin
DATADIR ?= $(PREFIX)/share
SYSCONFDIR ?= /etc
DESTDIR ?=
VERSION := 0.3.2

GTK_CFLAGS := $(shell $(PKG_CONFIG) --cflags gtk+-3.0)
GTK_LIBS := $(shell $(PKG_CONFIG) --libs gtk+-3.0)
WARNINGS := -Wall -Wextra -Wformat=2 -Wshadow -Wpointer-arith -Wstrict-prototypes

all: essora-audio

essora-audio: src/essora-audio.c
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARNINGS) $(GTK_CFLAGS) -o $@ $< $(LDFLAGS) $(GTK_LIBS)

install: essora-audio
	install -Dm755 essora-audio $(DESTDIR)$(BINDIR)/essora-audio
	install -Dm644 data/essora-audio.desktop $(DESTDIR)$(DATADIR)/applications/essora-audio.desktop
	install -Dm644 data/essora-audio.svg $(DESTDIR)$(DATADIR)/icons/hicolor/scalable/apps/essora-audio.svg
	install -Dm644 data/essora-audio-autostart.desktop $(DESTDIR)$(SYSCONFDIR)/xdg/autostart/essora-audio.desktop
	mkdir -p $(DESTDIR)$(DATADIR)/essora-audio/locale
	cp -a data/locale/*.lang $(DESTDIR)$(DATADIR)/essora-audio/locale/
	mkdir -p $(DESTDIR)$(DATADIR)/essora-audio/tray
	cp -a data/tray/*.svg $(DESTDIR)$(DATADIR)/essora-audio/tray/

uninstall:
	rm -f $(DESTDIR)$(BINDIR)/essora-audio
	rm -f $(DESTDIR)$(DATADIR)/applications/essora-audio.desktop
	rm -f $(DESTDIR)$(DATADIR)/icons/hicolor/scalable/apps/essora-audio.svg
	rm -f $(DESTDIR)$(SYSCONFDIR)/xdg/autostart/essora-audio.desktop
	rm -rf $(DESTDIR)$(DATADIR)/essora-audio

clean:
	rm -f essora-audio
	rm -rf build dist

check-deps:
	@$(PKG_CONFIG) --exists gtk+-3.0 || { echo "GTK3 development files were not found."; exit 1; }
	@command -v gcc >/dev/null || { echo "gcc was not found."; exit 1; }

.PHONY: all install uninstall clean check-deps
