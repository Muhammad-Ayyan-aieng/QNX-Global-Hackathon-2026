# Interlock RT - QNX 8.0 build
#
#   source ~/qnx800/qnxsdp-env.sh      # once per terminal
#   make                               # build for QNX x86_64 (QEMU)
#   make ARCH=aarch64                  # build for QNX aarch64 (e.g. Raspberry Pi)
#   make test                          # host unit tests of the rules (plain gcc)
#   make deploy TARGET=<qnx-ip>        # copy binaries to the target's /data/interlock
#   make clangd                        # write ../.clangd pointing at QNX headers

ARCH       ?= x86_64
QCC        ?= qcc
CC         ?= gcc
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
RULES_SRC     := src/interlock_rules.c src/interlock_crc32.c

.PHONY: all check-env test deploy clangd clean

all: check-env $(BUILD)/interlock_validator $(BUILD)/interlock_gateway

check-env:
	@command -v $(QCC) >/dev/null 2>&1 || { \
	  echo "qcc not found. Run: source ~/qnx800/qnxsdp-env.sh"; exit 1; }

$(BUILD) $(HOSTBUILD):
	mkdir -p $@

$(BUILD)/interlock_validator: src/interlock_validator.c $(RULES_SRC) $(HEADERS) | $(BUILD)
	$(QCC) -V$(VARIANT) $(CFLAGS_COMMON) -o $@ $(filter %.c,$^) -lm

$(BUILD)/interlock_gateway: src/interlock_gateway.c src/interlock_crc32.c $(HEADERS) | $(BUILD)
	$(QCC) -V$(VARIANT) $(CFLAGS_COMMON) -o $@ $(filter %.c,$^) -lsocket

$(HOSTBUILD)/test_rules: tests/test_rules.c $(RULES_SRC) $(HEADERS) | $(HOSTBUILD)
	$(CC) $(CFLAGS_COMMON) -o $@ $(filter %.c,$^) -lm

test: $(HOSTBUILD)/test_rules
	./$<

deploy: all
	@test -n "$(TARGET)" || { echo "usage: make deploy TARGET=<qnx-ip>"; exit 1; }
	ssh $(TARGET_USER)@$(TARGET) "slay -f interlock_gateway interlock_validator >/dev/null 2>&1; mkdir -p /data/interlock; rm -f /data/interlock/interlock_*"
	scp $(BUILD)/interlock_validator $(BUILD)/interlock_gateway $(TARGET_USER)@$(TARGET):/data/interlock/

clangd:
	@test -n "$(QNX_TARGET)" || { echo "QNX_TARGET not set. Run: source ~/qnx800/qnxsdp-env.sh"; exit 1; }
	printf 'CompileFlags:\n  Add: [-I%s/usr/include, -I%s/include, -D__QNXNTO__, -D__QNX__, -std=gnu11]\n' \
	  "$(QNX_TARGET)" "$(CURDIR)" > ../.clangd
	@echo "wrote ../.clangd"

clean:
	rm -rf build
