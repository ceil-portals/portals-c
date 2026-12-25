# An ether in C: its two tests, and its size on a small processor.
#
#   make test     builds the two tests under the sanitizers, and runs them: a second ether, in memory, under
#                 two cores, and the stream ether over a pipe in memory. Then the fuzz test of the stream ether
#   make fuzz     runs a libFuzzer program for the stream ether. ../core/tests/fuzz.mk describes it, and the fuzz test
#   make size     code size and RAM on a Cortex-M33 (needs a clang with ARM targets)
#   make clean
#
#   BUILD=dir     where the built files go (default: build)

BUILD ?= build
C = ../core
CORE = $(C)/src/portals.c $(C)/src/cbor.c
STRICT = -std=c99 -Wall -Wextra -Wpedantic -Wconversion -Werror -Isrc -I$(C)/src
CHECKED = -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all

test: $(BUILD)/memory $(BUILD)/stream
	@$(BUILD)/memory
	@$(BUILD)/stream
	@$(FUZZ_TEST)

# Two connection slots, so that a slot that is not freed shows up.
$(BUILD)/memory: tests/memory.c src/ether.c src/ether.h $(CORE) $(C)/src/portals.h
	@mkdir -p $(BUILD)
	@$(CC) $(STRICT) $(CHECKED) -DPORTAL_MAX_CONNECTIONS=2 $(CORE) src/ether.c tests/memory.c -o $@

$(BUILD)/stream: tests/stream.c src/ether-stream.c src/ether-stream.h src/ether.c src/ether.h $(CORE) $(C)/src/portals.h
	@mkdir -p $(BUILD)
	@$(CC) $(STRICT) $(CHECKED) $(CORE) src/ether.c src/ether-stream.c tests/stream.c -o $@

# ether.c and ether-stream.c, each on its own, built for a bare Cortex-M33, and one instance of each ether. The core's tests/size/string.h
# replaces the C library. On a Mac the llvm tools are run through xcrun.
ARM = --target=thumbv8m.main-none-eabi -mcpu=cortex-m33 -mthumb -ffreestanding -Os -I$(C)/tests/size $(STRICT)
LLVM ?= $(shell command -v xcrun)

size:
	@mkdir -p $(BUILD)
	@$(CC) $(ARM) -c src/ether.c -o $(BUILD)/ether.o
	@printf '#include "ether.h"\nether e;\n' | $(CC) $(ARM) -x c -c - -o $(BUILD)/one-ether.o
	@$(LLVM) llvm-size $(BUILD)/ether.o | awk 'NR > 1 { printf "%-18s %6d bytes of code\n", "ether.c", $$1 }'
	@$(LLVM) llvm-nm -S $(BUILD)/one-ether.o | while read at size kind name; do \
	  printf '%-18s %6d bytes of RAM\n' "one ether" "0x$$size"; done
	@$(CC) $(ARM) -c src/ether-stream.c -o $(BUILD)/ether-stream.o
	@printf '#include "ether-stream.h"\nether_stream s;\n' | $(CC) $(ARM) -x c -c - -o $(BUILD)/one-stream.o
	@$(LLVM) llvm-size $(BUILD)/ether-stream.o | awk 'NR > 1 { printf "%-18s %6d bytes of code\n", "ether-stream.c", $$1 }'
	@$(LLVM) llvm-nm -S $(BUILD)/one-stream.o | while read at size kind name; do \
	  printf '%-18s %6d bytes of RAM\n' "one ether_stream" "0x$$size"; done

clean:
	rm -rf $(BUILD)/memory $(BUILD)/memory.dSYM $(BUILD)/stream $(BUILD)/stream.dSYM $(BUILD)/ether.o $(BUILD)/one-ether.o $(BUILD)/ether-stream.o \
	  $(BUILD)/one-stream.o

.PHONY: test size clean

# The fuzz test of the stream ether.
READ = src/ether-stream.c src/ether.c $(CORE)
READERS = ether_stream
include $(C)/tests/fuzz.mk
