# Interlock RT - QNX 8.0 build
#
#   source ~/qnx800/qnxsdp-env.sh      # once per terminal
#   make                               # build for QNX x86_64 (QEMU)
#   make ARCH=aarch64                  # build for QNX aarch64 (e.g. Raspberry Pi)
#   make test                          # host unit tests (plain gcc, no QNX needed)
#   make deploy TARGET=<qnx-ip>        # copy binaries to the target's /data/interlock
#   make clangd                        # write ../.clangd pointing at QNX headers

ARCH        ?= x86_64
QCC         ?= qcc
CC          ?= gcc
TARGET_USER ?= root

ifeq ($(ARCH),aarch64)
  VARIANT := gcc_ntoaarch64le
else
  VARIANT := gcc_ntox86_64
endif

BUILD     := build/$(ARCH)
HOSTBUILD := build/host

CFLAGS_COMMON := -std=gnu11 -Wall -Wextra -O2 -Iinclude
HEADERS       := $(wildcard include/*.h)

# Pure C: compiled for QNX and for host unit tests alike.
CORE_SRC   := src/interlock_rules.c src/interlock_crc32.c src/interlock_freshness.c
MOTION_SRC := src/interlock_motion.c
# QNX-only helpers.
QNX_SRC    := src/interlock_qnx.c

DAEMONS   := interlock_controller interlock_watchdog interlock_validator interlock_gateway interlock_monitor interlock_telemetry
TOOLS     := interlock_ctl interlock_load
PROGRAMS  := $(DAEMONS) $(TOOLS)
BINARIES  := $(addprefix $(BUILD)/,$(PROGRAMS))

.PHONY: all check-env test deploy clangd clean

all: check-env $(BINARIES)

check-env:
	@command -v $(QCC) >/dev/null 2>&1 || { \
	  echo "qcc not found. Run: source ~/qnx800/qnxsdp-env.sh"; exit 1; }

$(BUILD) $(HOSTBUILD):
	mkdir -p $@

$(BUILD)/interlock_controller: src/interlock_controller.c $(MOTION_SRC) $(CORE_SRC) $(QNX_SRC) $(HEADERS) | $(BUILD)
	$(QCC) -V$(VARIANT) $(CFLAGS_COMMON) -o $@ $(filter %.c,$^) -lm

$(BUILD)/interlock_watchdog: src/interlock_watchdog.c $(CORE_SRC) $(QNX_SRC) $(HEADERS) | $(BUILD)
	$(QCC) -V$(VARIANT) $(CFLAGS_COMMON) -o $@ $(filter %.c,$^) -lm

$(BUILD)/interlock_validator: src/interlock_validator.c $(CORE_SRC) $(QNX_SRC) $(HEADERS) | $(BUILD)
	$(QCC) -V$(VARIANT) $(CFLAGS_COMMON) -o $@ $(filter %.c,$^) -lm

$(BUILD)/interlock_gateway: src/interlock_gateway.c src/interlock_crc32.c $(HEADERS) | $(BUILD)
	$(QCC) -V$(VARIANT) $(CFLAGS_COMMON) -o $@ $(filter %.c,$^) -lsocket

$(BUILD)/interlock_monitor: src/interlock_monitor.c $(CORE_SRC) $(QNX_SRC) $(HEADERS) | $(BUILD)
	$(QCC) -V$(VARIANT) $(CFLAGS_COMMON) -o $@ $(filter %.c,$^) -lm

$(BUILD)/interlock_telemetry: src/interlock_telemetry.c src/interlock_crc32.c $(QNX_SRC) $(HEADERS) | $(BUILD)
	$(QCC) -V$(VARIANT) $(CFLAGS_COMMON) -o $@ $(filter %.c,$^) -lsocket

$(BUILD)/interlock_ctl: src/interlock_ctl.c $(CORE_SRC) $(QNX_SRC) $(HEADERS) | $(BUILD)
	$(QCC) -V$(VARIANT) $(CFLAGS_COMMON) -o $@ $(filter %.c,$^) -lm

$(BUILD)/interlock_load: src/interlock_load.c $(HEADERS) | $(BUILD)
	$(QCC) -V$(VARIANT) $(CFLAGS_COMMON) -o $@ $(filter %.c,$^)

$(HOSTBUILD)/unit_tests: tests/test_rules.c tests/test_motion.c $(CORE_SRC) $(MOTION_SRC) $(HEADERS) tests/test_util.h | $(HOSTBUILD)
	$(CC) $(CFLAGS_COMMON) -Itests -o $@ $(filter %.c,$^) -lm

test: $(HOSTBUILD)/unit_tests
	./$<

deploy: all
	@test -n "$(TARGET)" || { echo "usage: make deploy TARGET=<qnx-ip>"; exit 1; }
	ssh $(TARGET_USER)@$(TARGET) "slay -f $(PROGRAMS) >/dev/null 2>&1; mkdir -p /data/interlock; rm -f /data/interlock/interlock_*"
	scp $(BINARIES) $(TARGET_USER)@$(TARGET):/data/interlock/

clangd:
	@test -n "$(QNX_TARGET)" || { echo "QNX_TARGET not set. Run: source ~/qnx800/qnxsdp-env.sh"; exit 1; }
	printf 'CompileFlags:\n  Add: [-I%s/usr/include, -I%s/include, -D__QNXNTO__, -D__QNX__, -std=gnu11]\n' \
	  "$(QNX_TARGET)" "$(CURDIR)" > ../.clangd
	@echo "wrote ../.clangd"

clean:
	rm -rf build
