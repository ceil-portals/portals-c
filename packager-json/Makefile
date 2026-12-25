# Portals in C, the JSON packager: its tests.
#
#   make test     runs the tests under the sanitizers: values and frames in both directions, the paradigm's test
#                 cases as text, the rules through a core, the two size bounds, and a deterministic fuzz test; then
#                 the convert tool on one frame, payloads nested as deep as they can be, with the default
#                 PORTAL_JSON_DEPTH and with a depth of 4, the heads of lists and maps of every length, and the
#                 fuzz test of each of the four functions
#   make fuzz     runs a libFuzzer program for each function. ../core/tests/fuzz.mk describes it, and the fuzz test
#   make clean
#
#   V=1           shows every test
#   BUILD=dir     where build output goes (default: build)
#   PARADIGM=dir  the folder of the paradigm's examples.txt (default: ../../portals-paradigm)

BUILD ?= build
PARADIGM ?= ../../portals-paradigm
C = ../core
CHECKED = -std=c99 -Wall -Wextra -Wpedantic -Wconversion -Isrc -I$(C)/src -g -O1 -fsanitize=address,undefined \
  -fno-sanitize-recover=all

test: $(BUILD)/json $(BUILD)/convert $(BUILD)/nesting $(BUILD)/nesting-4 $(BUILD)/heads
	@if [ -n "$(V)" ]; then $(BUILD)/json $(abspath $(PARADIGM))/examples.txt; \
	elif $(BUILD)/json $(abspath $(PARADIGM))/examples.txt > $(BUILD)/json.log 2>&1; then \
	  echo "c, frames as JSON text: $$(tail -1 $(BUILD)/json.log)"; \
	else cat $(BUILD)/json.log; exit 1; fi
	@text='$(FRAME_TEXT)'; \
	if [ "$$(echo "$$text" | $(BUILD)/convert to-frame)" = $(FRAME_HEX) ] && \
	   [ "$$(echo $(FRAME_HEX) | $(BUILD)/convert to-json)" = "$$text" ]; then echo "c, the convert tool: PASS"; \
	else echo "c, the convert tool: FAIL on the paradigm's 46-byte frame"; exit 1; fi
	@$(BUILD)/nesting
	@$(BUILD)/nesting-4
	@$(BUILD)/heads
	@$(FUZZ_TEST)

# The frame from the paradigm's README, as text and as bytes, for the convert tool.
FRAME_TEXT = {"from":"sensor","to":"3a1aa6e23fe54021","sync":3,"queue":[{"index":40963,"reply":3,"payload":{"celsius":21}}]}
FRAME_HEX = 85006673656e736f7270336131616136653233666535343032310381518419a00303004aa16763656c7369757315

# The tests, with a core at its default limits.
$(BUILD)/json: src/portals_json.c src/portals_json.h tests/json.c $(C)/src/portals.c $(C)/src/cbor.c $(C)/src/portals.h
	@mkdir -p $(BUILD)
	@$(CC) $(CHECKED) $(C)/src/portals.c $(C)/src/cbor.c src/portals_json.c tests/json.c -o $@

# A command-line tool for testing the JSON packager from other programs: `convert to-frame`, `to-json`, `value-to-bytes`
# or `value-to-json` converts each line of its standard input. tests/convert.c describes it.
$(BUILD)/convert: src/portals_json.c src/portals_json.h tests/convert.c $(C)/src/cbor.c $(C)/src/portals.h
	@mkdir -p $(BUILD)
	@$(CC) $(CHECKED) $(C)/src/cbor.c src/portals_json.c tests/convert.c -o $@

$(BUILD)/nesting: src/portals_json.c src/portals_json.h tests/nesting.c $(C)/src/cbor.c $(C)/src/portals.h
	@mkdir -p $(BUILD)
	@$(CC) $(CHECKED) $(C)/src/cbor.c src/portals_json.c tests/nesting.c -o $@

# The same test with another depth, which is set when the packager is compiled.
$(BUILD)/nesting-4: src/portals_json.c src/portals_json.h tests/nesting.c $(C)/src/cbor.c $(C)/src/portals.h
	@mkdir -p $(BUILD)
	@$(CC) $(CHECKED) -DPORTAL_JSON_DEPTH=4 $(C)/src/cbor.c src/portals_json.c tests/nesting.c -o $@

$(BUILD)/heads: src/portals_json.c src/portals_json.h tests/heads.c $(C)/src/cbor.c $(C)/src/portals.h
	@mkdir -p $(BUILD)
	@$(CC) $(CHECKED) $(C)/src/cbor.c src/portals_json.c tests/heads.c -o $@

clean:
	rm -rf $(BUILD)/json $(BUILD)/json.dSYM $(BUILD)/json.log $(BUILD)/convert $(BUILD)/convert.dSYM $(BUILD)/nesting \
	  $(BUILD)/nesting.dSYM $(BUILD)/nesting-4 $(BUILD)/nesting-4.dSYM $(BUILD)/heads $(BUILD)/heads.dSYM

.PHONY: test clean

# The fuzz tests of the four functions.
READ = src/portals_json.c $(C)/src/cbor.c
READERS = portal_json_to_frame portal_json_to_value portal_frame_to_json portal_value_to_json
include $(C)/tests/fuzz.mk
