# The env in C: its three tests.
#
#   make test     builds the three tests under the sanitizers, and runs them: the env on its own,
#                 then the env and a visitor through the portals core, then an env that two visitors
#                 observe. Then it checks that the rows in tests/alone.c that the compiler must
#                 reject do not compile
#   make clean
#
#   BUILD=dir     where the built files go (default: build)

BUILD ?= build
C = ../core
CHECKED = -std=c99 -Wall -Wextra -Wpedantic -Wconversion -Werror -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all

# tests/alone.c with -DREFUSE=n holds a row that must not compile: each n here is paired with a word that the
# compiler's error about that row must contain.
REFUSED = 1:writable 2:call 3:incompatible

test: $(BUILD)/alone $(BUILD)/try $(BUILD)/observe
	@$(BUILD)/alone
	@$(BUILD)/try
	@$(BUILD)/observe
	@for row in $(REFUSED); do n=$${row%%:*}; word=$${row#*:}; \
	  if $(CC) $(CHECKED) -fsyntax-only -DREFUSE=$$n -Isrc -I$(C)/src tests/alone.c > $(BUILD)/refused.log 2>&1; then \
	    echo "  FAIL  alone.c with -DREFUSE=$$n builds"; exit 1; \
	  elif ! grep -q "error.*$$word" $(BUILD)/refused.log; then \
	    cat $(BUILD)/refused.log; echo "  FAIL  alone.c with -DREFUSE=$$n does not build, but no error names $$word"; exit 1; fi; \
	  echo "  ok    alone.c with -DREFUSE=$$n does not build, and the compiler's error names $$word"; done
	@echo "the compiler refuses each of the $(words $(REFUSED)) rows it has to refuse"

# The env on its own: only the core's reader and writer.
$(BUILD)/alone: tests/alone.c tests/try.h src/portals_env.c src/portals_env.h $(C)/src/cbor.c $(C)/src/portals.h
	@mkdir -p $(BUILD)
	@$(CC) $(CHECKED) -Isrc -I$(C)/src $(C)/src/cbor.c src/portals_env.c tests/alone.c -o $@

# The lamp's schema is 319 bytes, more than the default frame of 256 bytes can hold.
$(BUILD)/try: tests/try.c tests/try.h src/portals_env.c src/portals_env.h $(C)/src/portals.c $(C)/src/cbor.c $(C)/src/portals.h
	@mkdir -p $(BUILD)
	@$(CC) $(CHECKED) -DPORTAL_FRAME_SIZE=512 -Isrc -I$(C)/src $(C)/src/portals.c $(C)/src/cbor.c src/portals_env.c tests/try.c -o $@

# An observed env and two visitors, with the default limits. It holds the code of the README's section on `observe`.
$(BUILD)/observe: tests/observe.c tests/try.h src/portals_env.c src/portals_env.h $(C)/src/portals.c $(C)/src/cbor.c $(C)/src/portals.h
	@mkdir -p $(BUILD)
	@$(CC) $(CHECKED) -Isrc -I$(C)/src $(C)/src/portals.c $(C)/src/cbor.c src/portals_env.c tests/observe.c -o $@

clean:
	rm -rf $(BUILD)/alone $(BUILD)/alone.dSYM $(BUILD)/try $(BUILD)/try.dSYM $(BUILD)/observe $(BUILD)/observe.dSYM $(BUILD)/refused.log

.PHONY: test clean
