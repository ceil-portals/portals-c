# Portals in C: runs the tests of every library, each through its own Makefile.
#
#   make test     runs the tests of core, space, ether, ether-ble and packager-json, one library after another
#   make fuzz     runs a libFuzzer program for each frame reader (needs a clang with the libFuzzer runtime)
#   make analyze  runs the static analyzer of the compiler on every source file in the src folders of the libraries,
#                 and fails if it reports anything
#   make clean    cleans them all
#
#   BUILD=dir     where build output goes: one folder per library inside dir (default: each library's build)
#   PARADIGM=dir  the folder of the paradigm's examples.txt, for the tests that read its test cases
#                 (default: ../portals-paradigm)
#   INPUTS=n      for `make test`, and FUZZ_SECONDS=n for `make fuzz`: core/tests/fuzz.mk describes them

LIBRARIES = core space ether ether-ble packager-json
fuzz: LIBRARIES = core ether ether-ble packager-json

test fuzz clean:
	@for library in $(LIBRARIES); do echo "$$library"; \
	  $(MAKE) -s -C $$library $@ $(if $(BUILD),BUILD=$(abspath $(BUILD))/$$library) \
	    $(if $(PARADIGM),PARADIGM=$(abspath $(PARADIGM))) || exit 1; done

# Clang's analyzer and GCC's have different options. For Clang, `security` adds the checks for reads and writes outside an
# array, which are not among its default checks.
CLANG_ANALYZER = --analyze --analyzer-output text -Xclang -analyzer-checker=security -Xclang -analyzer-werror
GCC_ANALYZER = -fanalyzer -Werror -c -o /dev/null
ANALYZER = $(if $(findstring clang,$(shell $(CC) --version)),$(CLANG_ANALYZER),$(GCC_ANALYZER))

analyze:
	@failed=0; for file in $(wildcard */src/*.c); do echo "$$file"; \
	  $(CC) -std=c99 $(patsubst %,-I%,$(wildcard */src)) $(ANALYZER) $$file || failed=1; done; exit $$failed

.PHONY: test fuzz analyze clean
