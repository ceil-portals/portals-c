# Portals in C, the core: its tests, and its size on a small processor.
#
#   make test     runs the tests under the sanitizers, once for each set of limits below: tests/test.c, then
#                 tests/frames.c, which tests when a frame is sent and what it carries. Then the paradigm's
#                 test cases: each valid frame must be read and written back to the same bytes, each frame of
#                 another version must be read as one, with its two ids, and each drop case must be dropped.
#                 Then the fuzz test, once for each set of limits
#   make fuzz     runs a libFuzzer program for each frame reader. tests/fuzz.mk describes it, and the fuzz test
#   make size     reports code size and RAM on a Cortex-M33 (needs a clang with ARM targets)
#   make clean
#
#   V=1           shows every test and the frames on the wire
#   BUILD=dir     where build output goes (default: build)
#   PARADIGM=dir  for `make test`: the folder of the paradigm's examples.txt (default: ../../portals-paradigm)
#   LIMITS=...    for `make size`: other limits, such as LIMITS="-DPORTAL_QUEUE_SIZE=512 -DPORTAL_FRAME_SIZE=600"
#   FRAMES_OUT=f  for `make test`: appends every frame a core sends to f, as one line of hex

BUILD ?= build
PARADIGM ?= ../../portals-paradigm
STRICT = -std=c99 -Wall -Wextra -Wpedantic -Wconversion -Isrc
CHECKED = $(STRICT) -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all

# The limits the tests run with: the defaults, a small frame, and a small frame with a small queue.
SETS = default tight small
LIMITS_default =
LIMITS_tight = -DPORTAL_FRAME_SIZE=128 -DPORTAL_QUEUE_SIZE=512 -DPORTAL_ID_SIZE=16 -DPORTAL_MAX_CONNECTIONS=5
LIMITS_small = -DPORTAL_FRAME_SIZE=100 -DPORTAL_QUEUE_SIZE=128 -DPORTAL_ID_SIZE=16 -DPORTAL_MAX_CONNECTIONS=4

test: $(SETS:%=$(BUILD)/test-%) $(SETS:%=$(BUILD)/test-frames-%) $(BUILD)/paradigm
	@for set in $(SETS) $(SETS:%=frames-%); do \
	  if [ -n "$(V)" ]; then $(BUILD)/test-$$set || exit 1; \
	  elif $(BUILD)/test-$$set > $(BUILD)/test-$$set.log 2>&1; then echo "c, $$set limits: $$(tail -1 $(BUILD)/test-$$set.log)"; \
	  else cat $(BUILD)/test-$$set.log; exit 1; fi; \
	done
	@if [ -n "$(V)" ]; then $(BUILD)/paradigm $(abspath $(PARADIGM))/examples.txt; \
	elif $(BUILD)/paradigm $(abspath $(PARADIGM))/examples.txt > $(BUILD)/paradigm.log 2>&1; then \
	  echo "c, the paradigm's cases: $$(tail -1 $(BUILD)/paradigm.log)"; \
	else cat $(BUILD)/paradigm.log; exit 1; fi
	@$(FUZZ_TEST)

$(BUILD)/test-frames-%: src/portals.c src/cbor.c src/portals.h tests/frames.c
	@mkdir -p $(BUILD)
	@$(CC) $(CHECKED) $(LIMITS_$*) src/portals.c src/cbor.c tests/frames.c -o $@

$(BUILD)/test-%: src/portals.c src/cbor.c src/portals.h tests/test.c
	@mkdir -p $(BUILD)
	@$(CC) $(CHECKED) $(LIMITS_$*) src/portals.c src/cbor.c tests/test.c -o $@

# The paradigm's test cases, at the default limits. They test the packager, and the core with bytes that are
# not a frame.
$(BUILD)/paradigm: src/portals.c src/cbor.c src/portals.h tests/paradigm.c
	@mkdir -p $(BUILD)
	@$(CC) $(CHECKED) src/portals.c src/cbor.c tests/paradigm.c -o $@

# The library alone, built for a bare-metal Cortex-M33: the core, the packager, and one of each structure.
# tests/size/string.h is a stub for the C library. On a Mac the llvm tools are run through xcrun.
ARM = --target=thumbv8m.main-none-eabi -mcpu=cortex-m33 -mthumb -ffreestanding -Os -Itests/size $(STRICT) $(LIMITS)
LLVM ?= $(shell command -v xcrun)
PROBE = portals_core core; portal_connection connection; portal_event event; portal_piece piece; \
        portal_arrival arrival; portal_api table;

size:
	@mkdir -p $(BUILD)
	@$(CC) $(ARM) -c src/portals.c -o $(BUILD)/portals.o
	@$(CC) $(ARM) -c src/cbor.c -o $(BUILD)/cbor.o
	@printf '#include "portals.h"\n%s\n' "$(PROBE)" | $(CC) $(ARM) -x c -c - -o $(BUILD)/probe.o
	@$(LLVM) llvm-size $(BUILD)/portals.o $(BUILD)/cbor.o | awk 'NR > 1 { n = split($$6, path, "/"); sub(/o$$/, "c", path[n]); \
	  printf "%-18s %6d bytes of code\n", path[n], $$1; sum += $$1 } \
	  END { printf "%-18s %6d bytes of code\n", "the library", sum }'
	@$(LLVM) llvm-nm -S $(BUILD)/probe.o | while read at size kind name; do \
	  printf '%-18s %6d bytes of RAM\n' "one $$name" "0x$$size"; done

clean:
	rm -rf $(BUILD)/test-* $(BUILD)/paradigm $(BUILD)/paradigm.dSYM $(BUILD)/paradigm.log $(BUILD)/portals.o $(BUILD)/cbor.o \
	  $(BUILD)/probe.o

.PHONY: test size clean

# The fuzz tests of the frame readers.
C = .
READ = src/portals.c src/cbor.c
READERS = portal_cbor_unpack portal_arrive sequence
include tests/fuzz.mk
