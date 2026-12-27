# Frietje3D - Milestone 1 benchmark ROM (Nintendo DS, BlocksDS)
#
#   make             bake assets and build frietje3d.nds (needs BlocksDS)
#   make docker      same, but compile inside the BlocksDS Docker image
#   make lib         build build/libfrietje3d_nds.a (engine only)
#   make docker-lib  same, inside the Docker image
#   make bake        run the asset baker only
#   make host-test   compile and run the core tests with the host compiler
#   make verify      run the IPC smoke test against a running melonDS
#   make bench       build the hardware benchmark, frietje3d-bench.nds
#   make docker-bench  same, inside the Docker image
#   make clean

BLOCKSDS            ?= /opt/blocksds/core
WONDERFUL_TOOLCHAIN ?= /opt/wonderful
ARM_NONE_EABI_PATH  ?= $(WONDERFUL_TOOLCHAIN)/toolchain/gcc-arm-none-eabi/bin/
DOCKER              ?= docker
DOCKER_IMAGE        ?= skylyrac/blocksds:slim-latest
PYTHON              ?= python3
HOSTCC              ?= cc

NAME     := frietje3d
ROM      := $(NAME).nds
BUILD    := build
ELF      := $(BUILD)/$(NAME).elf
MAP      := $(BUILD)/$(NAME).map
ASSETDIR := $(BUILD)/assets
GENDIR   := $(BUILD)/gen
OBJDIR   := $(BUILD)/obj

CC      := $(ARM_NONE_EABI_PATH)arm-none-eabi-gcc
AR      := $(ARM_NONE_EABI_PATH)arm-none-eabi-ar
NDSTOOL := $(BLOCKSDS)/tools/ndstool/ndstool
BIN2C   := $(BLOCKSDS)/tools/bin2c/bin2c
SPECS   := $(BLOCKSDS)/sys/crts/ds_arm9.specs
ARM7ELF := $(BLOCKSDS)/sys/arm7/main_core/arm7_maxmod.elf
LIBNDS  := $(BLOCKSDS)/libs/libnds

BAKER      := tools/f3d_bake/f3d_bake.py
BAKE_STAMP := $(BUILD)/.baked
BAKED_BIN  := $(ASSETDIR)/bench.f3dm $(ASSETDIR)/checker.f3dt
BAKED_GEN  := $(GENDIR)/f3d_sin_lut.inc
ASSET_C    := $(ASSETDIR)/bench_f3dm.c $(ASSETDIR)/checker_f3dt.c

CORE_SOURCES := $(wildcard src/core/*.c)
SOURCES      := $(CORE_SOURCES) $(wildcard src/backend/nds_gx/*.c) $(wildcard src/app/*.c)
OBJS         := $(SOURCES:%.c=$(OBJDIR)/%.o) $(ASSET_C:$(ASSETDIR)/%.c=$(OBJDIR)/assets/%.o)
DEPS         := $(OBJS:.o=.d)

INCLUDES := -Isrc/core -Isrc/backend -I$(GENDIR) -I$(ASSETDIR) -I$(LIBNDS)/include
DEFINES  := -DF3D_TARGET_NDS -D__NDS__ -D__BLOCKSDS__ -DARM9
# make F3D_MAX_TEXTURES=256: more texture slots (default 128, see f3d_backend.h).
# After changing it, rebuild from clean.
ifneq ($(F3D_MAX_TEXTURES),)
DEFINES  += -DF3D_MAX_TEXTURES=$(F3D_MAX_TEXTURES)
endif
ARCH     := -mthumb -mcpu=arm946e-s+nofp
CFLAGS   := -O2 -Wall -Wextra $(ARCH) $(DEFINES) $(INCLUDES) \
            -ffunction-sections -fdata-sections -specs=$(SPECS)
# The engine core is strict ISO C11. Files that include the libnds headers
# (backend, app) need the GNU dialect of C11, because those headers use
# GNU extensions such as inline asm.
STD_CORE     := -std=c11
STD_PLATFORM := -std=gnu11
LDFLAGS  := $(ARCH) -L$(LIBNDS)/lib -Wl,-Map,$(MAP) \
            -Wl,--start-group -lnds9 -lc -Wl,--end-group -specs=$(SPECS)

.PHONY: all bake docker lib docker-lib host-test verify clean check-toolchain bench bench-bake docker-bench

all: $(ROM)

# --- toolchain check: name every missing path instead of a cryptic error ---
check-toolchain:
	@missing=0; \
	for p in "$(CC)" "$(NDSTOOL)" "$(BIN2C)" "$(SPECS)" "$(ARM7ELF)" "$(LIBNDS)/lib/libnds9.a"; do \
		if [ ! -e "$$p" ]; then echo "missing: $$p"; missing=1; fi; \
	done; \
	if [ $$missing -ne 0 ]; then \
		echo "BlocksDS toolchain not found (BLOCKSDS=$(BLOCKSDS), WONDERFUL_TOOLCHAIN=$(WONDERFUL_TOOLCHAIN))."; \
		echo "Set those variables, or run 'make docker' to build in $(DOCKER_IMAGE)."; \
		exit 1; \
	fi

# --- asset bake (pre-build step) ---
bake: $(BAKE_STAMP)

$(BAKE_STAMP): $(BAKER)
	@echo "  BAKE    $(BAKER)"
	@$(PYTHON) $(BAKER) --out $(ASSETDIR) --gen $(GENDIR) -q
	@touch $@

$(BAKED_BIN) $(BAKED_GEN): $(BAKE_STAMP)

$(ASSETDIR)/bench_f3dm.c: $(ASSETDIR)/bench.f3dm | check-toolchain
	@echo "  BIN2C   $<"
	@$(BIN2C) $< $(ASSETDIR)

$(ASSETDIR)/checker_f3dt.c: $(ASSETDIR)/checker.f3dt | check-toolchain
	@echo "  BIN2C   $<"
	@$(BIN2C) $< $(ASSETDIR)

# --- compile and link ---
$(OBJS): | check-toolchain $(ASSET_C) $(BAKED_GEN)

$(OBJDIR)/assets/%.o: $(ASSETDIR)/%.c
	@echo "  CC      $<"
	@mkdir -p $(@D)
	@$(CC) $(STD_CORE) $(CFLAGS) -c -o $@ $<

$(OBJDIR)/src/core/%.o: src/core/%.c
	@echo "  CC      $<"
	@mkdir -p $(@D)
	@$(CC) $(STD_CORE) $(CFLAGS) -MMD -MP -c -o $@ $<

$(OBJDIR)/%.o: %.c
	@echo "  CC      $<"
	@mkdir -p $(@D)
	@$(CC) $(STD_PLATFORM) $(CFLAGS) -MMD -MP -c -o $@ $<

$(ELF): $(OBJS)
	@echo "  LD      $@"
	@$(CC) -o $@ $(OBJS) $(LDFLAGS)

$(ROM): $(ELF)
	@echo "  NDSTOOL $@"
	@$(NDSTOOL) -c $@ -7 $(ARM7ELF) -9 $(ELF) -b $(BLOCKSDS)/sys/icon.gif \
		"Frietje3D;Milestone 1 benchmark;Atlas Labs"

# --- build inside the BlocksDS image. The image has no Python, so the bake
# runs on the host first and the container only compiles. ---
docker: bake
	$(DOCKER) run --rm -v "$(CURDIR)":/work -w /work $(DOCKER_IMAGE) make F3D_MAX_TEXTURES=$(F3D_MAX_TEXTURES)

# --- static library (core + nds_gx, no app or benchmark assets) ---
LIB         := $(BUILD)/libfrietje3d_nds.a
ENGINE_OBJS := $(filter-out $(OBJDIR)/src/app/%,$(SOURCES:%.c=$(OBJDIR)/%.o))

lib: $(LIB)

$(LIB): $(ENGINE_OBJS)
	@echo "  AR      $@"
	@$(AR) rcs $@ $(ENGINE_OBJS)

docker-lib: bake
	$(DOCKER) run --rm -v "$(CURDIR)":/work -w /work $(DOCKER_IMAGE) make lib F3D_MAX_TEXTURES=$(F3D_MAX_TEXTURES)

# --- hardware benchmark: the engine plus bench/, see bench/README.md ---
BENCH_ROM   := $(NAME)-bench.nds
BENCH_ELF   := $(BUILD)/$(NAME)-bench.elf
BENCH_ID    ?= $(shell git describe --always --dirty 2>/dev/null || echo unknown)
BENCH_STAMP := $(BUILD)/.bench_baked
BENCH_SRC   := $(wildcard bench/*.c)
BENCH_ASSET := $(ASSETDIR)/spheres_f3dm.c $(ASSETDIR)/checker_f3dt.c $(ASSETDIR)/tex4x4_f3dt.c \
               $(ASSETDIR)/mapped_f3dm.c
BENCH_OBJS  := $(filter-out $(OBJDIR)/src/app/%,$(SOURCES:%.c=$(OBJDIR)/%.o)) \
               $(BENCH_SRC:%.c=$(OBJDIR)/%.o) $(BENCH_ASSET:$(ASSETDIR)/%.c=$(OBJDIR)/assets/%.o)

bench: $(BENCH_ROM)

bench-bake: $(BAKE_STAMP) $(BENCH_STAMP)

$(BENCH_STAMP): bench/bake_bench.py $(BAKER)
	@echo "  BAKE    $<"
	@$(PYTHON) $< $(ASSETDIR)
	@touch $@

$(ASSETDIR)/spheres.f3dm $(ASSETDIR)/tex4x4.f3dt $(ASSETDIR)/mapped.f3dm: $(BENCH_STAMP)

$(ASSETDIR)/mapped_f3dm.c: $(ASSETDIR)/mapped.f3dm | check-toolchain
	@echo "  BIN2C   $<"
	@$(BIN2C) $< $(ASSETDIR)

$(ASSETDIR)/spheres_f3dm.c: $(ASSETDIR)/spheres.f3dm | check-toolchain
	@echo "  BIN2C   $<"
	@$(BIN2C) $< $(ASSETDIR)

$(ASSETDIR)/tex4x4_f3dt.c: $(ASSETDIR)/tex4x4.f3dt | check-toolchain
	@echo "  BIN2C   $<"
	@$(BIN2C) $< $(ASSETDIR)

$(BENCH_SRC:%.c=$(OBJDIR)/%.o): | check-toolchain $(BENCH_ASSET) $(BAKED_GEN)

$(OBJDIR)/bench/%.o: bench/%.c
	@echo "  CC      $<"
	@mkdir -p $(@D)
	@$(CC) $(STD_PLATFORM) $(CFLAGS) -Isrc -MMD -MP -c -o $@ $<

# The build id is shown on screen, so this file is always rebuilt.
$(OBJDIR)/bench/main.o: CFLAGS += -DBENCH_ID='"$(BENCH_ID)"'
$(OBJDIR)/bench/main.o: FORCE
FORCE:

$(BENCH_ELF): $(BENCH_OBJS)
	@echo "  LD      $@"
	@$(CC) -o $@ $(BENCH_OBJS) $(LDFLAGS:$(MAP)=$(BENCH_ELF:.elf=.map))

$(BENCH_ROM): $(BENCH_ELF)
	@echo "  NDSTOOL $@"
	@$(NDSTOOL) -c $@ -7 $(ARM7ELF) -9 $< -b $(BLOCKSDS)/sys/icon.gif \
		"Frietje3D;Hardware benchmark;Atlas Labs"

docker-bench: bench-bake
	$(DOCKER) run --rm -v "$(CURDIR)":/work -w /work $(DOCKER_IMAGE) make bench BENCH_ID=$(BENCH_ID) F3D_MAX_TEXTURES=$(F3D_MAX_TEXTURES)

# --- host-side checks ---
host-test: $(BAKE_STAMP)
	@$(HOSTCC) -std=c11 -O2 -Wall -Wextra -Isrc/core -I$(GENDIR) \
		tests/test_core.c $(CORE_SOURCES) -o $(BUILD)/test_core -lm
	@$(BUILD)/test_core

verify:
	$(PYTHON) tests/verify_ipc.py --elf $(ELF)

clean:
	rm -rf $(BUILD) $(ROM) $(BENCH_ROM)

-include $(DEPS) $(BENCH_OBJS:.o=.d)
