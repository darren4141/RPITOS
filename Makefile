###############################################################################
# Makefile — rpitos
# Bare-metal RTOS for Raspberry Pi CM4 (BCM2711, Cortex-A72, AArch32 or AArch64)
#
# Usage:
#   make                        — build all samples listed in samples.json
#   make SAMPLE=rtos/full_demo  — build one specific sample
#   make SAMPLE=boot/bootloader — build the bootloader
#   make ARCH=arm64             — same, 64-bit, into build/arm64/
#   make test                   — run the tests that need no board, on this PC
#   make clean                  — remove entire build/ tree
#   make SAMPLE=rtos/full_demo qemu — run a sample in QEMU
###############################################################################

# CPU architecture: a folder under source/arch/ holding its startup code,
# arch.h, and arch.mk (toolchain and flags).
ARCH     ?= arm32
ARCH_DIR := source/arch/$(ARCH)
$(if $(wildcard $(ARCH_DIR)/arch.mk),,$(error Unknown ARCH '$(ARCH)'))
include $(ARCH_DIR)/arch.mk

CFLAGS_BASE := $(ARCH_CFLAGS) -DARCH_BITS=$(ARCH_BITS) -ffreestanding -nostdlib -O2 -Wall -g -pipe -I$(ARCH_DIR) \
               $(patsubst %,-I%,$(wildcard source/drivers/*)) \
               $(patsubst %,-I%,$(wildcard source/kernel/*)) \
               $(patsubst %,-I%,$(wildcard source/boot/*)) \
               $(patsubst %,-I%,$(wildcard source/libraries/*)) \
               -Isource/telemetry

ifdef SAMPLE
# ─────────────────────────────────────────────────────────────────────────────
# Single-sample build:  make SAMPLE=<category>/<name>
# ─────────────────────────────────────────────────────────────────────────────

SAMPLE_NAME     := $(word 2,$(subst /, ,$(SAMPLE)))
SAMPLE_DIR      := source/samples/$(SAMPLE)
SAMPLE_OUT      := $(BUILD_DIR)/$(SAMPLE)
SAMPLE_OBJ      := $(SAMPLE_OUT)/o
# Boot images from both architectures end up side by side on the boot partition,
# so their file names say which they are (bootloader64.img).
SAMPLE_BIN      := $(SAMPLE_NAME)$(if $(filter boot/%,$(SAMPLE)),$(ARCH_BITS))
$(if $(filter-out $(ARCH_EXCLUDED_SAMPLES),$(filter $(ARCH_SAMPLES),$(SAMPLE))),,$(error $(SAMPLE) is not available for ARCH=$(ARCH)))

# Per-sample declarations — expected variables:
#   SAMPLE_COMPONENTS      — components main.c uses directly, from drivers/kernel/boot/libraries;
#                            deps.mk pulls in whatever those need
#   SAMPLE_TELEMETRY       — set to 1 to link source/telemetry/telemetry_frame.c + telemetry.c (RTOS app builds; gate the code itself with -DRTOS_TELEMETRY in SAMPLE_EXTRA_CFLAGS)
#   SAMPLE_TELEMETRY_BOOT  — set to 1 to link source/telemetry/telemetry_frame.c + telemetry_boot.c instead (bootstrap/bootloader — no RTOS, unlocked senders; mutually exclusive with SAMPLE_TELEMETRY)
#   SAMPLE_EXTRA_CFLAGS    — additional flags (optional, defaults to empty)
#   SAMPLE_BUILD_ID        — set to 1 to give main.c a BUILD_ID string (optional, see Makefile.md)
#   SAMPLE_STARTUP         — startup file to use from the arch folder (optional, see STARTUP_SRC below)
SAMPLE_EXTRA_CFLAGS :=
SAMPLE_STARTUP      :=
SAMPLE_BUILD_ID     :=
SAMPLE_TELEMETRY    :=
SAMPLE_TELEMETRY_BOOT :=
include $(SAMPLE_DIR)/config.mk
include deps.mk

# Telemetry senders live outside the component tree, so name their needs here.
ifneq ($(SAMPLE_TELEMETRY)$(SAMPLE_TELEMETRY_BOOT),)
SAMPLE_COMPONENTS += crc uart
endif

# Expand SAMPLE_COMPONENTS to everything it depends on. Checking COMPONENTS
# before recursing is what lets circular dependencies terminate.
COMPONENTS :=
add_component = $(if $(filter $1,$(COMPONENTS)),,$(eval COMPONENTS += $1)$(foreach d,$(DEPS_$1),$(call add_component,$d)))
_ := $(foreach c,$(SAMPLE_COMPONENTS),$(call add_component,$c))

# Names are unique across source/*/, so the path can be looked up. A component
# can instead have one version per architecture, in the arch folders.
component_src = $(or $(wildcard $(ARCH_DIR)/$1.c),$(wildcard source/*/$1/$1.c))
$(foreach c,$(COMPONENTS),$(if $(call component_src,$c),,$(error $(SAMPLE): unknown component '$c')))

# -MMD -MP: per-object header dependency tracking, so header-only changes
# trigger rebuilds too — see Makefile.md.
CFLAGS  := $(CFLAGS_BASE) $(SAMPLE_EXTRA_CFLAGS) -I$(SAMPLE_DIR) -MMD -MP
LIBGCC  := $(shell $(ARMGNU)-gcc $(CFLAGS_BASE) -print-libgcc-file-name)

# <sample>.ld if the arch folder has one, else its shared app.ld.
LINKER  := $(or $(wildcard $(ARCH_DIR)/$(SAMPLE_NAME).ld),$(ARCH_DIR)/app.ld)

# <sample>_startup.s if the arch folder has one, else its shared startup.s.
# SAMPLE_STARTUP in config.mk names another file from that folder.
STARTUP_SRC := $(or $(addprefix $(ARCH_DIR)/,$(SAMPLE_STARTUP)),$(wildcard $(ARCH_DIR)/$(SAMPLE_NAME)_startup.s),$(ARCH_DIR)/startup.s)

SAMPLE_OBJECTS := \
  $(SAMPLE_OBJ)/startup.o \
  $(SAMPLE_OBJ)/main.o \
  $(patsubst %,$(SAMPLE_OBJ)/%.o,$(COMPONENTS))

ifeq ($(SAMPLE_TELEMETRY),1)
SAMPLE_OBJECTS += $(SAMPLE_OBJ)/telemetry_frame.o $(SAMPLE_OBJ)/telemetry.o
endif

ifeq ($(SAMPLE_TELEMETRY_BOOT),1)
SAMPLE_OBJECTS += $(SAMPLE_OBJ)/telemetry_frame.o $(SAMPLE_OBJ)/telemetry_boot.o
endif

# ── Targets ──────────────────────────────────────────────────────────────────
.PHONY: all qemu
all: $(SAMPLE_OUT)/$(SAMPLE_BIN).elf \
     $(SAMPLE_OUT)/$(SAMPLE_BIN).img \
     $(SAMPLE_OUT)/$(SAMPLE_BIN).hex \
     $(SAMPLE_OUT)/$(SAMPLE_BIN).list

$(SAMPLE_OUT)/$(SAMPLE_BIN).elf: $(SAMPLE_OBJECTS) $(LINKER)
	$(ARMGNU)-ld $(ARCH_LDFLAGS) --no-undefined $(SAMPLE_OBJECTS) \
	  -Map $(SAMPLE_OUT)/$(SAMPLE_BIN).map \
	  -o $@ -T $(LINKER) $(LIBGCC)

$(SAMPLE_OUT)/$(SAMPLE_BIN).img: $(SAMPLE_OUT)/$(SAMPLE_BIN).elf
	$(ARMGNU)-objcopy $< -O binary $@

$(SAMPLE_OUT)/$(SAMPLE_BIN).hex: $(SAMPLE_OUT)/$(SAMPLE_BIN).elf
	$(ARMGNU)-objcopy $< -O ihex $@

$(SAMPLE_OUT)/$(SAMPLE_BIN).list: $(SAMPLE_OUT)/$(SAMPLE_BIN).elf
	$(ARMGNU)-objdump -d $< > $@

# Rebuild when the configuration changes: flags and the component list come from
# these files, and make does not track either by itself.
$(SAMPLE_OBJECTS): Makefile deps.mk $(ARCH_DIR)/arch.mk $(SAMPLE_DIR)/config.mk

# The commit, plus "-dirty" for uncommitted source changes. The stamp file only
# changes when the ID does, so main.c is not recompiled on every build.
ifeq ($(SAMPLE_BUILD_ID),1)
BUILD_ID := $(or $(shell git rev-parse --short HEAD 2>/dev/null),unknown)
BUILD_ID := $(BUILD_ID)$(if $(shell git -c core.autocrlf=input -c core.safecrlf=false -c core.fileMode=false \
              diff --name-only HEAD -- source Makefile deps.mk 2>/dev/null),-dirty)
$(SAMPLE_OBJ)/main.o: CFLAGS += -DBUILD_ID='"$(BUILD_ID)"'
$(SAMPLE_OBJ)/main.o: $(SAMPLE_OBJ)/build_id
.PHONY: FORCE
$(SAMPLE_OBJ)/build_id: FORCE | $(SAMPLE_OBJ)
	@echo '$(BUILD_ID)' | cmp -s - $@ || echo '$(BUILD_ID)' > $@
endif

# ── Compile rules ─────────────────────────────────────────────────────────────
$(SAMPLE_OBJ)/startup.o: $(STARTUP_SRC) $(wildcard $(ARCH_DIR)/*.s) | $(SAMPLE_OBJ)
	$(ARMGNU)-as -I$(ARCH_DIR) $< -o $@

$(SAMPLE_OBJ)/%.o: $(SAMPLE_DIR)/%.c | $(SAMPLE_OBJ)
	$(ARMGNU)-gcc $(CFLAGS) -c $< -o $@

# Generate one explicit rule per component (pattern rules don't support % twice
# in a single prerequisite path, e.g. source/drivers/%/%.c).
define COMPILE_RULE
$(SAMPLE_OBJ)/$(1).o: $(2) | $(SAMPLE_OBJ)
	$(ARMGNU)-gcc $(CFLAGS) -c $$< -o $$@
endef

$(foreach c,$(COMPONENTS),$(eval $(call COMPILE_RULE,$c,$(call component_src,$c))))

# telemetry_*.c live flat under source/telemetry/ (not nested per-component like the libraries above)
$(SAMPLE_OBJ)/telemetry.o: source/telemetry/telemetry.c | $(SAMPLE_OBJ)
	$(ARMGNU)-gcc $(CFLAGS) -c $< -o $@

$(SAMPLE_OBJ)/telemetry_frame.o: source/telemetry/telemetry_frame.c | $(SAMPLE_OBJ)
	$(ARMGNU)-gcc $(CFLAGS) -c $< -o $@

$(SAMPLE_OBJ)/telemetry_boot.o: source/telemetry/telemetry_boot.c | $(SAMPLE_OBJ)
	$(ARMGNU)-gcc $(CFLAGS) -c $< -o $@

$(SAMPLE_OUT):
	mkdir -p $@

# Pull in the .d files -MMD -MP generated on the previous build, if any exist yet
# (the leading '-' silences the "no such file" case on a clean tree) — this is what
# actually makes the header-dependency tracking above take effect.
-include $(SAMPLE_OBJECTS:.o=.d)

$(SAMPLE_OBJ):
	mkdir -p $@

# ── QEMU ─────────────────────────────────────────────────────────────────────
qemu: all
	$(QEMU_CMD) -serial stdio -display none -monitor none \
	  -d int -D qemu.log

else
# ─────────────────────────────────────────────────────────────────────────────
# Default: build all valid samples from samples.json
# ─────────────────────────────────────────────────────────────────────────────

LISTED_SAMPLES := $(shell grep -oE '"[a-z0-9_]+/[a-z0-9_]+"' samples.json | tr -d '"')
VALID_SAMPLES  := $(filter-out $(ARCH_EXCLUDED_SAMPLES),$(filter $(ARCH_SAMPLES),$(LISTED_SAMPLES)))

.PHONY: all clean check-samples test $(VALID_SAMPLES)
all: $(VALID_SAMPLES)

$(VALID_SAMPLES):
	$(MAKE) SAMPLE=$@

clean:
	rm -rf build/

# Kernel code that doesn't touch hardware, built with the PC's own compiler.
HOST_CC     ?= gcc
HOST_CFLAGS := -std=gnu99 -Wall -Wextra -g -fsanitize=address,undefined
test:
	mkdir -p build/tests
	$(HOST_CC) $(HOST_CFLAGS) -DHEAP_FILL_FREED \
	  -Itests/heap/stubs -Isource/libraries/status -Isource/kernel/heap \
	  tests/heap/heap_test.c -o build/tests/heap_test
	build/tests/heap_test
	$(HOST_CC) $(HOST_CFLAGS) -Isource/libraries/status -Isource/libraries/frame -Isource/drivers/crc \
	  tests/frame/frame_tool.c source/libraries/frame/frame.c -o build/tests/frame_tool
	python3 tests/frame/frame_test.py build/tests/frame_tool

# Compares sample folders with what `make` would build, so a sample left out of
# samples.json fails CI instead of being silently skipped.
SAMPLE_FOLDERS := $(patsubst source/samples/%/.,%,$(wildcard source/samples/*/*/.))
UNLISTED       := $(filter-out $(LISTED_SAMPLES),$(SAMPLE_FOLDERS))
NO_FOLDER      := $(filter-out $(SAMPLE_FOLDERS),$(LISTED_SAMPLES))

check-samples:
	$(if $(UNLISTED),$(error Not listed in samples.json: $(UNLISTED)))
	$(if $(NO_FOLDER),$(error Listed in samples.json but has no folder: $(NO_FOLDER)))
	@echo "samples.json lists all $(words $(SAMPLE_FOLDERS)) samples"

endif
