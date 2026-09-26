# SPDX-License-Identifier: MIT
CC ?= cc
PKG_CONFIG ?= pkg-config
PREFIX ?= /usr
BINDIR ?= $(PREFIX)/bin
DATADIR ?= $(PREFIX)/share
BUILD_DIR ?= build
CORE_ROOT ?=
LAYER_ROOT ?=

BASE_CPPFLAGS = -D_FORTIFY_SOURCE=3 -DSURFACE_DATADIR='"$(DATADIR)/synapse-surface"'
BASE_CFLAGS = -O2 -g -std=c17 -Wall -Wextra -Wpedantic -Werror -fstack-protector-strong -fPIE -march=x86-64 -mtune=generic
BASE_LDFLAGS = -Wl,-z,relro,-z,now -pie

ifeq ($(strip $(CORE_ROOT)),)
CORE_CFLAGS = $(shell $(PKG_CONFIG) --cflags synapse-core)
CORE_LIBS = $(shell $(PKG_CONFIG) --libs synapse-core)
else
CORE_CFLAGS = -I$(CORE_ROOT)$(PREFIX)/include
CORE_LIBS = -L$(CORE_ROOT)$(PREFIX)/lib -lsynapse-core
endif

ifeq ($(strip $(LAYER_ROOT)),)
LAYER_CFLAGS = $(shell $(PKG_CONFIG) --cflags gtk-layer-shell-0)
LAYER_LIBS = $(shell $(PKG_CONFIG) --libs gtk-layer-shell-0)
else
LAYER_CFLAGS = -I$(LAYER_ROOT)$(PREFIX)/include
LAYER_LIBS = -L$(LAYER_ROOT)$(PREFIX)/lib -lgtk-layer-shell
endif
HOST_PKGS = gtk+-3.0 vte-2.91

CPPFLAGS ?=
CFLAGS ?=
LDFLAGS ?=
LDLIBS ?=

TARGET = $(BUILD_DIR)/synapse-surface
OBJECT = $(BUILD_DIR)/synapse_surface.o

.PHONY: all clean test install
all: $(TARGET)

$(BUILD_DIR):
	install -d -m 0755 "$@"

$(OBJECT): src/synapse_surface.c | $(BUILD_DIR)
	$(CC) $(BASE_CPPFLAGS) $(CPPFLAGS) $(BASE_CFLAGS) $(CFLAGS) $(CORE_CFLAGS) $(LAYER_CFLAGS) \
		$(shell $(PKG_CONFIG) --cflags json-c $(HOST_PKGS)) -c -o "$@" "$<"

$(TARGET): $(OBJECT)
	$(CC) -o "$@" "$<" $(BASE_LDFLAGS) $(LDFLAGS) $(CORE_LIBS) \
		$(shell $(PKG_CONFIG) --libs json-c $(HOST_PKGS)) $(LAYER_LIBS) $(LDLIBS)

test: $(TARGET)
	python3 -B tests/test_distribution.py
	LD_LIBRARY_PATH="$(LAYER_ROOT)$(PREFIX)/lib:$(CORE_ROOT)$(PREFIX)/lib$${LD_LIBRARY_PATH:+:$${LD_LIBRARY_PATH}}" \
		./tests/run.sh "$(abspath $(TARGET))"

install: $(TARGET)
	install -D -m 0755 "$(TARGET)" "$(DESTDIR)$(BINDIR)/synapse-surface"
	install -D -m 0644 data/provider.json "$(DESTDIR)$(DATADIR)/synapse-surface/provider.json"
	install -D -m 0644 data/60-synapse-surface.conf "$(DESTDIR)$(DATADIR)/synapse-surface/60-synapse-surface.conf"
	install -D -m 0644 README.md "$(DESTDIR)$(DATADIR)/doc/synapse-surface/README.md"
	install -D -m 0644 CHANGELOG.md "$(DESTDIR)$(DATADIR)/doc/synapse-surface/CHANGELOG.md"
	install -D -m 0644 LICENSE "$(DESTDIR)$(DATADIR)/licenses/synapse-surface/LICENSE"
	install -D -m 0644 docs/LICENSE-AUTHORITY.md "$(DESTDIR)$(DATADIR)/doc/synapse-surface/LICENSE-AUTHORITY.md"

clean:
	rm -rf "$(BUILD_DIR)"
