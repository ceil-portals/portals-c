# The Bluetooth LE ether in C: its three tests, the fixture, and its size on a small processor.
#
#   make test     builds the three tests under the sanitizers, and runs them: packets and the fixture,
#                 the ether end to end over a fake stack, and the Zephyr port against stubs. Then the fuzz test of
#                 ether_ble_join
#   make fuzz     runs a libFuzzer program for ether_ble_join. ../core/tests/fuzz.mk describes it, and the fuzz test
#   make fixture  rewrites conformance/packets.json from the test cases of the first test
#   make size     code size and RAM of the BLE ether on a Cortex-M33 (needs a clang with ARM targets)
#   make clean
#
#   BUILD=dir     where the built files go (default: build)
#   LIMITS=...    for `make size`: other limits, such as LIMITS="-DETHER_BLE_MAX_LINKS=2"

BUILD ?= build
C = ../core
E = ../ether
CORE = $(C)/src/portals.c $(C)/src/cbor.c
ETHER = $(E)/src/ether.c
STRICT = -Wall -Wextra -Wpedantic -Wconversion -Werror -Isrc -I$(E)/src -I$(C)/src
CHECKED = -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all
BASE = src/ether-ble.c src/ether-ble.h $(ETHER) $(E)/src/ether.h $(CORE) $(C)/src/portals.h

test: $(BUILD)/packets $(BUILD)/ends $(BUILD)/port
	@$(BUILD)/packets conformance/packets.json
	@$(BUILD)/ends
	@$(BUILD)/port
	@$(FUZZ_TEST)

fixture: $(BUILD)/packets
	@$(BUILD)/packets json > $(BUILD)/packets.json
	@cp $(BUILD)/packets.json conformance/packets.json

$(BUILD)/packets: tests/packets.c $(BASE)
	@mkdir -p $(BUILD)
	@$(CC) -std=c99 $(STRICT) $(CHECKED) $(CORE) $(ETHER) src/ether-ble.c tests/packets.c -o $@

# Two connection slots and two link slots: a slot that is not freed shows up within three rounds, and a
# third link finds no free slot.
$(BUILD)/ends: tests/ends.c tests/try.h $(BASE)
	@mkdir -p $(BUILD)
	@$(CC) -std=c99 $(STRICT) $(CHECKED) -DPORTAL_MAX_CONNECTIONS=2 -DETHER_BLE_MAX_LINKS=2 -DPORTAL_FRAME_SIZE=1024 \
	  $(CORE) $(ETHER) src/ether-ble.c tests/ends.c -o $@

# Zephyr's headers are the stubs in tests/zephyr, and Zephyr's configuration is set with -D. One link slot, and
# two Bluetooth connections, so that a freed slot shows up.
STANDINS = tests/zephyr/zephyr.c $(wildcard tests/zephyr/zephyr/*.h tests/zephyr/zephyr/bluetooth/*.h)
$(BUILD)/port: tests/port.c tests/try.h zephyr/ether-ble-zephyr.c zephyr/ether-ble-zephyr.h $(STANDINS) $(BASE)
	@mkdir -p $(BUILD)
	@$(CC) -std=gnu11 $(STRICT) $(CHECKED) -Izephyr -Itests/zephyr -DCONFIG_BT_MAX_CONN=2 -DCONFIG_BT_L2CAP_TX_MTU=247 \
	  -DPORTAL_FRAME_SIZE=512 $(CORE) $(ETHER) src/ether-ble.c zephyr/ether-ble-zephyr.c tests/zephyr/zephyr.c \
	  tests/port.c -o $@

# The BLE ether on its own, built for a bare Cortex-M33, and one instance of it. The core's
# tests/size/string.h replaces the C library. On a Mac the llvm tools are run through xcrun.
ARM = --target=thumbv8m.main-none-eabi -mcpu=cortex-m33 -mthumb -ffreestanding -Os -I$(C)/tests/size -std=c99 $(STRICT) $(LIMITS)
LLVM ?= $(shell command -v xcrun)

size:
	@mkdir -p $(BUILD)
	@$(CC) $(ARM) -c src/ether-ble.c -o $(BUILD)/ether-ble.o
	@printf '#include "ether-ble.h"\nether_ble ble;\n' | $(CC) $(ARM) -x c -c - -o $(BUILD)/one-ether-ble.o
	@$(LLVM) llvm-size $(BUILD)/ether-ble.o | awk 'NR > 1 { printf "%-18s %6d bytes of code\n", "ether-ble.c", $$1 }'
	@$(LLVM) llvm-nm -S $(BUILD)/one-ether-ble.o | while read at size kind name; do \
	  printf '%-18s %6d bytes of RAM\n' "one ether_ble" "0x$$size"; done

clean:
	rm -rf $(BUILD)/packets $(BUILD)/packets.dSYM $(BUILD)/packets.json $(BUILD)/ends $(BUILD)/ends.dSYM \
	  $(BUILD)/port $(BUILD)/port.dSYM $(BUILD)/ether-ble.o $(BUILD)/one-ether-ble.o

.PHONY: test fixture size clean

# The fuzz test of ether_ble_join.
READ = src/ether-ble.c $(ETHER) $(CORE)
READERS = ether_ble_join
include $(C)/tests/fuzz.mk
