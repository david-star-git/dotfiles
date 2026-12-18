# macglass shell surfaces. `make` builds into build/ (ignored by git),
# `make install` copies the binaries to ~/.local/bin.
#
# Needs: gcc, make, pkgconf, gtk4, gtk4-layer-shell.

CC      ?= cc
CFLAGS  ?= -O2 -g
CFLAGS  += -std=gnu11 -Wall -Wextra -Wno-unused-parameter
PKGS    := gtk4-layer-shell-0 gtk4 gio-unix-2.0 json-glib-1.0 libarchive
PKGCFLAGS := $(shell pkg-config --cflags $(PKGS))
# gtk4-layer-shell must be linked before gtk4 (it hooks libwayland).
PKGLIBS := $(shell pkg-config --libs $(PKGS))

BUILD   := build
PREFIX  ?= $(HOME)/.local

COMMON  := common/mg.c

SPOT_SRC  := spotlight/main.c spotlight/calc.c spotlight/convert.c spotlight/extras.c $(COMMON)
PANEL_SRC := control_panel/main.c control_panel/widgets.c control_panel/pages.c $(COMMON)

CAL_SRC   := calendar/main.c calendar/ics.c calendar/store.c calendar/remind.c $(COMMON)

FILES_SRC := $(wildcard files/*.c) $(COMMON)

BINS := $(BUILD)/macglass-spotlight $(BUILD)/macglass-control-panel $(BUILD)/macglass-calendar $(BUILD)/macglass-files

all: $(BINS)

$(BUILD)/macglass-spotlight: $(SPOT_SRC) $(wildcard common/*.h spotlight/*.h)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(PKGCFLAGS) -o $@ $(SPOT_SRC) $(PKGLIBS) -lm

$(BUILD)/macglass-control-panel: $(PANEL_SRC) $(wildcard common/*.h control_panel/*.h)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(PKGCFLAGS) -o $@ $(PANEL_SRC) $(PKGLIBS) -lm

$(BUILD)/macglass-calendar: $(CAL_SRC) $(wildcard common/*.h calendar/*.h)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(PKGCFLAGS) -o $@ $(CAL_SRC) $(PKGLIBS) -lm

$(BUILD)/macglass-files: $(FILES_SRC) $(wildcard common/*.h files/*.h)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(PKGCFLAGS) -o $@ $(FILES_SRC) $(PKGLIBS) -lm

# Parser test, not installed: make test
$(BUILD)/ics_test: calendar/ics_test.c calendar/ics.c calendar/ics.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(shell pkg-config --cflags glib-2.0) -o $@ calendar/ics_test.c calendar/ics.c $(shell pkg-config --libs glib-2.0)

$(BUILD)/convert_test: spotlight/convert_test.c spotlight/convert.c spotlight/convert.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(shell pkg-config --cflags glib-2.0 json-glib-1.0) -o $@ spotlight/convert_test.c spotlight/convert.c $(shell pkg-config --libs glib-2.0 json-glib-1.0) -lm

# Archive sessions: needs zip, unzip, 7z, bsdtar, python3 to build fixtures. Not part of `make test`
# because it kills processes on purpose and takes a minute: make archive-test
$(BUILD)/arcore_test: files/test/arcore_test.c files/arcore.c files/arcore.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(shell pkg-config --cflags glib-2.0 libarchive) -o $@ files/test/arcore_test.c files/arcore.c $(shell pkg-config --libs glib-2.0 libarchive)

archive-test: $(BUILD)/arcore_test
	@$(BUILD)/arcore_test

test: $(BUILD)/ics_test $(BUILD)/convert_test
	@$(BUILD)/convert_test
	@echo "built $(BUILD)/ics_test (usage: ics_test FILE.ics FROM TO)"

install: all
	install -d $(PREFIX)/bin
	install -m 755 $(BINS) $(PREFIX)/bin/

clean:
	rm -rf $(BUILD)

.PHONY: all install clean test archive-test
