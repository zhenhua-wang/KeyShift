# KeyShift - key remapper for Linux (X11 / Wayland / GNOME / KDE / wlroots)
#
#   make                      build ./keyshift (optional backends auto-detected)
#   make test                 engine tests against examples/config.conf
#   make integration-test     end to end through uinput (stop your keyshift first)
#   make install              install binary, systemd user unit, udev rule, libinput quirk (needs root)
#   make install-gnome-extension   install the GNOME Shell extension for the current user
#
# Disable optional backends with: make X11=0 WAYLAND=0 SDBUS=0

PREFIX     ?= /usr/local
BINDIR     ?= $(PREFIX)/bin
DESTDIR    ?=
PKG_CONFIG ?= pkg-config
CC         ?= cc

CFLAGS  ?= -O2 -g
CFLAGS  += -std=gnu11 -Wall -Wextra -Wno-unused-parameter -Isrc -Ibuild
LDLIBS  :=

has = $(shell $(PKG_CONFIG) --exists $(1) 2>/dev/null && echo 1 || echo 0)

X11     ?= $(call has,xcb)
WAYLAND ?= $(call has,wayland-client)
SDBUS   ?= $(call has,libsystemd)

SRCS := src/main.c src/util.c src/keys.c src/config.c src/engine.c src/output.c \
        src/device.c src/win_x11.c src/win_wlr.c src/win_dbus.c
GEN  := build/keynames.h

ifeq ($(X11),1)
CFLAGS += -DHAVE_X11 $(shell $(PKG_CONFIG) --cflags xcb)
LDLIBS += $(shell $(PKG_CONFIG) --libs xcb)
endif
ifeq ($(SDBUS),1)
CFLAGS += -DHAVE_SDBUS $(shell $(PKG_CONFIG) --cflags libsystemd)
LDLIBS += $(shell $(PKG_CONFIG) --libs libsystemd)
endif
ifeq ($(WAYLAND),1)
WLR_XML := protocol/wlr-foreign-toplevel-management-unstable-v1.xml
WLR_H   := build/wlr-foreign-toplevel-management-unstable-v1-client-protocol.h
WLR_C   := build/wlr-foreign-toplevel-management-unstable-v1-protocol.c
CFLAGS  += -DHAVE_WAYLAND $(shell $(PKG_CONFIG) --cflags wayland-client)
LDLIBS  += $(shell $(PKG_CONFIG) --libs wayland-client)
GEN     += $(WLR_H)
SRCS    += $(WLR_C)
endif

OBJS := $(patsubst %.c,build/%.o,$(notdir $(SRCS)))
vpath %.c src build

all: keyshift

build:
	@mkdir -p build

build/keynames.h: tools/gen-keynames.sh | build
	sh tools/gen-keynames.sh > $@

$(WLR_H): $(WLR_XML) | build
	wayland-scanner client-header $< $@
$(WLR_C): $(WLR_XML) | build
	wayland-scanner private-code $< $@

build/%.o: %.c src/keyshift.h $(GEN) | build
	$(CC) $(CFLAGS) -c -o $@ $<

keyshift: $(OBJS)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)
	@echo "built keyshift (X11=$(X11) WAYLAND=$(WAYLAND) SDBUS=$(SDBUS))"

TEST_OBJS := build/test_engine.o build/util.o build/keys.o build/config.o build/engine.o build/output.o

build/test_engine.o: tests/test_engine.c src/keyshift.h $(GEN) | build
	$(CC) $(CFLAGS) -c -o $@ $<

build/test_engine: $(TEST_OBJS)
	$(CC) $(LDFLAGS) -o $@ $^

test: build/test_engine
	./build/test_engine

build/fake_kbd build/evread: build/%: tests/%.c build/util.o build/keys.o | build
	$(CC) $(CFLAGS) -o $@ $^

integration-test: keyshift build/fake_kbd build/evread
	./tests/integration.sh

install: keyshift
	install -Dm755 keyshift $(DESTDIR)$(BINDIR)/keyshift
	install -Dm644 extras/systemd/keyshift.service $(DESTDIR)$(PREFIX)/lib/systemd/user/keyshift.service
	sed -i 's|@BINDIR@|$(BINDIR)|' $(DESTDIR)$(PREFIX)/lib/systemd/user/keyshift.service
	install -Dm644 extras/udev/70-keyshift-uinput.rules $(DESTDIR)/etc/udev/rules.d/70-keyshift-uinput.rules
	install -Dm644 extras/libinput/30-keyshift.quirks $(DESTDIR)/usr/share/libinput/30-keyshift.quirks

uninstall:
	rm -f $(DESTDIR)$(BINDIR)/keyshift $(DESTDIR)$(PREFIX)/lib/systemd/user/keyshift.service \
	      $(DESTDIR)/etc/udev/rules.d/70-keyshift-uinput.rules \
	      $(DESTDIR)/usr/share/libinput/30-keyshift.quirks

GNOME_EXT_UUID := keyshift@keyshift.github.io
GNOME_EXT_DIR  ?= $(HOME)/.local/share/gnome-shell/extensions/$(GNOME_EXT_UUID)

install-gnome-extension:
	install -Dm644 extras/gnome-shell/$(GNOME_EXT_UUID)/metadata.json $(GNOME_EXT_DIR)/metadata.json
	install -Dm644 extras/gnome-shell/$(GNOME_EXT_UUID)/extension.js $(GNOME_EXT_DIR)/extension.js
	-gnome-extensions enable $(GNOME_EXT_UUID)
	@echo "GNOME extension installed. On Wayland, log out and back in to load it."

clean:
	rm -rf build keyshift

.PHONY: all test integration-test install uninstall install-gnome-extension clean
