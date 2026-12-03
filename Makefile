# AndView for Windows. Build from the "MSYS2 UCRT64" shell; see README.md for the packages.
CC       = gcc
PKGS     = gtk+-3.0 libexif libtiff-4 libpng
CFLAGS  ?= -O2 -g
# _FILE_OFFSET_BITS: fseeko() past 2 GB, for long videos
CFLAGS  += -std=gnu11 -Wall -Wextra -Wno-unused-parameter -D_FILE_OFFSET_BITS=64 $(shell pkg-config --cflags $(PKGS))
LDLIBS   = $(shell pkg-config --libs $(PKGS)) -ljpeg -lm -lole32 -luuid -lshell32 -lshlwapi -lgdi32 -ldwmapi -ladvapi32
VERSION := $(shell sed -n 's/^.define APP_VERSION "\(.*\)"/\1/p' src/common.h)
comma   := ,
VER_NUM := $(subst .,$(comma),$(VERSION)),0,0

SRC = $(wildcard src/*.c)
LIB = $(filter-out build/main.o,$(SRC:src/%.c=build/%.o))
OBJ = build/main.o $(LIB) build/resources.o build/andview.res.o

andview.exe: $(OBJ)
	$(CC) -mwindows -o $@ $(OBJ) $(LDLIBS)

build/%.o: src/%.c src/common.h | build
	$(CC) $(CFLAGS) -c $< -o $@

build:
	mkdir -p build

# the window icons are compiled into the program
build/resources.c: data/andview.gresource.xml $(wildcard data/icons/hicolor/*/apps/andview.png) | build
	glib-compile-resources --sourcedir=data --generate-source --target=$@ $<

build/resources.o: build/resources.c
	$(CC) $(CFLAGS) -c $< -o $@

# what Explorer shows: icon and version
build/andview.res.o: data/andview.rc data/andview.ico data/andview.manifest src/common.h | build
	windres -I data -DVER_NUM=$(VER_NUM) '-DVER_STR=\"$(VERSION)\"' $< -O coff -o $@

# dist/: portable zip and installer, with every library inside
dist: andview.exe
	packaging/build-windows.sh

clean:
	rm -rf build andview.exe

bench: $(LIB)
	$(CC) $(CFLAGS) -Isrc tests/bench.c $(LIB) -o build/bench.exe $(LDLIBS)
	./build/bench.exe

check: $(LIB)
	$(CC) $(CFLAGS) -Isrc tests/windows.c $(LIB) -o build/check.exe $(LDLIBS)
	./build/check.exe

.PHONY: dist clean bench check
