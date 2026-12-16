# Portals in C: runs the tests of every library, each through its own Makefile.
#
#   make test     runs the tests of core, env, ether, ether-ble and packager-json, one library after another
#   make clean    cleans them all
#
#   BUILD=dir     where build output goes: one folder per library inside dir (default: each library's build)
#   PARADIGM=dir  the folder of the paradigm's examples.txt, for the tests of core and packager-json
#                 (default: ../portals-paradigm)

LIBRARIES = core env ether ether-ble packager-json

test clean:
	@for library in $(LIBRARIES); do echo "$$library"; \
	  $(MAKE) -s -C $$library $@ $(if $(BUILD),BUILD=$(abspath $(BUILD))/$$library) \
	    $(if $(PARADIGM),PARADIGM=$(abspath $(PARADIGM))) || exit 1; done

.PHONY: test clean
