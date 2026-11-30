# presencelock (C). Sources in src/, tests in tests/, strict build rules in strict.mk.
#   make                 build/presencelock, build/reactcam-face (face-following camera frames on stdout)
#   make check           unit tests under ASan + UBSan (niced, one job at a time)
#   make install DEST=~/.local/state/presencelock
# BUILD=dir puts the objects elsewhere (setup.sh builds in a temporary directory).
HERE := $(dir $(realpath $(lastword $(MAKEFILE_LIST))))
include $(HERE)strict.mk

BUILD ?= $(HERE)build
DEST ?= $(HOME)/.local/state/presencelock
PKGS := wayland-client libpulse libsystemd
# -isystem: the wayland-scanner header is generated code, not ours to fix
CFLAGS := $(STRICT_CFLAGS) -isystem $(BUILD) -I$(HERE)src -I$(HERE)tests $(shell pkg-config --cflags $(PKGS))
LIBS := $(shell pkg-config --libs $(PKGS)) -lonnxruntime -lm
PROTO_XML := /usr/share/wayland-protocols/staging/ext-idle-notify/ext-idle-notify-v1.xml
PROTO := ext-idle-notify-v1

MODULES := image detect camera logic sys idle follow
OBJS := $(MODULES:%=$(BUILD)/%.o) $(BUILD)/main.o $(BUILD)/$(PROTO)-protocol.o
RCF_OBJS := $(BUILD)/reactcam-face.o $(BUILD)/image.o $(BUILD)/detect.o $(BUILD)/camera.o $(BUILD)/follow.o
TESTS := test_image test_logic test_sys test_detect test_follow
MODEL := $(HERE)yunet_presence.onnx

.PHONY: all check install clean
all: $(BUILD)/presencelock $(BUILD)/reactcam-face $(BUILD)/pl-probe

$(BUILD):
	mkdir -p $@

$(BUILD)/$(PROTO)-client-protocol.h: $(PROTO_XML) | $(BUILD)
	wayland-scanner client-header $< $@
$(BUILD)/$(PROTO)-protocol.c: $(PROTO_XML) | $(BUILD)
	wayland-scanner private-code $< $@
$(BUILD)/$(PROTO)-protocol.o: $(BUILD)/$(PROTO)-protocol.c
	$(CC) $(GENERATED_CFLAGS) -c $< -o $@

$(BUILD)/%.o: $(HERE)src/%.c $(wildcard $(HERE)src/*.h) $(BUILD)/$(PROTO)-client-protocol.h | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/presencelock: $(OBJS)
	$(CC) $(STRICT_LDFLAGS) $^ $(LIBS) -o $@

# reactcam-face: the face-following camera helper (same camera and detector code)
$(BUILD)/reactcam-face: $(RCF_OBJS)
	$(CC) $(STRICT_LDFLAGS) $^ -lonnxruntime -lm -o $@

# pl-probe: the pixel + detector path on a raw BGR frame (tests/parity.sh)
$(BUILD)/pl-probe: $(HERE)tools/pl-probe.c $(BUILD)/image.o $(BUILD)/detect.o
	$(CC) $(CFLAGS) $(STRICT_LDFLAGS) $^ $(LIBS) -o $@

# Tests: every module compiled again with the sanitizers, each test its own program.
$(BUILD)/san:
	mkdir -p $@
$(BUILD)/san/%.o: $(HERE)src/%.c $(wildcard $(HERE)src/*.h) $(BUILD)/$(PROTO)-client-protocol.h | $(BUILD)/san
	$(CC) $(CFLAGS) $(SAN_FLAGS) -c $< -o $@
$(BUILD)/san/test_%: $(HERE)tests/test_%.c $(MODULES:%=$(BUILD)/san/%.o) $(BUILD)/$(PROTO)-protocol.o
	$(CC) $(CFLAGS) $(SAN_FLAGS) $^ $(LIBS) -o $@

check: $(TESTS:%=$(BUILD)/san/%)
	@for t in $(TESTS); do \
	    PRESENCE_TEST_MODEL=$(MODEL) ASAN_OPTIONS=detect_leaks=1 nice $(BUILD)/san/$$t || exit 1; \
	done

# the programs look for their model next to themselves
install: $(BUILD)/presencelock $(BUILD)/reactcam-face
	install -D -m 755 -t $(DEST) $(BUILD)/presencelock $(BUILD)/reactcam-face
	install -D -m 644 -t $(DEST) $(HERE)yunet_presence.onnx $(HERE)yunet_faces.onnx

clean:
	rm -rf $(BUILD)
