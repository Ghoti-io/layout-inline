# Ghoti.io Layout Inline.
#
# The test-executable rules take the static archive as a normal prerequisite,
# because the recipe links it, and the shared library as an order-only one,
# because check-symbols wants it and the tests do not link it.

SUITE := ghoti.io
PROJECT := layout-inline

# The libraries this one depends on.  Each is found by pkg-config and is a hard
# error when it is not.  `font` is the base of the line layout; no source file
# uses it yet.
DEPS := cutil unicode font

# The Ghoti libraries this one may include or link (check-edges), and no exemption from check-libm: the
# conversions between the caller's doubles and the engine's 26.6 are exact, and libm's implementations
# differ by platform.
EDGES_ALLOWED := cutil|unicode|font
LIBM_EXEMPT := no

BUILD ?= release
MAJOR_VERSION := 0
MINOR_VERSION := 0.0
VERSION_MINOR_ONLY := $(word 1,$(subst ., ,$(MINOR_VERSION)))
VERSION_PATCH_ONLY := $(or $(word 2,$(subst ., ,$(MINOR_VERSION))),0)
VERSION := $(MAJOR_VERSION).$(MINOR_VERSION)

# Names this build everywhere: the .pc file, the install directory, the soname
# and the symbol token. Defaults to the major version. Override for a build
# that wants its own identity: make BRANCH=-dev
BRANCH ?= -$(MAJOR_VERSION)

ifeq ($(BRANCH),-$(MAJOR_VERSION))
VERSION_STRING := $(VERSION)
else
VERSION_STRING := $(VERSION)$(BRANCH)
endif

# override: BRANCH may have come from the command line, and a command-line
# variable otherwise beats a plain assignment. Without it, `make BRANCH=-dev
# BUILD=debug` produced a debug build carrying the release token.
ifeq ($(BUILD),debug)
    override BRANCH := $(BRANCH)-debug
    override VERSION_STRING := $(VERSION_STRING)-debug
endif

# Decided here, before the platform rewrite below. `BUILD := linux/$(BUILD)`
# is a plain assignment, so a command-line BUILD=debug stays "debug" and an
# environment BUILD=debug becomes "linux/debug". Testing it up here is true
# in both cases. Release is -O2 because that is what ships.
ifeq ($(BUILD),debug)
OPT_CFLAGS := -O0
else
OPT_CFLAGS := -O2
endif

# The shared object records only the libraries it uses a symbol from.
# pkg-config --libs of a dependency lists that dependency's own dependencies
# too, and without this they would all appear in NEEDED.
ifeq ($(shell uname -s),Linux)
AS_NEEDED := -Wl,--as-needed
else
AS_NEEDED :=
endif

BASE_NAME := lib$(SUITE)-$(PROJECT)$(BRANCH).so
LIBVER_SYMBOL := $(shell echo "ghotiio_$(PROJECT)$(BRANCH)" | sed 's/[.-]/_/g')
BASE_NAME_PREFIX := lib$(SUITE)-$(PROJECT)$(BRANCH)
SO_NAME := $(BASE_NAME).$(MAJOR_VERSION)
STATIC_TARGET := $(BASE_NAME_PREFIX).a
ENV_VARS :=

# Do not assign PKG_CONFIG_PATH. Make exports an inherited variable with
# whatever value the makefile last gave it, so overwriting it handed every
# sub-make a different path from the parent's.
PKG_CONFIG_PATH_ENV := $(PKG_CONFIG_PATH)

UNAME_S := $(shell uname -s)

ifeq ($(UNAME_S), Linux)
	OS_NAME := Linux
	LIB_EXTENSION := so
	OS_SPECIFIC_CXX_FLAGS := -shared
	OS_SPECIFIC_LIBRARY_NAME_FLAG := -Wl,-soname,$(SO_NAME)
	TARGET := $(SO_NAME).$(MINOR_VERSION)
	EXE_EXTENSION :=
	PC_INSTALL_PATH := /usr/local/share/pkgconfig
	INCLUDE_INSTALL_PATH := /usr/local/include
	LIB_INSTALL_PATH := /usr/local/lib
	PC_INCLUDE_DIR := $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH)
	PC_LIB_DIR := $(LIB_INSTALL_PATH)/$(SUITE)
	override BUILD := linux/$(BUILD)

else ifeq ($(UNAME_S), Darwin)
	OS_NAME := Mac
	LIB_EXTENSION := dylib
	OS_SPECIFIC_CXX_FLAGS := -shared
	OS_SPECIFIC_LIBRARY_NAME_FLAG := -Wl,-install_name,$(BASE_NAME_PREFIX).dylib
	TARGET := $(BASE_NAME_PREFIX).dylib
	EXE_EXTENSION :=
	PC_INSTALL_PATH := /usr/local/share/pkgconfig
	INCLUDE_INSTALL_PATH := /usr/local/include
	LIB_INSTALL_PATH := /usr/local/lib
	PC_INCLUDE_DIR := $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH)
	PC_LIB_DIR := $(LIB_INSTALL_PATH)/$(SUITE)
	override BUILD := mac/$(BUILD)

# TODO(windows): the Windows branches in this file have never been run for this
# library.
else ifeq ($(findstring MINGW32_NT,$(UNAME_S)),MINGW32_NT)
	OS_NAME := Windows
	LIB_EXTENSION := dll
	OS_SPECIFIC_CXX_FLAGS := -shared
	OS_SPECIFIC_LIBRARY_NAME_FLAG = -Wl,--out-implib,$(APP_DIR)/$(BASE_NAME_PREFIX).dll.a
	TARGET := $(BASE_NAME_PREFIX).dll
	EXE_EXTENSION := .exe
	PC_INSTALL_PATH := /mingw32/lib/pkgconfig
	INCLUDE_INSTALL_PATH := /mingw32/include
	LIB_INSTALL_PATH := /mingw32/lib
	BIN_INSTALL_PATH := /mingw32/bin
	PC_INCLUDE_DIR = $(shell cygpath -m $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH))
	PC_LIB_DIR = $(shell cygpath -m $(LIB_INSTALL_PATH)/$(SUITE))
	override BUILD := win32/$(BUILD)

else ifeq ($(findstring MINGW64_NT,$(UNAME_S)),MINGW64_NT)
	OS_NAME := Windows
	LIB_EXTENSION := dll
	OS_SPECIFIC_CXX_FLAGS := -shared
	OS_SPECIFIC_LIBRARY_NAME_FLAG = -Wl,--out-implib,$(APP_DIR)/$(BASE_NAME_PREFIX).dll.a
	TARGET := $(BASE_NAME_PREFIX).dll
	EXE_EXTENSION := .exe
	PC_INSTALL_PATH := /mingw64/lib/pkgconfig
	INCLUDE_INSTALL_PATH := /mingw64/include
	LIB_INSTALL_PATH := /mingw64/lib
	BIN_INSTALL_PATH := /mingw64/bin
	PC_INCLUDE_DIR = $(shell cygpath -m $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH))
	PC_LIB_DIR = $(shell cygpath -m $(LIB_INSTALL_PATH)/$(SUITE))
	override BUILD := win64/$(BUILD)

else
    $(error Unsupported OS: $(UNAME_S))
endif

ifdef PREFIX
INCLUDE_INSTALL_PATH := $(PREFIX)/include
LIB_INSTALL_PATH := $(PREFIX)/lib
BIN_INSTALL_PATH := $(PREFIX)/bin
PC_INSTALL_PATH := $(PREFIX)/share/pkgconfig
ifeq ($(OS_NAME), Windows)
PC_INCLUDE_DIR = $(shell cygpath -m $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH))
PC_LIB_DIR = $(shell cygpath -m $(LIB_INSTALL_PATH)/$(SUITE))
else
PC_INCLUDE_DIR := $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH)
PC_LIB_DIR := $(LIB_INSTALL_PATH)/$(SUITE)
endif
LDCONF_INSTALL_PATH :=
endif

PKG_CONFIG_LOOKUP_PATH := $(if $(PKG_CONFIG_PATH_ENV),$(PKG_CONFIG_PATH_ENV):)$(PC_INSTALL_PATH)

CC := cc

# On 32-bit x86 a double is computed in SSE, not in the x87 stack, whose 80-bit
# registers round a sum twice; the conversions between the caller's doubles and
# the engine's 26.6 must give the same bits everywhere. -ffp-contract=off is
# named, not inherited: a fused multiply-add rounds once where the code rounds
# twice, GCC contracts by default in the GNU modes and clang's default is "on".
# tools/check-fp-contract.sh fails when a compile-flag set lacks it, and
# tools/check-no-x87.sh when an object holds an x87 instruction.
# The compiler is asked what it builds for, not the machine it runs on: a cross
# compiler and `CC="gcc -m32"` on a 64-bit host need the flags too
# (tools/check-arch-flags.sh).
ARCH_FP_FLAGS := $(if $(shell $(CC) $(EXTRA_CFLAGS) -dM -E -x c /dev/null 2>/dev/null | grep -w __i386__),-msse2 -mfpmath=sse)

CXX := g++
CXXFLAGS := -pedantic-errors -Wall -Wextra -Werror -Wno-error=unused-function -Wfatal-errors -std=c++20 -O1 -g -ffp-contract=off $(ARCH_FP_FLAGS) $(EXTRA_CXXFLAGS)
# -Wstrict-aliasing=1 and -fstrict-aliasing, named rather than inherited.
# -Wall sets the aliasing warning to level 3, which is silent on the probe
# check-aliasing compiles. An explicit level beats -Wall from either side.
# -fstrict-aliasing is off below -O2 unless named, so a debug or coverage
# tree would otherwise have the warning armed and the assumption off.
# The probe is a pointer parameter stored through a second variable: that
# shape is reported at level 1 and silent at 0, 2, and 3. Do not simplify it
# to `*(int *)&local`, which fires at every level from 1 up and certifies
# nothing. check-aliasing is the measurement.
CFLAGS := -pedantic-errors -Wall -Wextra -Werror -Wfloat-conversion -fstrict-aliasing -Wstrict-aliasing=1 -Wno-error=unused-function -Wfatal-errors -std=c17 $(OPT_CFLAGS) -ffp-contract=off -fno-math-errno $(ARCH_FP_FLAGS) -g $(EXTRA_CFLAGS)
ifeq ($(OS_NAME), Windows)
CFLAGS += -DGLAYINLINE_STATIC
CXXFLAGS += -DGLAYINLINE_STATIC
endif
LIB_CFLAGS := $(CFLAGS) -fvisibility=hidden -DGLAYINLINE_BUILD $(EXTRA_CFLAGS)
LDFLAGS := -L /usr/lib -lstdc++ -lm $(EXTRA_LDFLAGS)
ifdef PREFIX
LDFLAGS += -Wl,-rpath,$(LIB_INSTALL_PATH)/$(SUITE)
ifeq ($(OS_NAME), Windows)
export PATH := $(BIN_INSTALL_PATH):$(PATH)
endif
endif

BUILD_DIR := ./build/$(BUILD)
OBJ_DIR := $(BUILD_DIR)/objects
FLAGS_STAMP := $(OBJ_DIR)/.flags
GEN_DIR := $(BUILD_DIR)/generated
APP_DIR := $(BUILD_DIR)/apps

ifeq ($(UNAME_S), Linux)
	LIB_CFLAGS += -fPIC
endif

INCLUDE := -I include/ -I $(GEN_DIR)/

# libver-gen writes the generated header, which needs no dependency.
DEPLESS_GOALS := docs docs-pdf clean fuzz-clean cloc help libver-gen
ifeq ($(filter-out $(DEPLESS_GOALS),$(or $(MAKECMDGOALS),all)),)
SKIP_DEP_CHECK := 1
endif

# The names carry $(BRANCH). ghoti.io-cutil never matches the installed file.
DEP_PCS := $(foreach d,$(DEPS),ghoti.io-$(d)$(BRANCH))
$(foreach pc,$(DEP_PCS),$(if $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --exists $(pc) 2>/dev/null && echo yes),,$(if $(SKIP_DEP_CHECK),,$(error $(pc) was not found by pkg-config. Build and install the suite's libraries in dependency order into a local prefix (the suite repository's install.sh does it), then pass the same PREFIX here - or point PKG_CONFIG_PATH at the directory holding its .pc file. There is deliberately no sibling-checkout fallback.))))
DEP_CFLAGS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --cflags $(DEP_PCS) 2>/dev/null)
DEP_LIBS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --libs $(DEP_PCS) 2>/dev/null)
INCLUDE += $(DEP_CFLAGS)

SOURCES := $(shell find src -type f -name '*.c')
LIBOBJECTS := $(patsubst src/%.c,$(OBJ_DIR)/%.o,$(SOURCES))

TESTFLAGS := `PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --libs --cflags gtest`

# There is no `fuzz` target: nothing here reads input yet.  The first function
# that does brings its fuzzer with it.
#
# coverage clears this: --coverage links the gcov runtime, whose mangle_path
# check-symbols is right to reject in a shipping library.
TEST_GATES ?= check-symbols check-aliasing check-stamps examples check-layout-unit-snapshot check-oracle-model check-phrase-model check-seeds fuzz-replay check-arch-flags check-fp-contract check-edges check-libm check-no-x87 check-gates check-sanitizer-build

VALGRIND_FLAGS := --leak-check=full --show-leak-kinds=definite,indirect,possible --track-origins=yes --error-exitcode=1

# Where the tests' fixture files are; a test reads GLAYINLINE_TEST_DATA from its environment first.
TEST_DATA := $(CURDIR)/tests/data
TEST_HELPER_SRC := $(wildcard tests/test_helpers.cpp)
TEST_HELPER_OBJ := $(patsubst tests/%.cpp,$(OBJ_DIR)/tests/%.o,$(TEST_HELPER_SRC))

# The archive, not the shared library: a static link resolves hidden symbols.
# --whole-archive because a constructor-registered object would otherwise be
# dropped. The archive is a normal prerequisite of every test, so a clean
# tree builds it; the .so is order-only because check-symbols wants it and
# the tests do not link it.
SELF_LIBRARY := -Wl,--whole-archive $(APP_DIR)/$(STATIC_TARGET) -Wl,--no-whole-archive $(DEP_LIBS)

ifeq ($(OS_NAME), Windows)
TEST_LDFLAGS := -Wl,--wrap=__mingw_fprintf
else
TEST_LDFLAGS :=
endif

TEST_PAIRS := $(shell find tests -type f -name 'test_*.cpp' 2>/dev/null | sort | grep -v test_helpers | while read f; do \
	echo "$$f|$$(basename "$$f" .cpp | sed 's/test_/test/; s/^test\([a-z]\)/test\U\1/')"; done)
TEST_SOURCES := $(foreach pair,$(TEST_PAIRS),$(word 1,$(subst |, ,$(pair))))
TEST_NAMES := $(foreach pair,$(TEST_PAIRS),$(word 2,$(subst |, ,$(pair))))
TEST_EXECUTABLES := $(addprefix $(APP_DIR)/,$(addsuffix $(EXE_EXTENSION),$(TEST_NAMES)))

EXAMPLE_SOURCES := $(shell find examples -type f -name '*.c' 2>/dev/null)
EXAMPLES := $(patsubst examples/%.c,$(APP_DIR)/examples/%$(EXE_EXTENSION),$(EXAMPLE_SOURCES))

WORK_TARGET := $(BASE_NAME_PREFIX)-work.a
WORK_ARCHIVE := ./build/$(BUILD)-work/apps/$(WORK_TARGET)

all: $(APP_DIR)/$(TARGET) $(APP_DIR)/$(STATIC_TARGET) ## Build shared + static libraries

TEST_DEPFILES := $(foreach pair,$(TEST_PAIRS),$(OBJ_DIR)/tests/$(basename $(notdir $(word 1,$(subst |, ,$(pair))))).d)
DEPFILES := $(LIBOBJECTS:.o=.d) $(TEST_HELPER_OBJ:.o=.d) $(TEST_DEPFILES)
-include $(DEPFILES)

LIBVER_GEN := $(GEN_DIR)/ghoti.io/$(PROJECT)/libver_gen.h

.PHONY: force-libver
force-libver:

$(LIBVER_GEN): force-libver
	@if [ -z "$(LIBVER_SYMBOL)" ]; then \
		printf "### LIBVER_SYMBOL is empty ###\n" >&2; \
		printf "Every exported symbol would lose its version namespace.\n" >&2; \
		exit 1; \
	fi
	@mkdir -p $(@D)
	@printf '%s\n' \
		'// Generated by the Makefile. Do not edit; it is written from the Makefile'"'"'s BRANCH.' \
		'#ifndef GHOTI_IO_GLAYINLINE_LIBVER_GEN_H' \
		'#define GHOTI_IO_GLAYINLINE_LIBVER_GEN_H' \
		'' \
		'/** The symbol namespace for this build, from the Makefile'"'"'s BRANCH. */' \
		'#define GHOTIIO_LAYOUT_INLINE_NAME $(LIBVER_SYMBOL)' \
		'' \
		'/** Human-readable version of this build. */' \
		'#define GHOTIIO_LAYOUT_INLINE_VERSION "$(VERSION_STRING)"' \
		'' \
		'/** The same version as three integers. */' \
		'#define GHOTIIO_LAYOUT_INLINE_VERSION_MAJOR $(MAJOR_VERSION)' \
		'#define GHOTIIO_LAYOUT_INLINE_VERSION_MINOR $(VERSION_MINOR_ONLY)' \
		'#define GHOTIIO_LAYOUT_INLINE_VERSION_PATCH $(VERSION_PATCH_ONLY)' \
		'' \
		'#endif // GHOTI_IO_GLAYINLINE_LIBVER_GEN_H' > $@.tmp
	@if cmp -s $@.tmp $@; then rm -f $@.tmp; else mv $@.tmp $@; fi

libver-gen: $(LIBVER_GEN) ## Write the generated version header (needs no dependency)

$(OBJ_DIR)/%.o: src/%.c $(FLAGS_STAMP) | $(LIBVER_GEN)
	@mkdir -p $(@D)
	$(CC) $(LIB_CFLAGS) $(INCLUDE) -c $< -MMD -MP -MF $(@:.o=.d) -o $@

$(APP_DIR)/$(TARGET): $(LIBOBJECTS)
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(LDFLAGS) $(AS_NEEDED) $(DEP_LIBS) $(OS_SPECIFIC_LIBRARY_NAME_FLAG)
ifeq ($(OS_NAME), Linux)
	@ln -f -s $(TARGET) $(APP_DIR)/$(SO_NAME)
	@ln -f -s $(SO_NAME) $(APP_DIR)/$(BASE_NAME)
endif

$(APP_DIR)/$(STATIC_TARGET): $(LIBOBJECTS)
	@mkdir -p $(@D)
	@rm -f $@
	ar rcs $@ $^

ifneq ($(TEST_HELPER_SRC),)
$(TEST_HELPER_OBJ): $(TEST_HELPER_SRC) $(FLAGS_STAMP) | $(LIBVER_GEN)
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $(INCLUDE) -c $< -MMD -MP -MF $(@:.o=.d) -o $@
endif

$(OBJ_DIR)/tests/%.o: tests/%.cpp $(FLAGS_STAMP) | $(LIBVER_GEN)
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $(INCLUDE) -Itests -DGLAYINLINE_TEST_DATA=\"$(TEST_DATA)\" -c $< -MMD -MP -MF $(@:.o=.d) -o $@

$(OBJ_DIR)/tests/%.o: tests/unit/%.cpp $(FLAGS_STAMP) | $(LIBVER_GEN)
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $(INCLUDE) -Itests -DGLAYINLINE_TEST_DATA=\"$(TEST_DATA)\" -c $< -MMD -MP -MF $(@:.o=.d) -o $@

define test-executable-rule
TEST_OBJ_$1 := $(OBJ_DIR)/tests/$(basename $(notdir $1)).o

$(APP_DIR)/$2$(EXE_EXTENSION): $$(TEST_OBJ_$1) $(TEST_HELPER_OBJ) \
		$(APP_DIR)/$(STATIC_TARGET) | $(APP_DIR)/$(TARGET)
	@mkdir -p $$(@D)
	$(CXX) $(CXXFLAGS) -o $$@ $$(TEST_OBJ_$1) $(TEST_HELPER_OBJ) $(LDFLAGS) $(TEST_LDFLAGS) $(SELF_LIBRARY) $(DEP_LIBS) $(TESTFLAGS)
endef

$(foreach pair,$(TEST_PAIRS),\
	$(eval $(call test-executable-rule,$(word 1,$(subst |, ,$(pair))),$(word 2,$(subst |, ,$(pair))))))

$(APP_DIR)/examples/%$(EXE_EXTENSION): examples/%.c $(APP_DIR)/$(STATIC_TARGET) \
		$(FLAGS_STAMP) | $(APP_DIR)/$(TARGET) $(LIBVER_GEN)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(INCLUDE) -o $@ $< $(LDFLAGS) $(SELF_LIBRARY) $(DEP_LIBS)

.PHONY: clean cloc docs docs-pdf examples coverage check-symbols check-stamps check-aliasing check-layout-unit-snapshot check-hyphen
.PHONY: libver-gen
.PHONY: oracle-build oracle-build-firefox oracle-version oracle-corpus oracle-corpus-clean check-oracle check-oracle-layout check-oracle-css check-oracle-css-l1 check-oracle-pango check-oracle-orientation check-oracle-flow check-oracle-layout-l2 check-oracle-layout-l3b check-oracle-layout-l4 check-oracle-kashida check-layout check-layout-l1 check-layout-l1-mutations check-layout-l2 check-layout-l2-mutations check-layout-l3 check-layout-l3-mutations check-layout-l3b check-layout-l3b-mutations check-layout-l4 check-layout-l4-mutations
.PHONY: fuzz fuzz-clean fuzz-layout fuzz-run-layout fuzz-replay check-seeds check-phrase-model check-oracle-model check-fp-contract check-edges check-libm check-no-x87 check-gates
.PHONY: all install test test-quiet test-asan test-valgrind test-valgrind-quiet test-watch uninstall watch check-sanitizer-build
.PHONY: all-debug install-debug test-debug test-valgrind-debug test-watch-debug uninstall-debug watch-debug

watch: ## Watch sources and rebuild
	@while true; do \
		make --no-print-directory all; \
		inotifywait -qr -e modify -e create -e delete -e move src include tests Makefile; \
		done

test-watch: ## Watch sources and rerun the tests
	@while true; do \
		make --no-print-directory test; \
		inotifywait -qr -e modify -e create -e delete -e move src include tests Makefile; \
		done

examples: $(APP_DIR)/$(TARGET) $(EXAMPLES) ## Build the examples

# The dependencies' library directories, from the -L words pkg-config gave, so
# a test run finds them when they are installed in a prefix of their own.
EMPTY :=
SPACE := $(EMPTY) $(EMPTY)
DEP_LIB_DIRS := $(subst $(SPACE),:,$(strip $(patsubst -L%,%,$(filter -L%,$(DEP_LIBS)))))
TEST_LD_PATH := $(APP_DIR):$(LIB_INSTALL_PATH)/$(SUITE)$(if $(DEP_LIB_DIRS),:$(DEP_LIB_DIRS))

check-edges: $(APP_DIR)/$(TARGET) ## Fail on an #include or NEEDED edge outside EDGES_ALLOWED
	@tools/check-edges.sh --allowed '$(EDGES_ALLOWED)' --self $(PROJECT) --includes .
	@tools/check-edges.sh --allowed '$(EDGES_ALLOWED)' --self $(PROJECT) --links $(APP_DIR)

check-gates: ## Prove each gate fails on its planted violation and passes its control
	@CC='$(CC)' GATE_PROJECT='$(PROJECT)' GATE_ALLOWED='$(EDGES_ALLOWED)' GATE_LIBM_EXEMPT='$(LIBM_EXEMPT)' tools/check-gates.sh

check-fp-contract: ## Fail if a compile-flag set lacks -ffp-contract=off (a fused multiply-add changes bits)
	@tools/check-fp-contract.sh

.PHONY: check-arch-flags print-arch-fp-flags
print-arch-fp-flags:
	@echo '$(ARCH_FP_FLAGS)'

check-arch-flags: ## Fail unless the SSE flags follow the compiler's target, not the build machine
	@CC='$(CC)' EXTRA_CFLAGS='$(EXTRA_CFLAGS)' MAKE='$(MAKE_COMMAND)' tools/check-arch-flags.sh

check-libm: $(APP_DIR)/$(TARGET) $(APP_DIR)/$(STATIC_TARGET) ## Fail if any libm function is referenced or defined
	@tools/check-libm.sh $(APP_DIR)/$(TARGET) $(APP_DIR)/$(STATIC_TARGET)

check-no-x87: $(APP_DIR)/$(STATIC_TARGET) ## Fail if an x86 object holds an x87 instruction
	@tools/check-no-x87.sh $(APP_DIR)/$(STATIC_TARGET)

check-phrase-model: ## Check that the Japanese phrase model was made from the committed labels and trainer
	@python3 tools/layout/train_phrase_model.py --check

check-oracle-model: ## Hold the line model of check-oracle-layout to lines worked out by hand (needs no image)
	@python3 -B $(CURDIR)/tools/oracle/layout_model_test.py

check-layout-unit-snapshot: $(APP_DIR)/testLayout$(EXE_EXTENSION) ## Compare unit layout cases field by field with their baseline snapshot
	@mkdir -p build/oracle/layout
	@: > build/oracle/layout/unit-layout-snapshot.jsonl
	@GHOTI_UNIT_LAYOUT_SNAPSHOT=build/oracle/layout/unit-layout-snapshot.jsonl \
		LD_LIBRARY_PATH="$(TEST_LD_PATH)" $(APP_DIR)/testLayout$(EXE_EXTENSION) --gtest_brief=1
# Compared as sets of lines: a test that builds two paragraphs in one expression runs them in the order the target's compiler
# evaluates the arguments (the other way round on aarch64), and each line is complete, so the order carries nothing.
	@LC_ALL=C sort tests/data/golden/unit-layout-snapshot.jsonl > build/oracle/layout/golden.sorted
	@LC_ALL=C sort build/oracle/layout/unit-layout-snapshot.jsonl > build/oracle/layout/unit-layout-snapshot.sorted
	@cmp build/oracle/layout/golden.sorted build/oracle/layout/unit-layout-snapshot.sorted

check-aliasing: ## Fail if -Wstrict-aliasing is not armed at level 1
	@mkdir -p $(BUILD_DIR)
	@printf 'int glayinline_alias_probe(float * f);\nint glayinline_alias_probe(float * f) { int * i = (int *)f; *i = 7; return *i; }\n' > $(BUILD_DIR)/alias_probe.c
	@printf 'int glayinline_alias_clean(int * i);\nint glayinline_alias_clean(int * i) { *i = 7; return *i; }\n' > $(BUILD_DIR)/alias_clean.c
	@probe=$$($(CC) $(CFLAGS) -Wno-error -c $(BUILD_DIR)/alias_probe.c -o $(BUILD_DIR)/alias_probe.o 2>&1); \
	ctl=$$($(CC) $(CFLAGS) -Wno-error -c $(BUILD_DIR)/alias_clean.c -o $(BUILD_DIR)/alias_clean.o 2>&1); ctlrc=$$?; \
	if [ $$ctlrc -ne 0 ]; then \
		printf 'check-aliasing: the control file did not compile, so this gate is measuring nothing:\n%s\n' "$$ctl" >&2; \
		exit 1; \
	fi; \
	if printf '%s' "$$ctl" | grep -q 'strict-aliasing'; then \
		printf 'check-aliasing: the control file drew a strict-aliasing diagnostic, so the probe proves nothing:\n%s\n' "$$ctl" >&2; \
		exit 1; \
	fi; \
	if printf '%s' "$$probe" | grep -q 'strict-aliasing'; then \
		printf 'check-aliasing: the planted violation is reported\n'; \
		exit 0; \
	fi; \
	qout=$$($(CC) -Q --help=warnings $(CFLAGS) 2>/dev/null); qrc=$$?; \
	level=$$(printf '%s' "$$qout" | awk '/-Wstrict-aliasing=</{print $$2}'); \
	if [ $$qrc -ne 0 ] || [ -z "$$level" ]; then \
		printf 'check-aliasing: no diagnostic, and %s reports no -Wstrict-aliasing level. That is a compiler which accepts the option and implements nothing.\n' "$(CC)" >&2; \
	elif [ "$$level" = 1 ]; then \
		printf 'check-aliasing: level 1 is set and the planted store still drew no diagnostic.\n' >&2; \
	else \
		printf 'check-aliasing: CFLAGS resolves to -Wstrict-aliasing=%s; only level 1 reports this probe.\n' "$$level" >&2; \
	fi; \
	exit 1

check-stamps: ## Fail if a compile rule names no flags stamp, or a stamp omits a variable
	@python3 tools/check-stamps.py

####################################################################
# Symbols
####################################################################

check-symbols: $(APP_DIR)/$(TARGET) ## Fail if any exported symbol lacks the version namespace
ifeq ($(OS_NAME), Linux)
	@leaked=$$(nm -D --defined-only $(APP_DIR)/$(TARGET) \
		| awk '$$2 ~ /^[TDBR]$$/ {print $$3}' \
		| grep -v '^$(LIBVER_SYMBOL)_' | grep -v '^_' || true); \
	if [ -n "$$leaked" ]; then \
		printf '### Exported symbols missing the $(LIBVER_SYMBOL)_ namespace ###\n%s\n' "$$leaked" >&2; \
		exit 1; \
	fi
	@unexported=$$(find include -name '*.h' -exec awk '/^#if DOXYGEN/{d=1} d==0 && /^[a-z_][A-Za-z0-9_ ]*\**[[:space:]]*glayinline_[a-z0-9_]+[[:space:]]*\(/{print FILENAME": "$$0} /^#endif/{d=0}' {} + \
		| grep -vE 'typedef|static inline' || true); \
	if [ -n "$$unexported" ]; then \
		printf '### Public declarations without GLAYINLINE_API ###\n%s\n' "$$unexported" >&2; \
		exit 1; \
	fi
	@split=$$(nm -D --undefined-only $(APP_DIR)/$(TARGET) \
		| awk '{print $$2}' | grep '^$(LIBVER_SYMBOL)_' || true); \
	if [ -n "$$split" ]; then \
		printf '### Renamed but undefined - a split symbol ###\n%s\n' "$$split" >&2; \
		exit 1; \
	fi
	@nomacros=$$(find include src -name '*.h' \
		! -name 'libver.h' ! -name 'libver_gen.h' ! -name 'namespace.h' ! -name 'macros.h' \
		-exec grep -L '#include <ghoti.io/$(PROJECT)/macros.h>' {} + || true); \
	if [ -n "$$nomacros" ]; then \
		printf '### Headers that do not include macros.h ###\n%s\n' "$$nomacros" >&2; \
		exit 1; \
	fi
	@badguards=$$(find include src -name '*.h' -exec awk 'FNR==1{d=0} !d && /^#ifndef/{print $$2; d=1}' {} + \
		| awk '$$1 !~ /^GHOTI_IO_GLAYINLINE_/ {print $$1}' || true); \
	if [ -n "$$badguards" ]; then \
		printf '### Include guards with the wrong prefix ###\n%s\n' "$$badguards" >&2; \
		exit 1; \
	fi
	@dupguards=$$(find include src -name '*.h' -exec awk 'FNR==1{d=0} !d && /^#ifndef/{print $$2; d=1}' {} + \
		| sort | uniq -d || true); \
	if [ -n "$$dupguards" ]; then \
		printf '### Headers sharing an include guard ###\n%s\n' "$$dupguards" >&2; \
		exit 1; \
	fi
	@printf 'Every exported symbol carries the %s_ namespace.\n' "$(LIBVER_SYMBOL)"
else
	@printf 'check-symbols: skipped (Linux only)\n'
endif

# The programs are a target beside the gates, not the recipe of `test`: make does not run the recipe of a target one of
# whose prerequisites failed, with -k either, so one failing gate used to leave every test program unrun. With `make -k
# test` the programs now run whatever a gate does, and `test` fails if either does. .WAIT keeps them after the gates under
# -j; a make older than 4.4 takes it for the empty target it is here.
.PHONY: run-tests .WAIT
.WAIT:

test: $(APP_DIR)/$(TARGET) $(TEST_EXECUTABLES) $(TEST_GATES) .WAIT run-tests ## Build and run the tests

run-tests: $(APP_DIR)/$(TARGET) $(TEST_EXECUTABLES)
	@failed=""; \
	for test_exe in $(TEST_EXECUTABLES); do \
		test_name=$$(basename $$test_exe $(EXE_EXTENSION)); \
		printf '\n### Running %s ###\n\n' "$$test_name"; \
		LD_LIBRARY_PATH="$(TEST_LD_PATH)" $$test_exe --gtest_brief=1 || failed="$$failed $$test_name"; \
	done; \
	if [ -n "$$failed" ]; then printf '\n### Failing suites:%s ###\n' "$$failed" >&2; exit 1; fi

test-quiet: $(APP_DIR)/$(TARGET) $(TEST_EXECUTABLES) ## Run tests, one line per suite
	@total_tests=0; total_passed=0; total_failed=0; total_time=0; failed_suites=""; any_failed=0; \
	printf '\n%-30s %8s %10s %s\n' "Test Suite" "Tests" "Time" "Status"; \
	for test_exe in $(TEST_EXECUTABLES); do \
		test_name=$$(basename $$test_exe $(EXE_EXTENSION)); \
		output=$$(LD_LIBRARY_PATH="$(TEST_LD_PATH)" $$test_exe --gtest_brief=1 2>&1); \
		exit_code=$$?; \
		num_tests=$$(echo "$$output" | grep -oP '\[\s*=+\s*\]\s*\K\d+(?=\s+tests?)' | head -1); \
		time_ms=$$(echo "$$output" | grep -oP '\(\K\d+(?=\s*ms\s*total\))' | head -1); \
		[ -z "$$num_tests" ] && num_tests=0; \
		[ -z "$$time_ms" ] && time_ms=0; \
		total_tests=$$((total_tests + num_tests)); \
		total_time=$$((total_time + time_ms)); \
		if [ $$exit_code -eq 0 ]; then \
			total_passed=$$((total_passed + num_tests)); \
			printf '%-30s %8d %8dms PASS\n' "$$test_name" "$$num_tests" "$$time_ms"; \
		else \
			any_failed=1; \
			failures=$$(echo "$$output" | grep -oP '\[\s*FAILED\s*\]\s*\K\d+' | head -1); \
			[ -z "$$failures" ] && failures=$$num_tests; \
			[ "$$failures" -eq 0 ] && failures=1; \
			total_failed=$$((total_failed + failures)); \
			total_passed=$$((total_passed + num_tests - failures)); \
			printf '%-30s %8d %8dms FAIL (exit %d)\n' "$$test_name" "$$num_tests" "$$time_ms" "$$exit_code"; \
			failed_suites="$$failed_suites\n=== $$test_name FAILURES ===\n$$output\n"; \
		fi; \
	done; \
	if [ $$any_failed -eq 0 ]; then \
		printf '%-30s %8d %6dms PASS\n\n' "TOTAL" "$$total_tests" "$$total_time"; \
	else \
		printf '%-30s %8d %6dms FAIL (%d failed)\n' "TOTAL" "$$total_tests" "$$total_time" "$$total_failed"; \
		printf '%s\n' "$$failed_suites"; \
		exit 1; \
	fi

test-valgrind: $(APP_DIR)/$(TARGET) $(TEST_EXECUTABLES) ## Run the tests under Valgrind
ifeq ($(OS_NAME), Linux)
	@for test_exe in $(TEST_EXECUTABLES); do \
		printf '\n### Valgrind %s ###\n\n' "$$(basename $$test_exe)"; \
		LD_LIBRARY_PATH="$(TEST_LD_PATH)" valgrind $(VALGRIND_FLAGS) $$test_exe --gtest_brief=1 || exit 1; \
	done
else
	@printf 'Valgrind is only available on Linux\n' >&2; exit 1
endif

test-valgrind-quiet: $(APP_DIR)/$(TARGET) $(TEST_EXECUTABLES) ## Valgrind, one line per suite
ifeq ($(OS_NAME), Linux)
	@total_tests=0; total_failed=0; total_time=0; failed_suites=""; \
	printf '\n%-30s %8s %10s %s\n' "Test Suite (Valgrind)" "Tests" "Time" "Status"; \
	for test_exe in $(TEST_EXECUTABLES); do \
		test_name=$$(basename $$test_exe $(EXE_EXTENSION)); \
		output=$$(LD_LIBRARY_PATH="$(TEST_LD_PATH)" valgrind $(VALGRIND_FLAGS) $$test_exe --gtest_brief=1 2>&1); \
		exit_code=$$?; \
		num_tests=$$(echo "$$output" | grep -oP '\[\s*=+\s*\]\s*\K\d+(?=\s+tests?)' | head -1); \
		time_ms=$$(echo "$$output" | grep -oP '\(\K\d+(?=\s*ms\s*total\))' | head -1); \
		[ -z "$$num_tests" ] && num_tests=0; \
		[ -z "$$time_ms" ] && time_ms=0; \
		total_tests=$$((total_tests + num_tests)); \
		total_time=$$((total_time + time_ms)); \
		has_leak=$$(echo "$$output" | grep -c "are definitely lost\|are indirectly lost\|are possibly lost" || true); \
		if [ $$exit_code -eq 0 ] && [ $$has_leak -eq 0 ]; then \
			printf '%-30s %8d %8dms PASS\n' "$$test_name" "$$num_tests" "$$time_ms"; \
		else \
			total_failed=$$((total_failed + 1)); \
			printf '%-30s %8d %8dms FAIL\n' "$$test_name" "$$num_tests" "$$time_ms"; \
			failed_suites="$$failed_suites\n=== $$test_name ===\n$$output\n"; \
		fi; \
	done; \
	if [ $$total_failed -eq 0 ]; then \
		printf '%-30s %8d %6dms PASS\n\n' "TOTAL" "$$total_tests" "$$total_time"; \
	else \
		printf '%-30s %8d %6dms FAIL (%d suites)\n' "TOTAL" "$$total_tests" "$$total_time" "$$total_failed"; \
		printf '%s\n' "$$failed_suites"; \
		exit 1; \
	fi
else
	@printf 'Valgrind is only available on Linux\n' >&2; exit 1
endif

####################################################################
# Counted work: the library with a count of its basic blocks, in a tree of its own
####################################################################

# A library that builds on this one can hold the work of a page to its size only if it sees the work done here, where most
# of a paragraph's is. So on Linux an archive of the same sources is installed beside the library, in which every basic
# block calls __sanitizer_cov_trace_pc(), which the program that links it defines. Its path is the `work_library` variable
# of the .pc file. Nothing links it that does not ask for it by that name.
WORK_FLAGS := -fsanitize-coverage=trace-pc
WORK_BUILD_DIR := ./build/$(BUILD)-work
WORK_OBJ_DIR := $(WORK_BUILD_DIR)/objects
WORK_FLAGS_STAMP := $(WORK_OBJ_DIR)/.flags
WORK_LIBOBJECTS := $(patsubst src/%.c,$(WORK_OBJ_DIR)/%.o,$(SOURCES))
-include $(WORK_LIBOBJECTS:.o=.d)

$(WORK_OBJ_DIR)/%.o: src/%.c $(WORK_FLAGS_STAMP) | $(LIBVER_GEN)
	@mkdir -p $(@D)
	$(CC) $(LIB_CFLAGS) $(WORK_FLAGS) $(INCLUDE) -c $< -MMD -MP -MF $(@:.o=.d) -o $@

$(WORK_ARCHIVE): $(WORK_LIBOBJECTS)
	@mkdir -p $(@D)
	@rm -f $@
	ar rcs $@ $^

$(WORK_FLAGS_STAMP): force-flags
	@mkdir -p $(@D)
	@printf '%s\n' '$(CC) $(LIB_CFLAGS) $(WORK_FLAGS) $(INCLUDE)' > $@.new
	@cmp -s $@.new $@ 2>/dev/null && rm -f $@.new || mv -f $@.new $@

####################################################################
# ASan + UBSan, in their own tree
####################################################################

UBSAN_CHECKS := undefined,float-cast-overflow
ASAN_UBSAN_FLAGS := -fsanitize=address,$(UBSAN_CHECKS) -fno-sanitize-recover=$(UBSAN_CHECKS) -fno-omit-frame-pointer -g -O1
COV_BUILD_DIR := ./build/$(BUILD)-cov
ASAN_BUILD_DIR := ./build/$(BUILD)-asan
ASAN_OBJ_DIR := $(ASAN_BUILD_DIR)/objects
ASAN_FLAGS_STAMP := $(ASAN_OBJ_DIR)/.flags
ASAN_APP_DIR := $(ASAN_BUILD_DIR)/apps
ASAN_LIBOBJECTS := $(patsubst src/%.c,$(ASAN_OBJ_DIR)/%.o,$(SOURCES))
ASAN_DEPFILES := $(ASAN_LIBOBJECTS:.o=.d) \
	$(foreach pair,$(TEST_PAIRS),$(ASAN_OBJ_DIR)/tests/$(basename $(notdir $(word 1,$(subst |, ,$(pair))))).d)
-include $(ASAN_DEPFILES)
ASAN_ARCHIVE := $(ASAN_APP_DIR)/$(STATIC_TARGET)
ASAN_SELF_LIBRARY := -Wl,--whole-archive $(ASAN_ARCHIVE) -Wl,--no-whole-archive $(DEP_LIBS)
ASAN_CFLAGS := $(CFLAGS) $(ASAN_UBSAN_FLAGS) -DGLAYINLINE_BUILD
ASAN_CXXFLAGS := $(CXXFLAGS) $(ASAN_UBSAN_FLAGS)
ASAN_LDFLAGS := $(LDFLAGS) $(ASAN_UBSAN_FLAGS)
ifeq ($(UNAME_S), Linux)
	ASAN_CFLAGS += -fPIC
endif

$(ASAN_OBJ_DIR)/%.o: src/%.c $(ASAN_FLAGS_STAMP) | $(LIBVER_GEN)
	@mkdir -p $(@D)
	$(CC) $(ASAN_CFLAGS) $(INCLUDE) -c $< -MMD -MP -MF $(@:.o=.d) -o $@

$(ASAN_ARCHIVE): $(ASAN_LIBOBJECTS)
	@mkdir -p $(@D)
	@rm -f $@
	ar rcs $@ $^

$(ASAN_OBJ_DIR)/tests/%.o: tests/%.cpp $(ASAN_FLAGS_STAMP) | $(LIBVER_GEN)
	@mkdir -p $(@D)
	$(CXX) $(ASAN_CXXFLAGS) $(INCLUDE) -Itests -DGLAYINLINE_TEST_DATA=\"$(TEST_DATA)\" -c $< -MMD -MP -MF $(@:.o=.d) -o $@

$(ASAN_OBJ_DIR)/tests/%.o: tests/unit/%.cpp $(ASAN_FLAGS_STAMP) | $(LIBVER_GEN)
	@mkdir -p $(@D)
	$(CXX) $(ASAN_CXXFLAGS) $(INCLUDE) -Itests -DGLAYINLINE_TEST_DATA=\"$(TEST_DATA)\" -c $< -MMD -MP -MF $(@:.o=.d) -o $@

define asan-test-executable-rule
ASAN_TEST_OBJ_$1 := $(ASAN_OBJ_DIR)/tests/$(basename $(notdir $1)).o

$(ASAN_APP_DIR)/$2$(EXE_EXTENSION): $$(ASAN_TEST_OBJ_$1) $(ASAN_ARCHIVE)
	@mkdir -p $$(@D)
	$(CXX) $(ASAN_CXXFLAGS) -o $$@ $$(ASAN_TEST_OBJ_$1) $(ASAN_LDFLAGS) $(ASAN_SELF_LIBRARY) $(DEP_LIBS) $(TESTFLAGS)
endef

$(foreach pair,$(TEST_PAIRS),\
	$(eval $(call asan-test-executable-rule,$(word 1,$(subst |, ,$(pair))),$(word 2,$(subst |, ,$(pair))))))

ASAN_TEST_EXECUTABLES := $(addprefix $(ASAN_APP_DIR)/,$(addsuffix $(EXE_EXTENSION),$(TEST_NAMES)))
ASAN_RUNTIME := $(shell $(CC) -print-file-name=libasan.so 2>/dev/null)

test-asan: $(ASAN_TEST_EXECUTABLES) ## Build with ASan+UBSan and run the tests
	@for test_exe in $(ASAN_TEST_EXECUTABLES); do \
		printf '\n### ASan+UBSan %s ###\n\n' "$$(basename $$test_exe)"; \
		LD_PRELOAD="$(ASAN_RUNTIME)$${LD_PRELOAD:+:$$LD_PRELOAD}" \
		LD_LIBRARY_PATH="$(ASAN_APP_DIR):$(LIB_INSTALL_PATH)/$(SUITE)$(if $(DEP_LIB_DIRS),:$(DEP_LIB_DIRS))" \
			$$test_exe --gtest_brief=1 || exit 1; \
	done
	@printf '\nASan+UBSan suite clean.\n'

# The ASan tree is built with its own flags (-O1 and the instrumentation), and
# with -Werror a warning that only those flags raise fails test-asan while
# `make test` passes; that goes unseen until someone runs test-asan, because
# nothing else builds the tree. So `make test` builds every ASan+UBSan test
# program, library objects and test objects and the link, without running
# them: running is test-asan's job. Linux only, where the sanitizer is part of
# the toolchain.
check-sanitizer-build: ## Fail if the ASan+UBSan test programs stop building
ifeq ($(OS_NAME), Linux)
check-sanitizer-build: $(ASAN_TEST_EXECUTABLES)
	@printf 'The ASan+UBSan test programs build.\n'
else
	@printf 'check-sanitizer-build: skipped (Linux only)\n'
endif

####################################################################
# Install
####################################################################

LDCONF_INSTALL_PATH ?= /etc/ld.so.conf.d
PC_REQUIRES := $(DEP_PCS)
PKGCONFIG_INSTALL_PATH ?= $(PC_INSTALL_PATH)

# The license texts and third-party notices, installed with the library.
INSTALL_DOCS := COPYING COPYING.LESSER NOTICE
DOC_INSTALL_PATH ?= $(patsubst %/include,%/share,$(INCLUDE_INSTALL_PATH))/doc/$(SUITE)/$(PROJECT)$(BRANCH)

check-install-docs: ## Fail if install would leave a license or notice file behind
	@missing="$(filter-out $(INSTALL_DOCS),$(wildcard COPYING* NOTICE* THIRD_PARTY*))"; \
	if [ -n "$$missing" ]; then echo "check-install-docs: not in INSTALL_DOCS: $$missing"; exit 1; fi
	@$(MAKE) --no-print-directory -n -o all install | grep -F 'cp $(INSTALL_DOCS) $(DOC_INSTALL_PATH)/' >/dev/null || \
		{ echo "check-install-docs: install does not copy $(INSTALL_DOCS)"; exit 1; }

test: check-install-docs
.PHONY: check-install-docs

install: all $(if $(filter Linux,$(OS_NAME)),$(WORK_ARCHIVE)) ## Install the library
	@mkdir -p $(LIB_INSTALL_PATH)/$(SUITE)
ifeq ($(OS_NAME), Linux)
	@cp $(APP_DIR)/$(TARGET) $(LIB_INSTALL_PATH)/$(SUITE)/
	@ln -f -s $(TARGET) $(LIB_INSTALL_PATH)/$(SUITE)/$(SO_NAME)
	@ln -f -s $(SO_NAME) $(LIB_INSTALL_PATH)/$(SUITE)/$(BASE_NAME)
	@cp $(WORK_ARCHIVE) $(LIB_INSTALL_PATH)/$(SUITE)/
	@if [ -n "$(LDCONF_INSTALL_PATH)" ]; then mkdir -p $(LDCONF_INSTALL_PATH); fi
	@if [ -n "$(LDCONF_INSTALL_PATH)" ]; then echo "$(LIB_INSTALL_PATH)/$(SUITE)" > $(LDCONF_INSTALL_PATH)/$(SUITE)-$(PROJECT)$(BRANCH).conf; fi
endif
ifeq ($(OS_NAME), Windows)
	@mkdir -p $(BIN_INSTALL_PATH) $(LIB_INSTALL_PATH)/$(SUITE)
	@cp $(APP_DIR)/$(TARGET).a $(LIB_INSTALL_PATH)/$(SUITE)/
	@cp $(APP_DIR)/$(TARGET) $(BIN_INSTALL_PATH)/
endif
	@rm -rf $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH)
	@mkdir -p $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH)
	@if [ -d include/ghoti.io ]; then \
		cp -r include/ghoti.io $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH)/ ; \
	fi
	@if [ -d $(GEN_DIR)/ghoti.io ]; then \
		cp -r $(GEN_DIR)/ghoti.io $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH)/ ; \
	fi
	@mkdir -p $(PKGCONFIG_INSTALL_PATH)
	@cat pkgconfig/$(SUITE)-$(PROJECT).pc | sed 's/(SUITE)/$(SUITE)/g; s/(PROJECT)/$(PROJECT)/g; s/(BRANCH)/$(BRANCH)/g; s/(VERSION)/$(VERSION)/g; s|(PC_LIB_DIR)|$(PC_LIB_DIR)|g; s|(PC_INCLUDE_DIR)|$(PC_INCLUDE_DIR)|g; s|(REQUIRES)|$(PC_REQUIRES)|g; s|(WORK_LIBRARY)|$(if $(filter Linux,$(OS_NAME)),$(PC_LIB_DIR)/$(WORK_TARGET))|g' > $(PKGCONFIG_INSTALL_PATH)/$(SUITE)-$(PROJECT)$(BRANCH).pc
	@mkdir -p $(DOC_INSTALL_PATH)
	@cp $(INSTALL_DOCS) $(DOC_INSTALL_PATH)/
ifeq ($(OS_NAME), Linux)
	@if [ -n "$(LDCONF_INSTALL_PATH)" ]; then ldconfig >> /dev/null 2>&1; fi
endif
	@echo "Ghoti.io $(PROJECT)$(BRANCH) installed"

uninstall: ## Delete the installed files
	@rm -rf $(DOC_INSTALL_PATH)
ifeq ($(OS_NAME), Linux)
	@rm -f $(LIB_INSTALL_PATH)/$(SUITE)/$(BASE_NAME)* $(LIB_INSTALL_PATH)/$(SUITE)/$(WORK_TARGET)
	@rm -f $(LDCONF_INSTALL_PATH)/$(SUITE)-$(PROJECT)$(BRANCH).conf
endif
ifeq ($(OS_NAME), Windows)
	@rm -f $(LIB_INSTALL_PATH)/$(SUITE)/$(TARGET).a
	@rm -f $(BIN_INSTALL_PATH)/$(TARGET)
endif
	@rm -rf $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH)
	@rm -f $(PKGCONFIG_INSTALL_PATH)/$(SUITE)-$(PROJECT)$(BRANCH).pc
ifeq ($(OS_NAME), Linux)
	@if [ -n "$(LDCONF_INSTALL_PATH)" ]; then ldconfig >> /dev/null 2>&1; fi
endif
	@echo "Ghoti.io $(PROJECT)$(BRANCH) has been uninstalled"

debug: ## Build in DEBUG mode
	make all BUILD=debug

install-debug: ## Install the DEBUG library
	make install BUILD=debug

uninstall-debug: ## Uninstall the DEBUG library
	make uninstall BUILD=debug

test-debug: ## Run the tests in DEBUG mode
	make test BUILD=debug

test-valgrind-debug: ## Valgrind in DEBUG mode
	make test-valgrind BUILD=debug

watch-debug: ## Watch and rebuild in DEBUG mode
	make watch BUILD=debug

test-watch-debug: ## Watch and test in DEBUG mode
	make test-watch BUILD=debug

docs: ## Generate documentation under docs/
	doxygen

docs-pdf: docs ## Generate the PDF manual
	cd ./docs/latex/ && make
	mv -f ./docs/latex/refman.pdf ./docs/$(SUITE)-$(PROJECT)$(BRANCH)-docs.pdf

cloc: ## Count the lines of code used in the project
	cloc src include tests Makefile

coverage: ## Build instrumented, run the tests, and report line coverage
	@rm -rf $(COV_BUILD_DIR)/objects/*.gcda \
		$(COV_BUILD_DIR)/objects/*/*.gcda 2> /dev/null || true
	@status=0; \
	$(MAKE) --no-print-directory test TEST_GATES= \
		BUILD_DIR=$(COV_BUILD_DIR) \
		EXTRA_CFLAGS="--coverage -O0 -fprofile-update=atomic" \
		EXTRA_LDFLAGS="--coverage" > /dev/null || status=$$?; \
	if [ $$status -eq 0 ]; then \
		tools/coverage.sh $(COV_BUILD_DIR)/objects || status=$$?; \
	else \
		printf 'coverage: the instrumented test run failed; no report\n' >&2; \
	fi; \
	exit $$status

clean: ## Remove the build directories
	-@rm -rf ./build

help: ## Display this help
	@grep -E '^[ a-zA-Z_-]+:.*?## .*$$' Makefile | sort | sed 's/\([^:]*\):.*## \(.*\)/\1:\2/' | awk -F: '{printf "%-22s %s\n", $$1, $$2}'

####################################################################
# Flag stamps. At the end so they are not the default goal, and so the
# directories they name have already been assigned.
####################################################################

####################################################################
# Oracles
####################################################################
#
# The references run in pinned containers (tools/oracle/containers/IMAGES),
# never on the host by default, and `make test` needs none of them: these
# targets are separate because a contributor without a container engine must
# still be able to run the suite and see that they did not run the
# differentials. GHOTI_ORACLE_REQUIRED=1 turns an unreachable reference from a
# loud SKIPPED into a failure, which is what a CI with the images wants.
#
# Chromium and Firefox are built here (`make oracle-build`); fontTools,
# HarfBuzz and Pango are the font library's images and ICU the unicode
# library's, built in those libraries.

ORACLE := tools/oracle
ORACLE_RUN := python3 $(ORACLE)/oracle_run.py

oracle-build: ## Build this library's oracle images (Chromium and Firefox) from their pinned Containerfiles
	@printf "\n### Building the Chromium oracle image ###\n"
	podman build -t ghoti-layout-inline-oracle-chrome:154.0.8037.92 \
		-f $(ORACLE)/containers/chrome/Containerfile \
		$(ORACLE)/containers/chrome
	@printf "\n### Building the Firefox ESR oracle image ###\n"
	podman build -t ghoti-layout-inline-oracle-firefox:153.4.0 \
		-f $(ORACLE)/containers/firefox/Containerfile \
		$(ORACLE)/containers/firefox

oracle-build-firefox: ## Build only the Firefox ESR oracle image (the Chromium build is the long one)
	podman build -t ghoti-layout-inline-oracle-firefox:153.4.0 \
		-f $(ORACLE)/containers/firefox/Containerfile \
		$(ORACLE)/containers/firefox

oracle-version: ## Print which references would answer, and fail if one would not
	@GHOTI_ORACLE_REQUIRED=1 $(ORACLE_RUN) fonttools,harfbuzz,icu,pango,chrome,firefox -- true \
		&& printf "every reference is reachable and matches its pin\n"

oracle-corpus: ## Copy the fontTools image's fonts to build/oracle/corpus for both sides
	@python3 $(ORACLE)/corpus.py sfnt

oracle-corpus-clean: ## Remove the materialised corpus (it is cache, not content)
	@rm -rf build/oracle/corpus
	@printf "removed build/oracle/corpus\n"

check-oracle-layout: ## Lay out paragraphs in every corpus font and hold them to ICU, HarfBuzz and fontTools
check-oracle-layout: $(EXAMPLES)
	@$(ORACLE_RUN) icu,harfbuzz,fonttools -- python3 $(ORACLE)/layout_diff.py --all --quiet \
		--snapshot-check tests/data/golden/layout-snapshot.jsonl.gz

check-oracle-css: ## Compare CSS text and transform geometry with Chromium and Firefox
check-oracle-css: $(EXAMPLES)
	@GHOTI_LAYOUT_SNAPSHOT_MODE=$${GHOTI_LAYOUT_SNAPSHOT_MODE:-check} $(ORACLE_RUN) chrome,firefox -- python3 $(ORACLE)/css_layout_diff.py

check-oracle-css-l1: $(EXAMPLES) ## Compare mixed-size, mixed-alignment character rectangles with Chromium
	@$(ORACLE_RUN) chrome -- python3 $(ORACLE)/css_layout_diff.py mixed-size-length

check-oracle-pango: ## Lay out paragraphs, vertical ones included, and hold the Pango options to Pango
check-oracle-pango: $(EXAMPLES)
	@GHOTI_LAYOUT_SNAPSHOT_MODE=check $(ORACLE_RUN) pango -- python3 $(ORACLE)/pango_layout_diff.py

check-oracle-orientation: ## Set every BMP character as Pango does in vertical text (GLAYINLINE_ORIENT_MIXED_PANGO)
check-oracle-orientation: $(EXAMPLES)
	@GHOTI_LAYOUT_SNAPSHOT_MODE=check $(ORACLE_RUN) fonttools,pango -- python3 $(ORACLE)/orientation_survey.py --pango

# Each builds its mutants in a copy of the tree (tools/oracle/mutants.py), so that they run beside any other target.
check-layout-l1-mutations: $(APP_DIR)/testLayout$(EXE_EXTENSION)
	@PREFIX="$(PREFIX)" BUILD="$(BUILD)" python3 $(ORACLE)/layout_l1_mutation_check.py

check-layout-l1: check-layout-unit-snapshot check-layout-l1-mutations check-oracle-css-l1 check-oracle-css check-oracle-pango check-oracle-orientation

check-layout-l2-mutations: $(APP_DIR)/testLayout$(EXE_EXTENSION)
	@PREFIX="$(PREFIX)" BUILD="$(BUILD)" python3 $(ORACLE)/layout_l2_mutation_check.py

check-oracle-layout-l2: $(EXAMPLES)
	@GHOTI_LAYOUT_L2_ORACLES="$${GHOTI_LAYOUT_L2_ORACLES:-chrome,pango,firefox}" \
	  $(ORACLE_RUN) "$${GHOTI_LAYOUT_L2_ORACLES:-chrome,pango,firefox}" -- \
	  python3 $(ORACLE)/layout_l2_oracle.py

check-oracle-layout-l4: $(APP_DIR)/examples/layout-inline-annotation$(EXE_EXTENSION)
	@$(ORACLE_RUN) chrome,firefox -- python3 $(ORACLE)/layout_l4_oracle.py

# The unit cases cover all five writing modes; the focused live object geometry is compared
# with Chromium and Pango, then the established paragraph regressions and mutations run.
check-layout-l2: check-layout-unit-snapshot check-layout-l2-mutations check-oracle-layout-l2 check-oracle-css check-oracle-pango check-oracle-orientation

check-layout-l3-mutations: $(APP_DIR)/testLayout$(EXE_EXTENSION)
	@PREFIX="$(PREFIX)" BUILD="$(BUILD)" python3 $(ORACLE)/layout_l3_mutation_check.py

check-oracle-flow: $(EXAMPLES) ## Compare float-constrained line rectangles with Chromium
	@$(ORACLE_RUN) chrome -- python3 $(ORACLE)/css_layout_diff.py flow

check-layout-l3: check-layout-unit-snapshot check-layout-l3-mutations check-oracle-flow check-oracle-css check-oracle-pango check-oracle-orientation

check-oracle-layout-l3b: $(APP_DIR)/examples/layout-inline-columns$(EXE_EXTENSION)
	@$(ORACLE_RUN) chrome -- python3 $(ORACLE)/layout_l3b_oracle.py

check-layout-l3b-mutations: $(APP_DIR)/testLayout$(EXE_EXTENSION)
	@PREFIX="$(PREFIX)" BUILD="$(BUILD)" python3 $(ORACLE)/layout_l3b_mutation_check.py

check-layout-l3b: check-layout-unit-snapshot check-layout-l3b-mutations check-oracle-layout-l3b $(APP_DIR)/testLayout$(EXE_EXTENSION)
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" $(APP_DIR)/testLayout$(EXE_EXTENSION) --gtest_filter='LayoutColumns.*' --gtest_brief=1

check-first-letter-mutations: $(APP_DIR)/testFirst_letter$(EXE_EXTENSION)
	@PREFIX="$(PREFIX)" BUILD="$(BUILD)" python3 $(ORACLE)/first_letter_mutation_check.py

check-layout-l4-mutations: $(APP_DIR)/testLayout_vertical$(EXE_EXTENSION) $(APP_DIR)/testLayout$(EXE_EXTENSION)
	@PREFIX="$(PREFIX)" BUILD="$(BUILD)" python3 $(ORACLE)/layout_l4_mutation_check.py

check-layout-l4: check-layout-unit-snapshot check-layout-l4-mutations check-oracle-layout-l4 $(APP_DIR)/testLayout_vertical$(EXE_EXTENSION)

check-layout: ## Every layout feature gate: unit snapshot, mutation checks and the browser and Pango comparisons
check-layout: check-layout-l1 check-layout-l2 check-layout-l3 check-layout-l3b check-layout-l4 check-first-letter-mutations

# Not in check-oracle: its oracle is a set of screenshots of an unmerged Chromium patch, fetched
# over the network by `tools/oracle/kashida_compare.py --fetch` (pinned by the hash of the font
# they were made with), and read with the host's numpy and Pillow, not from a pinned image.
check-oracle-kashida: ## Hold kashida justification to the screenshots of the Chromium patch (after --fetch)
check-oracle-kashida: $(EXAMPLES)
	@GHOTI_LAYOUT_SNAPSHOT_MODE=check \
		GHOTI_LAYOUT_DRIVER=$(APP_DIR)/examples/layout-inline$(EXE_EXTENSION) \
		python3 $(ORACLE)/kashida_compare.py

check-oracle: ## Run every oracle differential there is
check-oracle: check-oracle-layout check-oracle-css check-oracle-css-l1 check-oracle-flow check-oracle-layout-l2 check-oracle-layout-l3b check-oracle-layout-l4 check-oracle-pango check-oracle-orientation

####################################################################
# Fuzzing (libFuzzer)
####################################################################
#
# The library is rebuilt with -fsanitize=fuzzer-no-link rather than linking the
# ordinary shared library: libFuzzer steers its mutations by the coverage it
# observes, and a harness linked against an uninstrumented library sees none of
# the layout's branches. -fstrict-aliasing is named because this line does not
# read CFLAGS, so the fuzz tree's aliasing assumption would otherwise be the
# fuzzing compiler's default; -w because the fuzz tree is not a warning gate.
FUZZ_CC ?= clang
FUZZ_CXX ?= clang++
FUZZ_CC_OK := $(shell which $(FUZZ_CC) 2>/dev/null)
FUZZ_SAN := -fsanitize=address,$(UBSAN_CHECKS) -fno-omit-frame-pointer -g -O1 -fstrict-aliasing -ffp-contract=off $(ARCH_FP_FLAGS)
FUZZ_LIB_FLAGS := $(FUZZ_SAN) -fsanitize=fuzzer-no-link
FUZZ_BIN_FLAGS := $(FUZZ_SAN) -fsanitize=fuzzer
FUZZ_DIR := $(BUILD_DIR)/fuzz
FUZZ_OBJ_DIR := $(FUZZ_DIR)/objects
FUZZ_FLAGS_STAMP := $(FUZZ_OBJ_DIR)/.flags
FUZZ_APP_DIR := $(FUZZ_DIR)/apps
FUZZ_OBJECTS := $(patsubst src/%.c,$(FUZZ_OBJ_DIR)/%.o,$(SOURCES))
FUZZ_CORPUS := tests/fuzz/corpus

# A smoke-test length by default; for a real campaign: make fuzz FUZZ_TIME=3600
FUZZ_TIME ?= 60

$(FUZZ_OBJ_DIR)/%.o: src/%.c $(FUZZ_FLAGS_STAMP) | $(LIBVER_GEN)
	@mkdir -p $(@D)
	@$(FUZZ_CC) $(FUZZ_LIB_FLAGS) -std=c17 -w $(INCLUDE) -c $< -o $@ \
		-MMD -MP -MF $(@:.o=.d)

# Without these a header change rebuilt only the objects whose own .c changed,
# and a harness linked two layouts of one struct.
FUZZ_DEPFILES := $(FUZZ_OBJECTS:.o=.d)
-include $(FUZZ_DEPFILES)

# $1 = harness basename (fuzz_obj), $2 = target suffix (obj)
define fuzz-rule
fuzz-$2: ## Build the $2 fuzz harness (requires clang)
fuzz-$2: $$(FUZZ_APP_DIR)/$1

$$(FUZZ_APP_DIR)/$1: tests/fuzz/$1.cpp $$(FUZZ_OBJECTS) $$(FUZZ_FLAGS_STAMP)
	@if [ -z "$$(FUZZ_CC_OK)" ]; then \
		echo "fuzzing requires $$(FUZZ_CXX); install clang or set FUZZ_CC/FUZZ_CXX"; \
		exit 1; \
	fi
	@mkdir -p $$(@D) $$(FUZZ_CORPUS)/$2
	@printf "\n### Building fuzz harness: $1 ###\n"
	$$(FUZZ_CXX) $$(FUZZ_BIN_FLAGS) -std=c++20 -w $$(INCLUDE) \
		-o $$@ $$< $$(FUZZ_OBJECTS) $(DEP_LIBS)

fuzz-run-$2: ## Run the $2 fuzzer for $$(FUZZ_TIME) seconds
fuzz-run-$2: $$(FUZZ_APP_DIR)/$1
	@mkdir -p $$(FUZZ_CORPUS)/$2
	@printf "\n### Fuzzing $2 for $$(FUZZ_TIME)s ###\n"
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" $$(FUZZ_APP_DIR)/$1 $$(FUZZ_CORPUS)/$2 \
		-max_total_time=$$(FUZZ_TIME) -print_final_stats=1
endef

# fuzz_layout takes two option bytes, a room and a text, and asks the layout every question it answers.
$(eval $(call fuzz-rule,fuzz_layout,layout))

FUZZERS := layout

fuzz: ## Build and run every fuzzer for $(FUZZ_TIME) seconds each
fuzz: $(addprefix fuzz-run-,$(FUZZERS))

fuzz-clean: ## Remove the fuzz build (keeps the corpus)
	-@rm -rf $(FUZZ_DIR)

# Every harness's committed seeds, replayed in an ordinary build with the build's own compiler: a seed a
# campaign kept is a test, not a campaign to repeat, and needs no clang. tests/fuzz/replay_main.cpp feeds each
# file once. A harness whose corpus directory holds no committed seed fails the gate unless it is named in
# FUZZ_REPLAY_UNSEEDED, so a lost corpus cannot pass as an empty one. The gate is seen to fail first: the
# replay built with GLAYINLINE_REPLAY_PLANT aborts after its first input.
FUZZ_REPLAY_DIR := $(APP_DIR)/fuzz-replay
FUZZ_REPLAY_HARNESSES := $(sort $(patsubst tests/fuzz/%.cpp,%,$(wildcard tests/fuzz/fuzz_*.cpp)))
FUZZ_REPLAY_UNSEEDED :=

$(FUZZ_REPLAY_DIR)/%$(EXE_EXTENSION): tests/fuzz/%.cpp tests/fuzz/replay_main.cpp $(APP_DIR)/$(STATIC_TARGET) \
		$(FLAGS_STAMP) | $(APP_DIR)/$(TARGET)
	@mkdir -p $(@D)
	@$(CXX) -std=c++20 -O1 -g -w -ffp-contract=off $(ARCH_FP_FLAGS) -DGLAYINLINE_STATIC $(INCLUDE) -o $@ $< tests/fuzz/replay_main.cpp $(LDFLAGS) $(SELF_LIBRARY) -lm

$(FUZZ_REPLAY_DIR)/planted$(EXE_EXTENSION): tests/fuzz/fuzz_layout.cpp tests/fuzz/replay_main.cpp \
		$(APP_DIR)/$(STATIC_TARGET) $(FLAGS_STAMP) | $(APP_DIR)/$(TARGET)
	@mkdir -p $(@D)
	@$(CXX) -std=c++20 -O1 -g -w -ffp-contract=off $(ARCH_FP_FLAGS) -DGLAYINLINE_STATIC -DGLAYINLINE_REPLAY_PLANT $(INCLUDE) -o $@ $< tests/fuzz/replay_main.cpp $(LDFLAGS) $(SELF_LIBRARY) -lm

fuzz-replay: $(addprefix $(FUZZ_REPLAY_DIR)/,$(addsuffix $(EXE_EXTENSION),$(FUZZ_REPLAY_HARNESSES) planted)) ## Replay every harness's committed seeds
	@seeds=$$(ls tests/fuzz/corpus/layout/*.seed); \
	if LD_LIBRARY_PATH="$(TEST_LD_PATH)" $(FUZZ_REPLAY_DIR)/planted$(EXE_EXTENSION) $$seeds > $(BUILD_DIR)/fuzz-replay.log 2>&1; then \
		printf 'fuzz-replay: FAIL: the planted replay exited 0; this gate cannot see a crash\n' >&2; exit 1; fi
	@status=0; total=0; for h in $(FUZZ_REPLAY_HARNESSES); do \
		name=$${h#fuzz_}; seeds=$$(ls tests/fuzz/corpus/$$name/*.seed 2>/dev/null); \
		if [ -z "$$seeds" ]; then \
			case " $(FUZZ_REPLAY_UNSEEDED) " in *" $$name "*) printf 'fuzz-replay: %s has no committed seeds (FUZZ_REPLAY_UNSEEDED)\n' "$$name"; continue;; esac; \
			printf 'fuzz-replay: FAIL: %s has no committed seeds\n' "$$name" >&2; status=1; continue; fi; \
		n=$$(echo "$$seeds" | wc -l); total=$$((total + n)); \
		if ! LD_LIBRARY_PATH="$(TEST_LD_PATH)" $(FUZZ_REPLAY_DIR)/$$h$(EXE_EXTENSION) $$seeds > $(BUILD_DIR)/fuzz-replay.log 2>&1; then \
			printf 'fuzz-replay: FAIL: %s crashed on %s\n' "$$name" "$$(grep '^replay: ' $(BUILD_DIR)/fuzz-replay.log | tail -1 | cut -c9-)" >&2; \
			tail -20 $(BUILD_DIR)/fuzz-replay.log >&2; status=1; fi; \
	done; \
	[ $$status -eq 0 ] && printf 'fuzz-replay: %d committed seeds replayed without a crash; the planted replay was seen to fail\n' $$total; \
	exit $$status

check-hyphen: $(APP_DIR)/examples/layout-inline-hyphenate$(EXE_EXTENSION) ## Compare the pattern hyphenator with TeX over a word list
	tools/hyphen/fetch.sh
	tools/hyphen/check_en_us.py $(APP_DIR)/examples/layout-inline-hyphenate$(EXE_EXTENSION)

check-seeds: ## Fail if a fuzz seed is named so that .gitignore swallows it
# tests/fuzz/corpus/.gitignore excludes everything and re-admits `*.seed`, so that
# libFuzzer's own findings, which it writes into the same directories, are not
# committed while the seeds are. A seed named any other way is ignored silently:
# it works for whoever wrote it and does not exist for anybody else. The floor is
# the 18 seeds the layout corpus came with from font.
	@bad=$$(find tests/fuzz/corpus -type f -name 'seed*' 2>/dev/null); \
	if [ -n "$$bad" ]; then \
		printf "check-seeds: these are seeds named so that .gitignore hides them;\n"; \
		printf "  the committed spelling is <name>.seed:\n"; \
		printf "    %s\n" $$bad; \
		exit 1; \
	fi; \
	if ! git rev-parse --is-inside-work-tree >/dev/null 2>&1; then \
		printf "check-seeds: skipped tracked-count check (no Git work tree)\n"; \
		exit 0; \
	fi; \
	tracked=$$(git ls-files 'tests/fuzz/corpus/*.seed' | wc -l); \
	if [ "$$tracked" -lt 18 ]; then \
		printf "check-seeds: only %s seed(s) are tracked, fewer than the 18 the corpus\n" "$$tracked"; \
		printf "  has had - the corpus has lost its seeds.\n"; \
		exit 1; \
	fi; \
	printf "check-seeds: %s committed seed(s), none named out of reach\n" "$$tracked"

.PHONY: force-flags

$(FLAGS_STAMP): force-flags
	@mkdir -p $(@D)
	@printf '%s\n' '$(CC) $(CXX) $(LIB_CFLAGS) $(CFLAGS) $(CXXFLAGS) $(LDFLAGS) $(INCLUDE) $(SELF_LIBRARY) $(DEP_LIBS) $(AS_NEEDED) $(TESTFLAGS) $(TEST_LDFLAGS) $(OS_SPECIFIC_LIBRARY_NAME_FLAG) $(TEST_DATA) $(ARCH_FP_FLAGS)' > $@.new
	@cmp -s $@.new $@ 2>/dev/null && rm -f $@.new || mv -f $@.new $@

$(ASAN_FLAGS_STAMP): force-flags
	@mkdir -p $(@D)
	@printf '%s\n' '$(CC) $(CXX) $(ASAN_CFLAGS) $(ASAN_CXXFLAGS) $(ASAN_LDFLAGS) $(INCLUDE) $(ASAN_SELF_LIBRARY) $(DEP_LIBS) $(TESTFLAGS) $(TEST_DATA)' > $@.new
	@cmp -s $@.new $@ 2>/dev/null && rm -f $@.new || mv -f $@.new $@

$(FUZZ_FLAGS_STAMP): force-flags
	@mkdir -p $(@D)
	@printf '%s\n' '$(FUZZ_CC) $(FUZZ_CXX) $(FUZZ_SAN) $(FUZZ_LIB_FLAGS) $(FUZZ_BIN_FLAGS) $(INCLUDE) $(DEP_LIBS)' > $@.new
	@cmp -s $@.new $@ 2>/dev/null && rm -f $@.new || mv -f $@.new $@
