# Senja Desktop (sde)
CC      ?= cc
BUILD   ?= build
CFLAGS  ?= -O2 -pipe
CFLAGS  += -std=gnu11 -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -Wno-sign-compare -Wno-format-truncation
LDFLAGS += -static -s
LDLIBS  += -lm -lutil

SRC  := $(wildcard src/*.c)
# modul yang sudah ditulis ulang dalam Rust (build.sh: RUST_MODULES="$SDE_RS", RUST_LIBS=libsenja_sde.a):
# berkas C-nya tidak dikompilasi, pustaka Rust dengan API C yang sama ditautkan
ifneq ($(RUST_MODULES),)
SRC  := $(filter-out $(patsubst senja-%,src/%.c,$(RUST_MODULES)),$(SRC))
LDLIBS := $(RUST_LIBS) $(LDLIBS)
endif
OBJ  := $(SRC:src/%.c=$(BUILD)/%.o)

# Wayland (WL = keluaran stage wayland: dep/ + gen/). Tanpa WL, sde dibangun tanpa compositor.
ifneq ($(WL),)
CFLAGS += -DSDE_WAYLAND -I$(WL)/gen -I$(WL)/dep/usr/include
OBJ    += $(BUILD)/xdg-shell-protocol.o $(BUILD)/xdg-decoration-unstable-v1-protocol.o
LDLIBS := $(WL)/dep/usr/lib/libwayland-server.a $(WL)/dep/usr/lib/libffi.a $(LDLIBS)

# window manager X11 untuk Xwayland (XCB statis dari stage wayland)
ifneq ($(wildcard $(WL)/dep/usr/lib/libxcb.a),)
CFLAGS += -DSDE_XWAYLAND
LDLIBS := $(WL)/dep/usr/lib/libxcb-composite.a $(WL)/dep/usr/lib/libxcb-xfixes.a $(WL)/dep/usr/lib/libxcb.a $(WL)/dep/usr/lib/libXau.a $(LDLIBS)
endif

$(BUILD)/%-protocol.o: $(WL)/gen/%-protocol.c | $(BUILD)
	$(CC) $(CFLAGS) -c -o $@ $<
endif

$(BUILD)/sde: $(OBJ)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)
	@ls -la $@

$(BUILD)/%.o: src/%.c $(wildcard src/*.h) | $(BUILD)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD)/font.o: CFLAGS += -Wno-unused-function
$(BUILD)/wl.o: src/xwm.inc

$(BUILD):
	mkdir -p $@

clean:
	rm -f $(BUILD)/*.o $(BUILD)/sde

.PHONY: clean
