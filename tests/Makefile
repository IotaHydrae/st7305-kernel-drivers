CC ?= cc
CFLAGS ?= -O2 -Wall -Wextra
BUILD_DIR ?= build
FREETYPE_CFLAGS = $(shell pkg-config --cflags freetype2)
FREETYPE_LIBS = $(shell pkg-config --libs freetype2)
DRM_CFLAGS ?= $(shell pkg-config --cflags libdrm)

.PHONY: all clean
all: $(BUILD_DIR)/text-card $(BUILD_DIR)/stripes $(BUILD_DIR)/dirtyfb

.PHONY: check
check: $(BUILD_DIR)/atkinson-test $(BUILD_DIR)/rotation-test $(BUILD_DIR)/bayer-test $(BUILD_DIR)/pack-test
	$(BUILD_DIR)/atkinson-test
	$(BUILD_DIR)/rotation-test
	$(BUILD_DIR)/bayer-test
	$(BUILD_DIR)/pack-test

$(BUILD_DIR):
	mkdir -p $@

$(BUILD_DIR)/text-card: text-card.c ../dither.c ../dither.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -std=c11 -Iinclude -I.. $(FREETYPE_CFLAGS) text-card.c ../dither.c $(FREETYPE_LIBS) -o $@

$(BUILD_DIR)/stripes: stripes.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) -std=c11 $< -o $@

$(BUILD_DIR)/dirtyfb: dirtyfb.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) -std=c11 $(DRM_CFLAGS) $< -o $@

$(BUILD_DIR)/atkinson-test: atkinson-test.c ../dither.c ../dither.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -std=c11 -Iinclude -I.. atkinson-test.c ../dither.c -o $@

$(BUILD_DIR)/rotation-test: rotation-test.c ../st7305-rotation.h include/drm/drm_rect.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -std=c11 -Iinclude -I.. $< -o $@

$(BUILD_DIR)/bayer-test: bayer-test.c ../dither.c ../dither.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -std=c11 -Iinclude -I.. bayer-test.c ../dither.c -o $@

$(BUILD_DIR)/pack-test: pack-test.c ../st7305-pack.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -std=c11 -Iinclude -I.. $< -o $@

clean:
	rm -f $(BUILD_DIR)/text-card $(BUILD_DIR)/stripes $(BUILD_DIR)/dirtyfb $(BUILD_DIR)/atkinson-test $(BUILD_DIR)/rotation-test $(BUILD_DIR)/bayer-test $(BUILD_DIR)/pack-test
