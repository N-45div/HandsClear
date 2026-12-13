# Build the SurgBot QNX programs with the QNX SDP 8.0 toolchain.
#
#   source ~/qnx800/qnxsdp-env.sh
#   make                    # x86_64 (QEMU target)
#   make ARCH=aarch64le     # Raspberry Pi 5 / ARM targets
#   make check              # unit tests on the build machine (host cc)

ARCH   ?= x86_64
QCC    ?= qcc
OUT    := build/$(ARCH)

CFLAGS := -Vgcc_nto$(ARCH) -O2 -g -Wall -Wextra -std=gnu11 -Icommon
LDLIBS := -lm

# Shared by every SurgBot process; log.c needs the slogger2 client library.
COMMON := common/shm.c common/rt.c common/log.c
COMMON_LIBS := -lslog2
KIN    := common/kin.c
HDRS   := common/surgbot.h common/kin.h common/lease.h common/diarylib.h
LEASE  := common/lease.c
REARM  := common/rearm.c
ROSTER := common/roster.c
RELAY  := common/relay.c
DIARY  := common/diarylib.c

BINS := $(OUT)/devarm $(OUT)/armctl $(OUT)/safetymon $(OUT)/telemetry $(OUT)/aiload \
        $(OUT)/vcpu_spin $(OUT)/kin_test $(OUT)/proto_test $(OUT)/lease_test $(OUT)/rearm_test \
        $(OUT)/arm_test $(OUT)/cell $(OUT)/vision $(OUT)/roster_test $(OUT)/relay_test $(OUT)/diary $(OUT)/diary_test $(OUT)/vision_send

# Serial protocol shared with the ESP32 firmware (header only).
PROTO  := ../firmware/surgbot_arm/sbproto.h

all: $(BINS)

$(OUT):
	mkdir -p $@

$(OUT)/devarm: devarm/devarm.c $(COMMON) $(KIN) $(LEASE) $(REARM) $(DIARY) common/rearm.h $(HDRS) $(PROTO) | $(OUT)
	$(QCC) $(CFLAGS) -I../firmware/surgbot_arm -o $@ devarm/devarm.c $(COMMON) $(KIN) $(LEASE) $(REARM) $(DIARY) $(LDLIBS) $(COMMON_LIBS) -lsecpol

$(OUT)/armctl: armctl/armctl.c $(COMMON) $(KIN) $(HDRS) $(PROTO) | $(OUT)
	$(QCC) $(CFLAGS) -I../firmware/surgbot_arm -o $@ armctl/armctl.c $(COMMON) $(KIN) $(LDLIBS) $(COMMON_LIBS)

$(OUT)/safetymon: safetymon/safetymon.c $(COMMON) $(HDRS) | $(OUT)
	$(QCC) $(CFLAGS) -o $@ safetymon/safetymon.c $(COMMON) $(LDLIBS) $(COMMON_LIBS)

$(OUT)/telemetry: telemetry/telemetry.c $(COMMON) $(KIN) $(HDRS) | $(OUT)
	$(QCC) $(CFLAGS) -o $@ telemetry/telemetry.c $(COMMON) $(KIN) $(LDLIBS) $(COMMON_LIBS) -lsocket

$(OUT)/aiload: aiload/aiload.c $(COMMON) $(HDRS) | $(OUT)
	$(QCC) $(CFLAGS) -o $@ aiload/aiload.c $(COMMON) $(LDLIBS) $(COMMON_LIBS)

$(OUT)/vcpu_spin: vcpuspin/vcpu_spin.c | $(OUT)
	$(QCC) $(CFLAGS) -o $@ vcpuspin/vcpu_spin.c

$(OUT)/kin_test: tests/kin_test.c $(KIN) $(HDRS) | $(OUT)
	$(QCC) $(CFLAGS) -o $@ tests/kin_test.c $(KIN) $(LDLIBS)

$(OUT)/proto_test: tests/proto_test.c $(PROTO) | $(OUT)
	$(QCC) $(CFLAGS) -I../firmware/surgbot_arm -o $@ tests/proto_test.c

$(OUT)/lease_test: tests/lease_test.c $(LEASE) common/lease.h | $(OUT)
	$(QCC) $(CFLAGS) -o $@ tests/lease_test.c $(LEASE)

$(OUT)/rearm_test: tests/rearm_test.c $(REARM) common/rearm.h common/surgbot.h $(PROTO) | $(OUT)
	$(QCC) $(CFLAGS) -I../firmware/surgbot_arm -o $@ tests/rearm_test.c $(REARM)

$(OUT)/cell: cell/cell.c $(COMMON) $(ROSTER) $(DIARY) common/roster.h $(HDRS) | $(OUT)
	$(QCC) $(CFLAGS) -o $@ cell/cell.c $(COMMON) $(ROSTER) $(DIARY) $(LDLIBS) $(COMMON_LIBS) -lsecpol

$(OUT)/vision: vision/vision.c $(COMMON) $(RELAY) common/relay.h $(HDRS) | $(OUT)
	$(QCC) $(CFLAGS) -o $@ vision/vision.c $(COMMON) $(RELAY) $(LDLIBS) $(COMMON_LIBS) -lsocket -lsecpol

$(OUT)/vision_send: tests/vision_send.c | $(OUT)
	$(QCC) $(CFLAGS) -o $@ tests/vision_send.c -lsocket

$(OUT)/relay_test: tests/relay_test.c $(RELAY) common/relay.h | $(OUT)
	$(QCC) $(CFLAGS) -o $@ tests/relay_test.c $(RELAY)

$(OUT)/diary: diary/diary.c $(COMMON) $(DIARY) $(HDRS) | $(OUT)
	$(QCC) $(CFLAGS) -o $@ diary/diary.c $(COMMON) $(DIARY) $(LDLIBS) $(COMMON_LIBS) -lsecpol

$(OUT)/diary_test: tests/diary_test.c $(DIARY) $(HDRS) | $(OUT)
	$(QCC) $(CFLAGS) -o $@ tests/diary_test.c $(DIARY)

$(OUT)/roster_test: tests/roster_test.c $(ROSTER) common/roster.h | $(OUT)
	$(QCC) $(CFLAGS) -o $@ tests/roster_test.c $(ROSTER)

$(OUT)/arm_test: tests/arm_test.c common/surgbot.h common/rt.c common/shm.c | $(OUT)
	$(QCC) $(CFLAGS) -o $@ tests/arm_test.c common/rt.c common/shm.c

# The tests that make no QNX calls also run on the build machine:
#   make check
HOSTCC  ?= cc
HOSTOUT := build/host
HOSTCFLAGS := -O2 -Wall -Wextra -std=gnu11 -Icommon -I../firmware/surgbot_arm

check:
	mkdir -p $(HOSTOUT)
	$(HOSTCC) $(HOSTCFLAGS) -o $(HOSTOUT)/kin_test tests/kin_test.c $(KIN) -lm
	$(HOSTCC) $(HOSTCFLAGS) -o $(HOSTOUT)/proto_test tests/proto_test.c
	$(HOSTCC) $(HOSTCFLAGS) -o $(HOSTOUT)/lease_test tests/lease_test.c $(LEASE)
	$(HOSTCC) $(HOSTCFLAGS) -o $(HOSTOUT)/rearm_test tests/rearm_test.c $(REARM)
	$(HOSTCC) $(HOSTCFLAGS) -o $(HOSTOUT)/roster_test tests/roster_test.c $(ROSTER)
	$(HOSTCC) $(HOSTCFLAGS) -o $(HOSTOUT)/diary_test tests/diary_test.c $(DIARY)
	$(HOSTCC) $(HOSTCFLAGS) -o $(HOSTOUT)/relay_test tests/relay_test.c $(RELAY)
	$(HOSTOUT)/roster_test
	$(HOSTOUT)/diary_test
	$(HOSTOUT)/relay_test
	$(HOSTOUT)/kin_test
	$(HOSTOUT)/proto_test
	$(HOSTOUT)/lease_test
	$(HOSTOUT)/rearm_test

clean:
	rm -rf build

.PHONY: all check clean
