# The fuzz tests of the frame readers of a library. A library's Makefile includes this at its end, sets the three
# variables below, and runs $(FUZZ_TEST) as the last command of its target `test`.
#
#   C         the folder of the core
#   READ      the source files that tests/fuzz.c tests
#   READERS   the names of the readers in tests/fuzz.c
#
# The targets and variables that it adds:
#
#   make test     also passes the paradigm's test cases and mutated copies of them to each reader, under the
#                 sanitizers. The mutated copies are the same in every run
#   make fuzz     runs one libFuzzer program for each reader, which starts from the paradigm's test cases (needs a clang
#                 with the libFuzzer runtime). An input that stops a program is written to found/ in the build folder
#
#   INPUTS=n          for `make test`: the mutated inputs for each reader (default: 10000)
#   FUZZ_SECONDS=n    for `make fuzz`: the time for each reader (default: 30)

INPUTS ?= 10000
FUZZ_SECONDS ?= 30
PARADIGM ?= ../../portals-paradigm
SETS ?= default
CASES = $(abspath $(PARADIGM))/examples.txt
FUZZED = $(READ) tests/fuzz.c
FUZZ_FLAGS = -std=c99 -Wall -Wextra -Wpedantic -Wconversion -Werror -g -O1 -fsanitize=address,undefined \
  -fno-sanitize-recover=all $(patsubst %,-I%,$(sort $(dir $(READ)))) -I$(C)/tests
FUZZ_TEST = for set in $(SETS); do echo "c, the fuzz test, $$set limits"; $(BUILD)/fuzz-$$set $(CASES) $(INPUTS) || exit 1; done

test: $(SETS:%=$(BUILD)/fuzz-%)

$(BUILD)/fuzz-%: $(FUZZED) $(wildcard $(addsuffix *.h,$(sort $(dir $(READ))))) $(C)/tests/fuzz.h
	@mkdir -p $(BUILD)
	@$(CC) $(FUZZ_FLAGS) $(LIMITS_$*) $(FUZZED) -o $@

$(BUILD)/libfuzzer-%: $(FUZZED) $(wildcard $(addsuffix *.h,$(sort $(dir $(READ))))) $(C)/tests/fuzz.h
	@mkdir -p $(BUILD)
	@$(CC) $(FUZZ_FLAGS) -fsanitize=fuzzer -DREADER=$* $(FUZZED) -o $@

fuzz: $(BUILD)/fuzz-default $(READERS:%=$(BUILD)/libfuzzer-%)
	@mkdir -p $(BUILD)/found $(READERS:%=$(BUILD)/seeds/%) $(READERS:%=$(BUILD)/corpus/%)
	@$(BUILD)/fuzz-default $(CASES) seeds $(BUILD)/seeds
	@for reader in $(READERS); do echo "$$reader, $(FUZZ_SECONDS) seconds"; \
	  $(BUILD)/libfuzzer-$$reader -max_total_time=$(FUZZ_SECONDS) -artifact_prefix=$(BUILD)/found/ \
	    $(BUILD)/corpus/$$reader $(BUILD)/seeds/$$reader || exit 1; done

clean: clean-fuzz
clean-fuzz:
	rm -rf $(BUILD)/fuzz-* $(BUILD)/libfuzzer-* $(BUILD)/seeds $(BUILD)/corpus $(BUILD)/found

.PHONY: fuzz clean-fuzz
