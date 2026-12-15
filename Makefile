# SPDX-License-Identifier: MIT

BUILD_DIR ?= build
CMAKE ?= cmake
CTEST ?= ctest
GENERATOR ?= Ninja

.PHONY: all configure build test clean pre-push

all: build

configure:
	$(CMAKE) -S . -B $(BUILD_DIR) -G $(GENERATOR) -DCMAKE_BUILD_TYPE=Release

build: configure
	$(CMAKE) --build $(BUILD_DIR)

test: build
	$(CTEST) --test-dir $(BUILD_DIR) --output-on-failure

clean:
	rm -rf $(BUILD_DIR)

pre-push: configure build test
