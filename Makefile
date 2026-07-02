V=1
SOURCE_DIR=src
BUILD_DIR=build
T3D_INST=$(shell realpath tiny3d)

include $(N64_INST)/include/n64.mk
include $(T3D_INST)/t3d.mk

N64_CFLAGS += -std=gnu2x -Os

all: hello.z64
.PHONY: all

OBJS = $(BUILD_DIR)/main.o $(BUILD_DIR)/tank.o $(BUILD_DIR)/chess.o

hello.z64: N64_ROM_TITLE="Suppe Games"

$(BUILD_DIR)/hello.elf: $(OBJS)

clean:
	rm -f $(BUILD_DIR)/* *.z64
.PHONY: clean

-include $(wildcard $(BUILD_DIR)/*.d)