# Portals in C: the checks of every library, each by its own Makefile.
#
#   make test     the tests of core, env, ether and ether-ble, one library after the other
#   make clean    cleans them all
#
#   BUILD=dir     where the built files go: a folder for each library inside it (default: each library's build)
#   PARADIGM=dir  the folder of the paradigm's examples.txt, for the core's test (default: ../portals-paradigm)

LIBRARIES = core env ether ether-ble

test clean:
	@for library in $(LIBRARIES); do echo "$$library"; \
	  $(MAKE) -s -C $$library $@ $(if $(BUILD),BUILD=$(abspath $(BUILD))/$$library) \
	    $(if $(PARADIGM),PARADIGM=$(abspath $(PARADIGM))) || exit 1; done

.PHONY: test clean
