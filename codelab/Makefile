# QNX 8.0 codelab - build with the QNX toolchain
#
#   source ~/qnx800/qnxsdp-env.sh     # once per terminal
#   make                              # build for x86_64 (QEMU)
#   make deploy TARGET=192.168.122.x  # copy to the target's /data/codelab

QCC     ?= qcc
VARIANT ?= gcc_ntox86_64
CFLAGS  := -V$(VARIANT) -std=gnu11 -Wall -Wextra -O2
TARGET_DIR := /data/codelab

PROGRAMS := hello counter_server counter_client ticker spin hello_resmgr
BINARIES := $(addprefix build/,$(PROGRAMS))

.PHONY: all deploy clean

all: $(BINARIES)

build/%: src/%.c src/codelab.h
	@test -n "$$QNX_HOST" || { echo "Run: source ~/qnx800/qnxsdp-env.sh"; exit 1; }
	@mkdir -p build
	$(QCC) $(CFLAGS) -o $@ $<

# QNX's sftp server will not overwrite a binary in place: stop and remove first.
deploy: all
	@test -n "$(TARGET)" || { echo "usage: make deploy TARGET=<qnx-ip>"; exit 1; }
	ssh -n root@$(TARGET) 'slay -f $(PROGRAMS) 2>/dev/null; mkdir -p $(TARGET_DIR); cd $(TARGET_DIR) && rm -f $(PROGRAMS)'
	scp $(BINARIES) root@$(TARGET):$(TARGET_DIR)/

clean:
	rm -rf build
