#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <ft2build.h>
#include FT_FREETYPE_H

#include "dither.h"

enum { width = 300, height = 400, band_height = 96, white = 255 };

static uint8_t card[height][width];
static uint8_t samples[band_height][width];
static int errors[band_height][width];

static void fail(const char *message)
{
	fprintf(stderr, "text-card: %s\n", message);
	exit(EXIT_FAILURE);
}

static void draw_text(FT_Face font, uint8_t *image, int rows, int x, int baseline,
		      unsigned int size, int monochrome, const char *text)
{
	FT_Int32 flags = FT_LOAD_RENDER | (monochrome ? FT_LOAD_TARGET_MONO :
							FT_LOAD_TARGET_NORMAL);

	if (FT_Set_Pixel_Sizes(font, 0, size))
		fail("could not set font size");
	for (; *text; ++text) {
		if (FT_Load_Char(font, (unsigned char)*text, flags))
			fail("could not render character");
		FT_GlyphSlot glyph = font->glyph;
		const FT_Bitmap *bitmap = &glyph->bitmap;
		if (bitmap->pixel_mode != (monochrome ? FT_PIXEL_MODE_MONO :
							  FT_PIXEL_MODE_GRAY) ||
		    bitmap->pitch < 0)
			fail("unsupported glyph bitmap format");
		for (unsigned int row = 0; row < bitmap->rows; ++row) {
			int py = baseline - glyph->bitmap_top + (int)row;
			const uint8_t *src = bitmap->buffer + row * bitmap->pitch;
			for (unsigned int col = 0; col < bitmap->width; ++col) {
				int px = x + glyph->bitmap_left + (int)col;
				unsigned int ink = monochrome ?
					((src[col / 8] & (0x80 >> (col % 8))) ? 255 : 0) :
					src[col];
				if (px < 0 || px >= width || py < 0 || py >= rows)
					fail("font does not fit the comparison card");
				if (ink)
					image[py * width + px] = white - ink;
			}
		}
		x += glyph->advance.x >> 6;
	}
}

static void draw_samples(FT_Face font, uint8_t *image, int monochrome)
{
	static const unsigned int sizes[] = { 9, 10, 12, 14 };
	static const int baselines[] = { 35, 51, 69, 88 };

	for (unsigned int i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i)
		draw_text(font, image, band_height, 34, baselines[i], sizes[i],
			  monochrome, "minimum  Il1i  rn-m  012345");
}

static void atkinson(void)
{
	static const int neighbors[][2] = {
		{ 1, 0 }, { 2, 0 }, { -1, 1 }, { 0, 1 }, { 1, 1 }, { 0, 2 },
	};

	for (int y = 0; y < band_height; ++y) {
		for (int x = 0; x < width; ++x) {
			int gray = samples[y][x] + errors[y][x];
			int pixel = gray >= 128 ? white : 0;
			int error = (gray - pixel) / 8;

			samples[y][x] = pixel;
			for (unsigned int i = 0; i < sizeof(neighbors) / sizeof(neighbors[0]); ++i) {
				int nx = x + neighbors[i][0];
				int ny = y + neighbors[i][1];
				if (nx >= 0 && nx < width && ny < band_height)
					errors[ny][nx] += error;
			}
		}
	}
}

int main(int argc, char **argv)
{
	static const char *titles[] = {
		"A  BAYER 16x16", "B  BLUE NOISE 32x32",
		"C  ATKINSON", "D  MONO HINTING",
	};
	static const char *sizes[] = { "9", "10", "12", "14" };
	static const int baselines[] = { 35, 51, 69, 88 };
	FT_Library library;
	FT_Face font;

	if (argc != 2) {
		fprintf(stderr, "Usage: %s FONT.ttf > text-comparison.raw\n", argv[0]);
		return EXIT_FAILURE;
	}
	if (FT_Init_FreeType(&library))
		fail("could not initialize FreeType");
	if (FT_New_Face(library, argv[1], 0, &font))
		fail("could not open font");
	memset(card, white, sizeof(card));
	for (int i = 0; i < 4; ++i) {
		int top = i * band_height;
		memset(samples, white, sizeof(samples));
		draw_samples(font, &samples[0][0], i == 3);
		if (i < 2)
			dither_gray8_to_bw(i == 0 ? DITHER_TYPE_BAYER_16X16 :
						    DITHER_TYPE_BLUE_NOISE_32X32,
					   &samples[0][0], &samples[0][0], width,
					   band_height);
		if (i == 2)
			atkinson();
		memcpy(card[top], samples, sizeof(samples));
		draw_text(font, card[top], band_height, 10, 17, 14, 1, titles[i]);
		for (int j = 0; j < 4; ++j)
			draw_text(font, card[top], band_height, 10, baselines[j], 9, 1,
				  sizes[j]);
		if (i < 3)
			memset(&card[top + band_height - 1][10], 0, width - 20);
	}
	FT_Done_Face(font);
	FT_Done_FreeType(library);

	uint8_t frame[width * 4];
	for (int y = 0; y < height; ++y) {
		for (int x = 0; x < width; ++x) {
			if (card[y][x] != 0 && card[y][x] != white)
				fail("comparison card contains a non-binary pixel");
			frame[x * 4] = card[y][x];
			frame[x * 4 + 1] = card[y][x];
			frame[x * 4 + 2] = card[y][x];
			frame[x * 4 + 3] = 0xff;
		}
		if (fwrite(frame, 1, sizeof(frame), stdout) != sizeof(frame)) {
			perror("text-card: write");
			return 1;
		}
	}
	if (fflush(stdout)) {
		perror("text-card: flush");
		return 1;
	}
	return 0;
}
