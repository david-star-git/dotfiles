# macglass shell surfaces. `make` builds into build/ (ignored by git),
# `make install` copies the binaries to ~/.local/bin.
#
# Needs: gcc, make, pkgconf, gtk4, gtk4-layer-shell.

CC      ?= cc
CFLAGS  ?= -O2 -g
CFLAGS  += -std=gnu11 -Wall -Wextra -Wno-unused-parameter
PKGS    := gtk4-layer-shell-0 gtk4 gio-unix-2.0 json-glib-1.0
PKGCFLAGS := $(shell pkg-config --cflags $(PKGS))
# gtk4-layer-shell must be linked before gtk4 (it hooks libwayland).
PKGLIBS := $(shell pkg-config --libs $(PKGS))

BUILD   := build
PREFIX  ?= $(HOME)/.local

COMMON  := common/mg.c

SPOT_SRC  := spotlight/main.c spotlight/calc.c $(COMMON)
PANEL_SRC := control_panel/main.c control_panel/widgets.c control_panel/pages.c $(COMMON)

BINS := $(BUILD)/macglass-spotlight $(BUILD)/macglass-control-panel

all: $(BINS)

$(BUILD)/macglass-spotlight: $(SPOT_SRC) $(wildcard common/*.h spotlight/*.h)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(PKGCFLAGS) -o $@ $(SPOT_SRC) $(PKGLIBS) -lm

$(BUILD)/macglass-control-panel: $(PANEL_SRC) $(wildcard common/*.h control_panel/*.h)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(PKGCFLAGS) -o $@ $(PANEL_SRC) $(PKGLIBS) -lm

install: all
	install -d $(PREFIX)/bin
	install -m 755 $(BINS) $(PREFIX)/bin/

clean:
	rm -rf $(BUILD)

.PHONY: all install clean
