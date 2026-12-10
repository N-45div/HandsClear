# Build the SurgBot QNX programs with the QNX SDP 8.0 toolchain.
#
#   source ~/qnx800/qnxsdp-env.sh
#   make                    # x86_64 (QEMU target)
#   make ARCH=aarch64le     # Raspberry Pi 5 / ARM targets

ARCH   ?= x86_64
QCC    ?= qcc
OUT    := build/$(ARCH)

CFLAGS := -Vgcc_nto$(ARCH) -O2 -g -Wall -Wextra -std=gnu11 -Icommon
LDLIBS := -lm

# Shared by every SurgBot process; log.c needs the slogger2 client library.
COMMON := common/shm.c common/rt.c common/log.c
COMMON_LIBS := -lslog2
KIN    := common/kin.c
HDRS   := common/surgbot.h common/kin.h

BINS := $(OUT)/devarm $(OUT)/armctl $(OUT)/safetymon $(OUT)/telemetry $(OUT)/aiload \
        $(OUT)/vcpu_spin $(OUT)/kin_test $(OUT)/proto_test

# Serial protocol shared with the ESP32 firmware (header only).
PROTO  := ../firmware/surgbot_arm/sbproto.h

all: $(BINS)

$(OUT):
	mkdir -p $@

$(OUT)/devarm: devarm/devarm.c $(COMMON) $(KIN) $(HDRS) $(PROTO) | $(OUT)
	$(QCC) $(CFLAGS) -I../firmware/surgbot_arm -o $@ devarm/devarm.c $(COMMON) $(KIN) $(LDLIBS) $(COMMON_LIBS)

$(OUT)/armctl: armctl/armctl.c $(COMMON) $(KIN) $(HDRS) | $(OUT)
	$(QCC) $(CFLAGS) -o $@ armctl/armctl.c $(COMMON) $(KIN) $(LDLIBS) $(COMMON_LIBS)

$(OUT)/safetymon: safetymon/safetymon.c $(COMMON) $(HDRS) | $(OUT)
	$(QCC) $(CFLAGS) -o $@ safetymon/safetymon.c $(COMMON) $(LDLIBS) $(COMMON_LIBS)

$(OUT)/telemetry: telemetry/telemetry.c $(COMMON) $(HDRS) | $(OUT)
	$(QCC) $(CFLAGS) -o $@ telemetry/telemetry.c $(COMMON) $(LDLIBS) $(COMMON_LIBS) -lsocket

$(OUT)/aiload: aiload/aiload.c $(COMMON) $(HDRS) | $(OUT)
	$(QCC) $(CFLAGS) -o $@ aiload/aiload.c $(COMMON) $(LDLIBS) $(COMMON_LIBS)

$(OUT)/vcpu_spin: vcpuspin/vcpu_spin.c | $(OUT)
	$(QCC) $(CFLAGS) -o $@ vcpuspin/vcpu_spin.c

$(OUT)/kin_test: tests/kin_test.c $(KIN) $(HDRS) | $(OUT)
	$(QCC) $(CFLAGS) -o $@ tests/kin_test.c $(KIN) $(LDLIBS)

$(OUT)/proto_test: tests/proto_test.c $(PROTO) | $(OUT)
	$(QCC) $(CFLAGS) -I../firmware/surgbot_arm -o $@ tests/proto_test.c

clean:
	rm -rf build

.PHONY: all clean
