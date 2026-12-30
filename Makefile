# SPDX-License-Identifier: GPL-3.0-or-later
#
# Builds bin/default.xbe with nxdk (https://github.com/XboxDev/nxdk). Set NXDK_DIR to its folder and add
# $NXDK_DIR/bin to PATH first:
#   make                     builds the program
#   make GEN_XISO=app.iso    also packs it into a disc image, for emulators
# Also needs python3, which puts the version and the icon into the program.
XBE_TITLE = "Meridian File Manager"
VERSION = 1
NXDK_CXX = y

SOURCE_DIR := $(CURDIR)/src
FATFS_DIR := $(CURDIR)/third_party/fatfs
NTFS_DIR := $(CURDIR)/third_party/ntfs-3g

NTFS_SRCS = $(wildcard $(NTFS_DIR)/libntfs-3g/*.c) $(NTFS_DIR)/port/ntfs_port.c

SRCS = $(SOURCE_DIR)/main.cpp \
       $(wildcard $(SOURCE_DIR)/core/*.cpp) \
       $(wildcard $(SOURCE_DIR)/ui/*.cpp) \
       $(wildcard $(SOURCE_DIR)/xbox/*.cpp) \
       $(FATFS_DIR)/ff.c \
       $(FATFS_DIR)/ffsystem.c \
       $(FATFS_DIR)/ffunicode.c \
       $(NTFS_SRCS)

# Without the prefix maps, the program would contain the folders of the computer that it was built on.
COMMON_FLAGS = -O2 -I$(SOURCE_DIR) -I$(FATFS_DIR) -ffile-prefix-map=$(NXDK_DIR)/= -ffile-prefix-map=$(CURDIR)/=
CFLAGS += $(COMMON_FLAGS)
CXXFLAGS += $(COMMON_FLAGS) -std=c++17 -Wall -Wextra

# With a section for each function, the linker leaves out those that nothing calls.
# Only for the sources above, because nxdk builds its own libraries with CFLAGS and CXXFLAGS, too.
$(addsuffix .obj, $(basename $(SRCS))): COMMON_FLAGS += -ffunction-sections

# Only for NTFS-3G and the code that uses it, because its headers have names
# that other libraries use as well.
NTFS_FLAGS = -DHAVE_CONFIG_H -iquote $(NTFS_DIR)/port -iquote $(NTFS_DIR)/include/ntfs-3g -I$(NTFS_DIR)/include \
             -Wno-address-of-packed-member -Wno-gnu-variable-sized-type-not-at-end -Wno-extern-c-compat
$(NTFS_SRCS:.c=.obj): CFLAGS += $(NTFS_FLAGS)
$(SOURCE_DIR)/core/ntfs_device.obj $(SOURCE_DIR)/core/ntfs_volume.obj: CXXFLAGS += $(NTFS_FLAGS)

CLEANRULES += clean-finished-program
ifndef NXDK_DIR
$(error Set NXDK_DIR to the folder of nxdk, and add its bin folder to PATH. See README.md)
endif
include $(NXDK_DIR)/Makefile

# nxdk's cxbe makes default.xbe without a version and an icon. The empty file program.done shows that it has both now.
# A new icon needs a program that has none yet, so cxbe has to run again first. Both files get a new date, because nxdk
# also compares that of default.xbe with the date of its folder.
TITLE_IMAGE = $(CURDIR)/icon/TitleImage.xbx
FINISH_PROGRAM = $(CURDIR)/tools/finish_program.py

$(OUTPUT_DIR)/default.xbe: $(TITLE_IMAGE) $(FINISH_PROGRAM) $(CURDIR)/Makefile

program.done: $(OUTPUT_DIR)/default.xbe
	@echo "[ FINISH   ] $<"
	$(VE)python3 $(FINISH_PROGRAM) $< $(VERSION) $(TITLE_IMAGE)
	$(VE)touch $< $@

all $(GEN_XISO): program.done

.PHONY: clean-finished-program
clean-finished-program:
	$(VE)rm -f program.done
