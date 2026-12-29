# SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors
# SPDX-License-Identifier: Apache-2.0
#
# liberps build.  Usage:
#   make                      build library, apps (default compiler, -O2)
#   make test                 build + run unit and scenario tests
#   make CC=clang SAN=address,undefined test
#   make check                gcc+clang x {plain, ASan+UBSan} x all tests (CI gate)
#   make tsan                 threads of the runtime under ThreadSanitizer (gcc and clang)
#   make check-cxx            library compiled as C++17 (g++ and clang++), same tests
#   make check-cross          PowerPC, s390x (big endian), ARM 32/64 under QEMU, in Docker
#   make cov                  gcc --coverage, run tests, per-file line coverage of the core
#   make bench                cost of the receive, poll and switching paths
#   make e2e                  Linux: erpsd on real bridges, in a netns (no root)
#   make lab-check            rings of erps-node processes: cut links, kill nodes, lose CCM (no root)
#   make check-examples       the programs in examples/
#   make amalgamation         the library as liberps.c and liberps.h, in build/amalgamation
#   make dist                 the archives of a release and their checksums, in build/dist
#   make check-use            the library in other projects: single file, CMake, pkg-config
#   make lint                 static analysis: gcc -fanalyzer, clang-tidy, cppcheck, shellcheck, reuse
#   make fuzz                 clang libFuzzer targets (FUZZ_SECONDS=60 per target)
#   make install PREFIX=/usr/local
#
# Each (compiler, sanitizer, coverage) combination builds into its own directory under build/.

CC        ?= cc
SAN       ?=
COV       ?= 0
CXXLIB    ?=
ONEFILE   ?= 0
OPT       ?= -O2 -g
PREFIX    ?= /usr/local
WERROR    ?= 1
NM        ?= nm
# Prefix for running the tests, for example qemu-ppc for a cross build
RUN       ?=
V         ?= 0
ifeq ($(V),1)
Q :=
else
Q := @
endif

comma := ,
CCNAME    := $(notdir $(firstword $(CC)))
BUILD     ?= build/$(CCNAME)$(if $(SAN),-$(subst $(comma),-,$(SAN)))$(if $(filter 1,$(COV)),-cov)$(if $(CXXLIB),-lib-$(notdir $(CXXLIB)))$(if $(filter 1,$(ONEFILE)),-onefile)

WARN      := -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wstrict-prototypes \
             -Wmissing-prototypes -Wold-style-definition -Wcast-qual -Wpointer-arith \
             -Wformat=2 -Wundef -Wvla -Wimplicit-fallthrough -Wwrite-strings
ifeq ($(WERROR),1)
WARN      += -Werror
endif

CPPFLAGS  += -Iinclude -Isrc -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE
CFLAGS    += -std=c11 $(OPT) $(WARN) -fPIC -fvisibility=hidden -fno-strict-aliasing \
             -pthread
LDFLAGS   += -pthread
LDLIBS    +=

ifneq ($(SAN),)
CFLAGS    += -fsanitize=$(SAN) -fno-omit-frame-pointer -fno-sanitize-recover=all
LDFLAGS   += -fsanitize=$(SAN)
endif
ifeq ($(COV),1)
CFLAGS    += --coverage -O0
LDFLAGS   += --coverage
endif

# A large stack frame overflows the small stacks of an RTOS task. Sanitizers enlarge the frames.
CORE_FLAGS := $(if $(SAN)$(filter 1,$(COV)),,-Wframe-larger-than=2048)

# CXXLIB=g++: compile the portable part of the library as C++17; tests and programs stay C.
LINK      := $(if $(CXXLIB),$(CXXLIB),$(CC))
CXXFLAGS_LIB = $(filter-out -std=c11 -Wstrict-prototypes -Wmissing-prototypes \
               -Wold-style-definition,$(CFLAGS)) -x c++ -std=c++17
COMPILE_LIB = $(if $(CXXLIB),$(CXXLIB) $(CPPFLAGS) $(CXXFLAGS_LIB),$(CC) $(CPPFLAGS) $(CFLAGS))

UNAME_S   := $(shell uname -s)

# ---- sources --------------------------------------------------------------------------------
CORE_SRC  := $(wildcard src/core/*.c)
CC_SRC    := $(wildcard src/cc/*.c)
RT_SRC    := $(wildcard src/rt/*.c src/rt/linux/*.c src/cli/*.c)
SIM_SRC   := $(wildcard src/platform/sim/*.c)
LINUX_SRC := $(wildcard src/platform/linux/*.c)
NODE_SRC  := $(wildcard src/platform/node/*.c)

LIB_SRC   := $(CORE_SRC) $(CC_SRC) $(RT_SRC)
# ONEFILE=1: compile liberps.c, made of all of them, as "make amalgamation" gives it to a NOS
AMALG     := $(BUILD)/amalgamation/liberps.c
LIB_OBJ   := $(if $(filter 1,$(ONEFILE)),$(BUILD)/obj/liberps.o,$(LIB_SRC:%.c=$(BUILD)/obj/%.o))
SIM_OBJ   := $(SIM_SRC:%.c=$(BUILD)/obj/%.o)
LINUX_OBJ := $(LINUX_SRC:%.c=$(BUILD)/obj/%.o)
NODE_OBJ  := $(NODE_SRC:%.c=$(BUILD)/obj/%.o)

UNIT_SRC  := $(wildcard tests/unit/*.c)
SCEN_SRC  := $(wildcard tests/scenario/*.c)
CHAOS_SRC := $(wildcard tests/chaos/*.c)
HARN_SRC  := tests/harness.c

STATIC    := $(BUILD)/liberps.a
VERSION   := $(shell sed -n 's/^\#define ERPS_VERSION_M[A-Z]* *//p; s/^\#define ERPS_VERSION_PATCH *//p' \
            include/erps/erps.h | paste -sd.)
# before 1.0 a minor version may change the ABI
SOVERSION := $(basename $(VERSION))
SHARED    := $(BUILD)/liberps.so
SIMLIB    := $(BUILD)/liberps-sim.a

APPS      := $(if $(wildcard apps/erps-sim.c),$(BUILD)/erps-sim)
ifeq ($(UNAME_S),Linux)
APPS      += $(BUILD)/erpsd $(BUILD)/erpsctl $(BUILD)/erps-node
endif

TESTS     := $(if $(UNIT_SRC),$(BUILD)/test-unit) $(if $(SCEN_SRC),$(BUILD)/test-scenario) \
             $(if $(CHAOS_SRC),$(BUILD)/test-chaos) $(BUILD)/test-port

.PHONY: all lib apps tests test check tsan check-cxx check-cross cross-tests cov fuzz install clean distclean help examples
# examples/nos: how a NOS uses the library. The C++ program is left out if there is no C++ compiler.
NOS_CXX   := $(shell command -v $(patsubst %cc,%c++,$(patsubst %gcc,%g++,$(patsubst %clang,%clang++,$(firstword $(CC))))) 2>/dev/null)
NOS_OBJ   := $(patsubst %,$(BUILD)/obj/examples/nos/%.o,mock_sdk nos_platform demo)
NOS_EXAMPLES := $(patsubst %,$(BUILD)/%,nos_thread nos_eventloop nos_process nos_selftest $(if $(NOS_CXX),nos_cpp))
EXAMPLES  := $(patsubst examples/%.c,$(BUILD)/%,$(wildcard examples/*.c)) $(NOS_EXAMPLES)
# make would delete these after the first build, and compile them again in the second one
.SECONDARY: $(patsubst examples/%.c,$(BUILD)/obj/examples/%.o,$(wildcard examples/*.c examples/nos/*.c))

all: lib apps examples
examples: $(EXAMPLES)

$(BUILD)/%: $(BUILD)/obj/examples/%.o $(STATIC)
	$(Q)$(LINK) $(LDFLAGS) -o $@ $^ $(LDLIBS)

$(BUILD)/nos_%: $(BUILD)/obj/examples/nos/nos_%.o $(NOS_OBJ) $(STATIC)
	$(Q)$(LINK) $(LDFLAGS) -o $@ $^ $(LDLIBS)
$(BUILD)/nos_cpp: $(BUILD)/obj/examples/nos/nos_cpp.o $(NOS_OBJ) $(STATIC)
	$(Q)$(NOS_CXX) $(LDFLAGS) -o $@ $^ $(LDLIBS)
$(BUILD)/obj/examples/nos/nos_cpp.o: examples/nos/nos_cpp.cpp
	@mkdir -p $(dir $@)
	@$(if $(Q),echo "  CXX     $<")
	$(Q)$(NOS_CXX) $(CPPFLAGS) -std=c++17 $(filter-out -std=% -Wstrict-prototypes -Wmissing-prototypes \
	  -Wold-style-definition,$(CFLAGS)) -MMD -MP -c $< -o $@

lib: $(STATIC) $(SHARED)
apps: $(APPS)
tests: $(TESTS)

# ---- compile ----------------------------------------------------------------------------------
$(BUILD)/obj/src/%.o: CPPFLAGS += -DERPS_BUILDING
$(LIB_OBJ): CFLAGS += $(CORE_FLAGS)
$(AMALG): tools/amalgamate.py $(LIB_SRC) $(wildcard include/erps/*.h src/*/*.h)
	python3 $< $(dir $@)
	@touch $@
$(BUILD)/obj/liberps.o: $(AMALG)
	@mkdir -p $(dir $@)
	$(Q)$(filter-out -Wshadow,$(COMPILE_LIB)) -MMD -MP -c $< -o $@
.PHONY: amalgamation
amalgamation:
	python3 tools/amalgamate.py build/amalgamation
.PHONY: dist
dist:
	tools/dist.sh
$(LIB_SRC:%.c=$(BUILD)/obj/%.o): $(BUILD)/obj/%.o: %.c
	@mkdir -p $(dir $@)
	@$(if $(Q),echo "  $(if $(CXXLIB),CXX,CC )     $<")
	$(Q)$(COMPILE_LIB) -MMD -MP -c $< -o $@
$(BUILD)/obj/%.o: %.c
	@mkdir -p $(dir $@)
	@$(if $(Q),echo "  CC      $<")
	$(Q)$(CC) $(CPPFLAGS) $(CFLAGS) -MMD -MP -c $< -o $@

-include $(shell find $(BUILD) -name '*.d' 2>/dev/null)

$(STATIC): $(LIB_OBJ)
	@mkdir -p $(dir $@)
	$(Q)$(AR) rcs $@ $^

$(SHARED): $(LIB_OBJ)
	$(Q)$(LINK) -shared $(LDFLAGS) -Wl,-soname,liberps.so.$(SOVERSION) -o $@ $^

$(SIMLIB): $(SIM_OBJ)
	$(Q)$(AR) rcs $@ $^

# ---- apps -------------------------------------------------------------------------------------
$(BUILD)/erps-sim: $(BUILD)/obj/apps/erps-sim.o $(SIMLIB) $(STATIC)
	$(Q)$(LINK) $(LDFLAGS) -o $@ $^ $(LDLIBS)

$(BUILD)/erpsd: $(BUILD)/obj/apps/erpsd.o $(LINUX_OBJ) $(STATIC)
	$(Q)$(LINK) $(LDFLAGS) -o $@ $^ $(LDLIBS)

$(BUILD)/erpsctl: $(BUILD)/obj/apps/erpsctl.o $(STATIC)
	$(Q)$(LINK) $(LDFLAGS) -o $@ $^ $(LDLIBS)

$(BUILD)/erps-node: $(BUILD)/obj/apps/erps-node.o $(NODE_OBJ) $(BUILD)/obj/src/platform/linux/lnx_packet.o $(STATIC)
	$(Q)$(LINK) $(LDFLAGS) -o $@ $^ $(LDLIBS)

# ---- tests ------------------------------------------------------------------------------------
# Tests link the objects directly (not the .so) so internal symbols are reachable.
TEST_CPPFLAGS := -Itests -DERPS_TESTING

$(BUILD)/obj/tests/%.o: CPPFLAGS += $(TEST_CPPFLAGS)

$(BUILD)/test-unit: $(UNIT_SRC:%.c=$(BUILD)/obj/%.o) $(HARN_SRC:%.c=$(BUILD)/obj/%.o) $(LIB_OBJ) $(SIM_OBJ)
	$(Q)$(LINK) $(LDFLAGS) -o $@ $^ $(LDLIBS)

$(BUILD)/test-scenario: $(SCEN_SRC:%.c=$(BUILD)/obj/%.o) $(HARN_SRC:%.c=$(BUILD)/obj/%.o) $(LIB_OBJ) $(SIM_OBJ)
	$(Q)$(LINK) $(LDFLAGS) -o $@ $^ $(LDLIBS)

$(BUILD)/test-chaos: $(CHAOS_SRC:%.c=$(BUILD)/obj/%.o) $(HARN_SRC:%.c=$(BUILD)/obj/%.o) $(LIB_OBJ) $(SIM_OBJ)
	$(Q)$(LINK) $(LDFLAGS) -o $@ $^ $(LDLIBS)

# The library once more, with a porting header that replaces every macro: no Linux and no POSIX. Nothing may
# go around the macros.
PORT_LIB_SRC := $(filter-out src/rt/linux/%,$(LIB_SRC))
PORT_OBJ  := $(patsubst src/%.c,$(BUILD)/obj/port/%.o,$(PORT_LIB_SRC))
PORT_BAN  := malloc|calloc|realloc|free|pthread_.*|sem_.*|v?s?n?printf|f?puts|putchar|stderr|stdout|clock_gettime|abort
$(PORT_OBJ): CPPFLAGS += -DERPS_BUILDING -DERPS_PORT_HEADER='"nos_port.h"' -Itests/port
$(PORT_OBJ): $(BUILD)/obj/port/%.o: src/%.c
	@mkdir -p $(dir $@)
	$(Q)$(COMPILE_LIB) -MMD -MP -c $< -o $@
$(BUILD)/test-port: $(BUILD)/obj/tests/port/test_port.o $(HARN_SRC:%.c=$(BUILD)/obj/%.o) $(PORT_OBJ)
	@$(NM) -u $(PORT_OBJ) > $@.names
	@! grep -E '^ *U ($(PORT_BAN))(@.*)?$$' $@.names || { echo "not through erps_port.h"; false; }
	$(Q)$(subst --coverage,,$(COMPILE_LIB)) -DERPS_BUILDING -DERPS_PORT_HEADER='"nos_threads.h"' -Itests/port \
	  -fsyntax-only \
	  $(wildcard src/rt/*.c)
	$(Q)$(LINK) $(LDFLAGS) -o $@ $^ $(LDLIBS)

# Everything the library exports begins with erps_, or erpsi_ if it is internal: nothing else can clash with a
# function of the NOS it is linked into. (Sanitizers and gcov add symbols of their own.)
.PHONY: check-names
check-names: $(STATIC)
ifeq ($(SAN)$(filter 1,$(COV)),)
	@$(NM) -g --defined-only $< > $(BUILD)/lib.names
	@! grep -E '^[0-9a-f]+ [A-Z] ' $(BUILD)/lib.names | grep -vE ' erpsi?_[a-z0-9_]+$$' || \
	  { echo "names without the prefix"; false; }
endif

test: all tests check-names
	@set -e; for t in $(TESTS); do echo "== $$t"; $(RUN) $$t $(TEST_ARGS); done

# ---- Linux end-to-end (no root: user + network + mount namespace) ----------------------------
# "make -j e2e" runs them side by side: each has namespaces of its own
# The longest one needs half a minute. A frame loop in a test takes all CPU time, so it must not last.
E2E_SECONDS ?= 180
E2E_JOBS := $(patsubst tests/linux/%.sh,e2e-%,$(wildcard tests/linux/*.sh))
.PHONY: e2e $(E2E_JOBS)
e2e: $(E2E_JOBS)
$(E2E_JOBS): e2e-%: all
	ERPSD=$(CURDIR)/$(BUILD)/erpsd ERPSCTL=$(CURDIR)/$(BUILD)/erpsctl \
		timeout -k 10 $(E2E_SECONDS) bash tests/linux/$*.sh

# Rings of real processes (erps-node) with a simulated switch chip: tools/erps-lab
.PHONY: check-examples
check-examples: all
	bash tests/examples/run.sh $(BUILD)

.PHONY: lint
lint:
	bash tests/lint/run.sh

.PHONY: check-use check-onefile
check-use:
	rm -rf $(BUILD)/installed
	@$(MAKE) --no-print-directory DESTDIR=$(CURDIR)/$(BUILD)/installed PREFIX=/usr/local install >/dev/null
	bash tests/build/run.sh $(CURDIR)/$(BUILD)/installed
check-onefile:
	@$(MAKE) --no-print-directory ONEFILE=1 test

.PHONY: lab-check
lab-check: $(BUILD)/erps-node
	python3 tests/lab/test_lab.py $< $(LAB)

# ---- CI gate ----------------------------------------------------------------------------------
CHECK_CCS  ?= gcc clang
CHECK_JOBS := $(foreach cc,$(CHECK_CCS),check-$(cc) check-$(cc)-san check-$(cc)-tsan)
CXX_JOBS   := cxx-g++ cxx-clang++ cxx-example
.PHONY: $(CHECK_JOBS) $(CXX_JOBS)
# "make -j check" runs the builds side by side
check: $(CHECK_JOBS)
	@echo "######## check: ALL GREEN"
tsan: $(filter %-tsan,$(CHECK_JOBS))
check-cxx: $(CXX_JOBS)
	@echo "######## check-cxx: ALL GREEN"

$(addprefix check-,$(CHECK_CCS)): check-%:
	@echo "######## CC=$*"
	@$(MAKE) --no-print-directory CC=$* SAN= test
$(patsubst %,check-%-san,$(CHECK_CCS)): check-%-san:
	@echo "######## CC=$* SAN=address,undefined"
	@$(MAKE) --no-print-directory CC=$* SAN=address,undefined test
$(patsubst %,check-%-tsan,$(CHECK_CCS)): check-%-tsan:
	@echo "######## CC=$* SAN=thread"
	@$(MAKE) --no-print-directory CC=$* SAN=thread build/$*-thread/test-unit
	@build/$*-thread/test-unit thread_ rt_ rtc_ linux_ cli_

# The library as C++17, tested by the same tests.
cxx-g++ cxx-clang++: cxx-%:
	@echo "######## library as C++17: $*"
	@$(MAKE) --no-print-directory CC=gcc CXXLIB=$* test
cxx-example:
	@echo "######## examples/my_erps_port.h"
	gcc $(CPPFLAGS) -std=c11 -Wall -Wextra -Werror -fsyntax-only -Iexamples \
	  -DERPS_PORT_HEADER='"my_erps_port.h"' $(PORT_LIB_SRC)

# Other CPUs: big endian with 32 and 64 bits, and ARM. All tests run under QEMU user emulation.
CROSS      := powerpc-linux-gnu:qemu-ppc s390x-linux-gnu:qemu-s390x \
              aarch64-linux-gnu:qemu-aarch64 arm-linux-gnueabihf:qemu-arm
CROSS_JOBS := $(foreach c,$(CROSS),cross-$(firstword $(subst :, ,$(c))))
check-cross:
	docker build -q -t liberps-cross tools/cross
	@mkdir -p build/cross
	docker run --rm -u $$(id -u):$$(id -g) -v "$(CURDIR)":/src:ro -v "$(CURDIR)/build/cross":/src/build \
	  -w /src liberps-cross make --no-print-directory -Otarget -j$$(nproc) cross-tests
	@echo "######## check-cross: ALL GREEN"

cross-tests: $(CROSS_JOBS)
.PHONY: $(CROSS_JOBS)
$(CROSS_JOBS): cross-%:
	@echo "######## $*"
	$(Q)$(MAKE) --no-print-directory CC=$*-gcc AR=$*-ar NM=$*-nm \
	  RUN="$(patsubst $*:%,%,$(filter $*:%,$(CROSS))) -L /usr/$*" test

# ---- coverage ---------------------------------------------------------------------------------
cov:
	@rm -rf build/gcc-cov
	$(MAKE) --no-print-directory CC=gcc COV=1 test
	@python3 -I tools/covsum.py build/gcc-cov src/core 95
	@python3 -I tools/covsum.py build/gcc-cov src/cc 95
	@python3 -I tools/covsum.py build/gcc-cov src/rt 90
	@python3 -I tools/covsum.py build/gcc-cov src/cli 90

# ---- benchmark --------------------------------------------------------------------------------
.PHONY: bench
$(BUILD)/bench: $(BUILD)/obj/tests/bench/bench.o $(STATIC)
	$(Q)$(LINK) $(LDFLAGS) -o $@ $^ $(LDLIBS)
bench: $(BUILD)/bench
	@$(BUILD)/bench

# ---- fuzzing ----------------------------------------------------------------------------------
# "make -j fuzz" runs the targets side by side
FUZZ_NAMES   := $(patsubst tests/fuzz/%.c,%,$(wildcard tests/fuzz/fuzz_*.c))
FUZZ_BUILD   := build/fuzz
FUZZ_SECONDS ?= 60
FUZZ_FLAGS   := -std=c11 -O1 -g -Iinclude -Isrc -Itests -DERPS_TESTING -D_DEFAULT_SOURCE \
                -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all -pthread
.PHONY: fuzz $(addprefix run-,$(FUZZ_NAMES))
$(FUZZ_BUILD)/%: tests/fuzz/%.c $(LIB_SRC) $(SIM_SRC) $(wildcard include/erps/*.h src/*/*.h)
	@mkdir -p $(@D)
	$(Q)clang $(FUZZ_FLAGS) -o $@ $< $(LIB_SRC) $(SIM_SRC)
$(addprefix run-,$(FUZZ_NAMES)): run-%: $(FUZZ_BUILD)/%
	@mkdir -p fuzz-corpus/$*
	@echo "== $* ($(FUZZ_SECONDS)s)"
	@$< -max_total_time=$(FUZZ_SECONDS) -print_final_stats=1 -dict=tests/fuzz/dict/erps.dict \
	  -artifact_prefix=$(FUZZ_BUILD)/ fuzz-corpus/$* > $(FUZZ_BUILD)/$*.log 2>&1 || \
	  { tail -40 $(FUZZ_BUILD)/$*.log; exit 1; }
	@grep -E "number_of_executed|DONE" $(FUZZ_BUILD)/$*.log
fuzz: $(addprefix run-,$(FUZZ_NAMES))

# ---- install ----------------------------------------------------------------------------------
# On Linux also the daemon with its systemd unit and a sample configuration
install: lib $(SIMLIB) $(if $(filter Linux,$(UNAME_S)),install-daemon)
	install -d "$(DESTDIR)$(PREFIX)/include/erps" "$(DESTDIR)$(PREFIX)/lib" "$(DESTDIR)$(PREFIX)/lib/pkgconfig" \
	  "$(DESTDIR)$(PREFIX)/share/doc/liberps/assets/draw" "$(DESTDIR)$(PREFIX)/share/doc/liberps/spec"
	install -m 644 LICENSE docs/*.md "$(DESTDIR)$(PREFIX)/share/doc/liberps/"
	install -m 644 docs/assets/draw/*.svg "$(DESTDIR)$(PREFIX)/share/doc/liberps/assets/draw/"
	install -m 644 docs/spec/NOTES.md "$(DESTDIR)$(PREFIX)/share/doc/liberps/spec/"
	install -m 644 include/erps/*.h "$(DESTDIR)$(PREFIX)/include/erps/"
	install -m 644 $(STATIC) $(SIMLIB) "$(DESTDIR)$(PREFIX)/lib/"
	install -m 755 $(SHARED) "$(DESTDIR)$(PREFIX)/lib/liberps.so.$(SOVERSION)"
	ln -sf liberps.so.$(SOVERSION) "$(DESTDIR)$(PREFIX)/lib/liberps.so"
	sed -e 's|@PREFIX@|$(PREFIX)|g' -e 's|@VERSION@|$(VERSION)|g' erps.pc.in > "$(DESTDIR)$(PREFIX)/lib/pkgconfig/erps.pc"

.PHONY: install-daemon
install-daemon: $(BUILD)/erpsd $(BUILD)/erpsctl
	install -d "$(DESTDIR)$(PREFIX)/sbin" "$(DESTDIR)$(PREFIX)/bin" "$(DESTDIR)$(PREFIX)/lib/systemd/system" \
	  "$(DESTDIR)$(PREFIX)/share/doc/liberps"
	install -m 755 $(BUILD)/erpsd "$(DESTDIR)$(PREFIX)/sbin/erpsd"
	install -m 755 $(BUILD)/erpsctl "$(DESTDIR)$(PREFIX)/bin/erpsctl"
	install -m 644 packaging/erpsd.conf "$(DESTDIR)$(PREFIX)/share/doc/liberps/erpsd.conf"
	sed -e 's|@PREFIX@|$(PREFIX)|g' packaging/erpsd.service.in \
	  > "$(DESTDIR)$(PREFIX)/lib/systemd/system/erpsd.service"

clean:
	rm -rf $(BUILD)

distclean:
	rm -rf build fuzz-corpus

help:
	@sed -n '3,21p' Makefile
