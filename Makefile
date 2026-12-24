# makefile to fail if any command in pipe is failed.
SHELL = /bin/bash -o pipefail

MAKEFLAGS += "-j $(shell nproc)"

# TARGET=de10 (DE10-Nano, armhf; the default) or TARGET=de25 (DE25-Nano, aarch64).
TARGET ?= de10
ifeq ($(TARGET),de10)
# using gcc version 10.2.1
BASE    = arm-none-linux-gnueabihf
VER_PREFIX = 10
else ifeq ($(TARGET),de25)
# The aarch64 build follows MiSTer-DE25-Nano (ahmadexp) patch 0001 and Retro25 (worstcasebc) linux/main/Makefile, both GPL-3.0.
BASE    ?= aarch64-none-linux-gnu
SYSROOT ?=
VER_PREFIX = 25
else
$(error TARGET must be de10 or de25, not '$(TARGET)')
endif

CC      = $(BASE)-gcc
LD      = $(BASE)-ld
STRIP   = $(BASE)-strip

ifeq ($(V),1)
	Q :=
else
	Q := @
endif

INCLUDE	= -I./
INCLUDE	+= -I./lib/libco
INCLUDE	+= -I./lib/miniz
INCLUDE	+= -I./lib/md5
INCLUDE += -I./lib/lzma
INCLUDE += -I./lib/zstd/lib
INCLUDE += -I./lib/libchdr/include
INCLUDE += -I./lib/bluetooth
INCLUDE += -I./lib/serial_server/library

BUILDDIR = bin

PRJ = MiSTer
C_SRC =   $(wildcard *.c) \
          $(wildcard ./lib/miniz/*.c) \
          $(wildcard ./lib/md5/*.c) \
          $(wildcard ./lib/lzma/*.c) \
					$(wildcard ./lib/zstd/lib/common/*.c) \
					$(wildcard ./lib/zstd/lib/decompress/*.c) \
          $(wildcard ./lib/libchdr/*.c) \
          lib/libco/arm.c \
          support/bigmig/uaesnd_mixcore.c \
          support/bigmig/mhi_decode_core0.c
# support/ is globbed for *.cpp only: the two C sources of support/bigmig/ are listed here.

CPP_SRC = $(wildcard *.cpp) \
          $(wildcard ./lib/serial_server/library/*.cpp) \
          $(wildcard ./support/*/*.cpp)

ifeq ($(TARGET),de25)
# DE25: libco's ucontext back end and the platform's C files replace arm.c.
C_SRC := $(patsubst lib/libco/arm.c,lib/libco/ucontext.c $(wildcard ./de25/*.c),$(C_SRC))
# DE25: de25/de25_fpga_io.cpp is built instead of the root fpga_io.cpp.
CPP_SRC := $(filter-out fpga_io.cpp,$(CPP_SRC)) $(wildcard ./de25/*.cpp)

# BigMig on the DE25: the DE10-only files and the not-yet-ported ones are left out (their entry points are stubbed in support/bigmig/de25/).
BIGMIG_DE10_ONLY = emu68_loader.cpp emu68_amp.cpp bigmig_fpga.cpp
BIGMIG_DEFERRED  = bigmig_update.cpp bigmig_update_auto.cpp \
                   bigmig_hostspeed.cpp bigmig_osd.cpp bigmig_video_sync.cpp
CPP_SRC := $(filter-out $(addprefix ./support/bigmig/,$(BIGMIG_DE10_ONLY) $(BIGMIG_DEFERRED)),$(CPP_SRC)) \
           $(wildcard ./support/bigmig/de25/*.cpp)
else
CPP_SRC := $(filter-out de25_restart.cpp,$(CPP_SRC))
endif

IMG =     $(wildcard *.png)

ifeq ($(TARGET),de25)
# DE25: the prebuilt ARMv7 Imlib2 / bluetooth libraries do not link on aarch64; de25/de25_imlib2_null.c stands in for Imlib2.
IMLIB2_LIB  =
else
IMLIB2_LIB  = -Llib/imlib2 -lfreetype -lbz2 -lpng16 -lz -lImlib2 -ldl
endif

OBJ	= $(C_SRC:%.c=$(BUILDDIR)/%.c.o) $(CPP_SRC:%.cpp=$(BUILDDIR)/%.cpp.o) $(IMG:%.png=$(BUILDDIR)/%.png.o)
DEP	= $(C_SRC:%.c=$(BUILDDIR)/%.c.d) $(CPP_SRC:%.cpp=$(BUILDDIR)/%.cpp.d)

ifeq ($(TARGET),de25)
DFLAGS	= $(INCLUDE) -DMISTER_DE25 -D_7ZIP_ST -DPACKAGE_VERSION=\"1.3.3\" -DHAVE_LROUND -DHAVE_STDINT_H -DHAVE_STDLIB_H -DHAVE_SYS_PARAM_H -DENABLE_64_BIT_WORDS=0 -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -DVDATE=\"`date +"%y%m%d"`\"
DFLAGS	+= -DBIGMIG_DE25   # BigMig
CFLAGS	= $(DFLAGS) -Wall -Wextra -Wno-strict-aliasing -Wno-stringop-overflow -Wno-stringop-truncation -Wno-format-truncation -Wno-psabi -Wno-restrict -c
LFLAGS	= -lc -lstdc++ -lm -lrt $(IMLIB2_LIB) -lz -lbz2 -lbluetooth -lpthread
ifneq ($(strip $(SYSROOT)),)
DFLAGS	+= --sysroot=$(SYSROOT)
LFLAGS	+= --sysroot=$(SYSROOT)
endif
else
DFLAGS	= $(INCLUDE) -D_7ZIP_ST -DPACKAGE_VERSION=\"1.3.3\" -DHAVE_LROUND -DHAVE_STDINT_H -DHAVE_STDLIB_H -DHAVE_SYS_PARAM_H -DENABLE_64_BIT_WORDS=0 -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -DVDATE=\"`date +"%y%m%d"`\"
CFLAGS	= $(DFLAGS) -Wall -Wextra -Wno-strict-aliasing -Wno-stringop-overflow -Wno-stringop-truncation -Wno-format-truncation -Wno-psabi -Wno-restrict -c
LFLAGS	= -lc -lstdc++ -lm -lrt $(IMLIB2_LIB) -Llib/bluetooth -lbluetooth -lpthread
endif

OUTPUT_FILTER = sed -e 's/\(.[a-zA-Z]\+\):\([0-9]\+\):\([0-9]\+\):/\1(\2,\ \3):/g'

ifneq ($(DEBUG),1)
	CFLAGS += -O3
else
	CFLAGS += -O0 -g -fomit-frame-pointer
endif

ifeq ($(PROFILING),1)
	DFLAGS += -DPROFILING
endif

BIGMIG_VERSION_STR ?= $(VER_PREFIX)-$(strip $(file <VERSION))
DFLAGS	+= -DBIGMIG_VERSION_STR=\"$(BIGMIG_VERSION_STR)\"


$(BUILDDIR)/$(PRJ): $(OBJ)
	$(Q)$(info $@)
	$(Q)$(CC) -o $@ $+ $(LFLAGS)
	$(Q)cp $@ $@.elf
ifneq ($(DEBUG),1)
	$(Q)$(STRIP) $@
endif

.PHONY: clean
clean:
	$(Q)rm -rf bin

$(BUILDDIR)/%.c.o: %.c
	$(Q)$(info $<)
	$(Q)$(CC) $(CFLAGS) -std=gnu99 -o $@ -c $< 2>&1 | $(OUTPUT_FILTER)

$(BUILDDIR)/%.cpp.o: %.cpp
	$(Q)$(info $<)
	$(Q)$(CC) $(CFLAGS) -std=gnu++14 -Wno-class-memaccess -o $@ -c $< 2>&1 | $(OUTPUT_FILTER)

$(BUILDDIR)/%.png.o: %.png
	$(Q)$(info $<)
	$(Q)$(LD) -r -b binary -o $@ $< 2>&1 | $(OUTPUT_FILTER)

ifneq ($(MAKECMDGOALS), clean)
-include $(DEP)
endif
$(BUILDDIR)/%.c.d: %.c
	@mkdir -p $(dir $(BUILDDIR)/$*)
	$(Q)$(info $< >> $@)
	$(Q)$(CC) $(DFLAGS) -MM $< -MT $@ -MT $*.c.o -MF $@ 2>&1 | $(OUTPUT_FILTER)

$(BUILDDIR)/%.cpp.d: %.cpp
	@mkdir -p $(dir $(BUILDDIR)/$*)
	$(Q)$(info $< >> $@)
	$(Q)$(CC) $(DFLAGS) -MM $< -MT $@ -MT $*.cpp.o -MF $@ 2>&1 | $(OUTPUT_FILTER)

# Ensure correct time stamp
$(BUILDDIR)/main.cpp.o: $(filter-out $(BUILDDIR)/main.cpp.o, $(OBJ))
