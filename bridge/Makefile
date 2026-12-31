# x600_bridged — static, dependency-free X600 -> Home Assistant MQTT bridge.
#
#   make native   -> build/x600_bridged        (host, for testing)
#   make arm      -> build/x600_bridged.arm    (ARM EABI5, fully static)
#   make musl     -> build/x600_bridged.musl   (ARM musl static, if musl-gcc present)
#
# The robot runs musl (ld-musl-armhf.so.1). A fully-static binary has no libc
# dependency, so either the gnueabi or the musl build runs on it as-is.

CC      ?= gcc
ARM_CC  ?= arm-linux-gnueabi-gcc
MUSL_CC ?= musl-gcc
CFLAGS  ?= -O2 -Wall -Wextra -std=c99
BUILD   := build

.PHONY: all native arm musl clean

all: native arm

native: $(BUILD)/x600_bridged
arm:    $(BUILD)/x600_bridged.arm
musl:   $(BUILD)/x600_bridged.musl

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/x600_bridged: x600_bridged.c | $(BUILD)
	$(CC) $(CFLAGS) -o $@ x600_bridged.c

$(BUILD)/x600_bridged.arm: x600_bridged.c | $(BUILD)
	$(ARM_CC) $(CFLAGS) -static -o $@ x600_bridged.c

$(BUILD)/x600_bridged.musl: x600_bridged.c | $(BUILD)
	$(MUSL_CC) $(CFLAGS) -static -o $@ x600_bridged.c

clean:
	rm -rf $(BUILD)