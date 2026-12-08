CC ?= cc
CFLAGS ?= -O2 -Wall -Wextra
BUILD_DIR ?= build

.PHONY: all check clean
all: $(BUILD_DIR)/atkinson-test

check: $(BUILD_DIR)/atkinson-test
	$<

$(BUILD_DIR):
	mkdir -p $@

$(BUILD_DIR)/atkinson-test: atkinson-test.c ../dither.c ../dither.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -std=c11 -Iinclude -I.. atkinson-test.c ../dither.c -o $@

clean:
	rm -f $(BUILD_DIR)/atkinson-test
