ANDROID_CC ?= aarch64-linux-android-clang
CC := $(ANDROID_CC)

CFLAGS ?= -O2 -g -Wall -Wextra -std=c11
LDFLAGS ?=
LDLIBS ?= -lm

BUILD_DIR := build
TARGET := $(BUILD_DIR)/dsu_bridge
SOURCE := src/dsu_bridge.c
ASSET_DIR := app/src/main/assets
ASSET_BIN := $(ASSET_DIR)/dsu_bridge

.PHONY: all asset clean test

all: $(TARGET)

asset: $(TARGET)
	mkdir -p $(ASSET_DIR)
	cp $(TARGET) $(ASSET_BIN)

$(TARGET): $(SOURCE) | $(BUILD_DIR)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(SOURCE) $(LDLIBS)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

clean:
	$(RM) -r $(BUILD_DIR)

test: $(TARGET)
	python3 tests/test_bridge.py
