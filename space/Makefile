# Spaces in C: the library's three tests.
#
#   make test     builds the three tests under the sanitizers, and runs them: spaces on their own,
#                 then spaces and a visitor through the portals core, then spaces that two visitors
#                 observe. Then it checks that the properties in tests/alone.c that the compiler must
#                 reject do not compile
#   make clean
#
#   BUILD=dir     where the built files go (default: build)

BUILD ?= build
C = ../core
CHECKED = -std=c99 -Wall -Wextra -Wpedantic -Wconversion -Werror -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all

# tests/alone.c with -DREFUSE=n contains a property that must not compile: each n here is paired with a word that the
# compiler's error about that property must contain.
REFUSED = 1:writable 2:call 3:incompatible

test: $(BUILD)/alone $(BUILD)/try $(BUILD)/observe
	@$(BUILD)/alone
	@$(BUILD)/try
	@$(BUILD)/observe
	@for property in $(REFUSED); do n=$${property%%:*}; word=$${property#*:}; \
	  if $(CC) $(CHECKED) -fsyntax-only -DREFUSE=$$n -Isrc -I$(C)/src tests/alone.c > $(BUILD)/refused.log 2>&1; then \
	    echo "  FAIL  alone.c with -DREFUSE=$$n builds"; exit 1; \
	  elif ! grep -q "error.*$$word" $(BUILD)/refused.log; then \
	    cat $(BUILD)/refused.log; echo "  FAIL  alone.c with -DREFUSE=$$n does not build, but no error names $$word"; exit 1; fi; \
	  echo "  ok    alone.c with -DREFUSE=$$n does not build, and the compiler's error names $$word"; done
	@echo "the compiler rejects each of the $(words $(REFUSED)) properties that it must reject"

# Spaces on their own: only the core's reader and writer.
$(BUILD)/alone: tests/alone.c tests/try.h src/portals_space.c src/portals_space.h $(C)/src/cbor.c $(C)/src/portals.h
	@mkdir -p $(BUILD)
	@$(CC) $(CHECKED) -Isrc -I$(C)/src $(C)/src/cbor.c src/portals_space.c tests/alone.c -o $@

# The lamp's schema is 319 bytes, more than the default frame of 256 bytes can hold.
$(BUILD)/try: tests/try.c tests/try.h src/portals_space.c src/portals_space.h $(C)/src/portals.c $(C)/src/cbor.c $(C)/src/portals.h
	@mkdir -p $(BUILD)
	@$(CC) $(CHECKED) -DPORTAL_FRAME_SIZE=512 -Isrc -I$(C)/src $(C)/src/portals.c $(C)/src/cbor.c src/portals_space.c tests/try.c -o $@

# An observed space and two visitors, with the default limits. It contains the code of the README's section on `observe`.
$(BUILD)/observe: tests/observe.c tests/try.h src/portals_space.c src/portals_space.h $(C)/src/portals.c $(C)/src/cbor.c $(C)/src/portals.h
	@mkdir -p $(BUILD)
	@$(CC) $(CHECKED) -Isrc -I$(C)/src $(C)/src/portals.c $(C)/src/cbor.c src/portals_space.c tests/observe.c -o $@

clean:
	rm -rf $(BUILD)/alone $(BUILD)/alone.dSYM $(BUILD)/try $(BUILD)/try.dSYM $(BUILD)/observe $(BUILD)/observe.dSYM $(BUILD)/refused.log

.PHONY: test clean
