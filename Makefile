CC ?= cc
PKG_CONFIG ?= pkg-config
PREFIX ?= /usr
BINDIR ?= $(PREFIX)/bin
DATADIR ?= $(PREFIX)/share
BUILD_DIR ?= build
CORE_ROOT ?=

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
	$(CC) $(BASE_CPPFLAGS) $(CPPFLAGS) $(BASE_CFLAGS) $(CFLAGS) $(CORE_CFLAGS) \
		$(shell $(PKG_CONFIG) --cflags json-c) -c -o "$@" "$<"

$(TARGET): $(OBJECT)
	$(CC) -o "$@" "$<" $(BASE_LDFLAGS) $(LDFLAGS) $(CORE_LIBS) \
		$(shell $(PKG_CONFIG) --libs json-c) $(LDLIBS)

test: $(TARGET)
	LD_LIBRARY_PATH="$(CORE_ROOT)$(PREFIX)/lib$${LD_LIBRARY_PATH:+:$${LD_LIBRARY_PATH}}" \
		./tests/run.sh "$(abspath $(TARGET))"

install: $(TARGET)
	install -D -m 0755 "$(TARGET)" "$(DESTDIR)$(BINDIR)/synapse-surface"
	install -D -m 0644 data/provider.json "$(DESTDIR)$(DATADIR)/synapse-surface/provider.json"
	install -D -m 0644 data/60-synapse-surface.conf "$(DESTDIR)$(DATADIR)/synapse-surface/60-synapse-surface.conf"
	install -D -m 0644 README.md "$(DESTDIR)$(DATADIR)/doc/synapse-surface/README.md"
	install -D -m 0644 CHANGELOG.md "$(DESTDIR)$(DATADIR)/doc/synapse-surface/CHANGELOG.md"
	install -D -m 0644 LICENSE "$(DESTDIR)$(DATADIR)/licenses/synapse-surface/LICENSE"

clean:
	rm -rf "$(BUILD_DIR)"
