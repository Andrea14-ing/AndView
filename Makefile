CC      ?= gcc
PKGS    = gtk+-3.0 libexif libtiff-4 libpng
CFLAGS  ?= -O2 -g
CFLAGS  += -std=gnu11 -Wall -Wextra -Wno-unused-parameter $(shell pkg-config --cflags $(PKGS))
LDLIBS  = $(shell pkg-config --libs $(PKGS)) -ljpeg -lm
PREFIX  ?= $(HOME)/.local

SRC = $(wildcard src/*.c)
OBJ = $(SRC:src/%.c=build/%.o) build/resources.o
ICON_SIZES = 16 24 32 48 64 128 256 512

andview: $(OBJ)
	$(CC) -o $@ $(OBJ) $(LDLIBS)

build/%.o: src/%.c src/common.h | build
	$(CC) $(CFLAGS) -c $< -o $@

build:
	mkdir -p build

# the window icon is compiled into the binary
build/resources.c: data/andview.gresource.xml $(wildcard data/icons/hicolor/*/apps/andview.png) | build
	glib-compile-resources --sourcedir=data --generate-source --target=$@ $<

build/resources.o: build/resources.c
	$(CC) $(CFLAGS) -c $< -o $@

install: andview
	install -Dm755 andview $(DESTDIR)$(PREFIX)/bin/andview
	install -Dm644 andview.desktop $(DESTDIR)$(PREFIX)/share/applications/andview.desktop
	sed -i 's|^Exec=.*|Exec=$(PREFIX)/bin/andview %f|' $(DESTDIR)$(PREFIX)/share/applications/andview.desktop
	for s in $(ICON_SIZES); do \
		install -Dm644 data/icons/hicolor/$${s}x$${s}/apps/andview.png \
			$(DESTDIR)$(PREFIX)/share/icons/hicolor/$${s}x$${s}/apps/andview.png; \
	done
	-[ -z "$(DESTDIR)" ] && gtk-update-icon-cache -q -t $(PREFIX)/share/icons/hicolor 2>/dev/null; true

uninstall:
	rm -f $(PREFIX)/bin/andview $(PREFIX)/share/applications/andview.desktop
	for s in $(ICON_SIZES); do rm -f $(PREFIX)/share/icons/hicolor/$${s}x$${s}/apps/andview.png; done

clean:
	rm -rf build andview

deb:
	packaging/build-deb.sh

appimage:
	packaging/build-appimage.sh

bench: $(filter-out build/main.o build/resources.o,$(OBJ))
	$(CC) $(CFLAGS) -Isrc tests/bench.c $(filter-out build/main.o build/resources.o,$(OBJ)) -o build/bench $(LDLIBS)
	./build/bench

.PHONY: install uninstall clean bench deb appimage
