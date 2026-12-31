/* SPDX-License-Identifier: GPL-2.0+ */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dither.h"

static unsigned int bayer_rank(unsigned int x, unsigned int y,
			       unsigned int size)
{
	static const unsigned int base[2][2] = { { 0, 2 }, { 3, 1 } };

	if (size == 1)
		return 0;

	size /= 2;
	return size * size * base[y & 1][x & 1] +
	       bayer_rank(x >> 1, y >> 1, size);
}

static void check_bayer(u8 type, unsigned int size)
{
	/* Cross a tile boundary from a nonzero origin. */
	enum { x0 = 3, y0 = 5, width = 32 };
	u8 row[width];

	for (unsigned int y = y0; y < y0 + size; y++) {
		for (unsigned int gray = 0; gray <= 255; gray++) {
			memset(row, gray, sizeof(row));
			dither_gray8_row_to_bw(type, row, width, x0, y);

			for (unsigned int i = 0; i < width; i++) {
				unsigned int x = x0 + i;
				unsigned int rank = bayer_rank(x, y, size);
				unsigned int cutoff = size == 4 ?
					(2 * rank + 1) * 255 / 32 : rank;
				unsigned int expected = gray == 255 || gray > cutoff ? 255 : 0;

				if (row[i] == expected)
					continue;
				fprintf(stderr,
					"Bayer %ux%u gray %u at (%u,%u): got %u, expected %u\n",
					size, size, gray, x, y, (unsigned int)row[i], expected);
				exit(EXIT_FAILURE);
			}
		}
	}
}

static void check_desktop(void)
{
	/* White coverage rises by one dot per 16 pixels at each cutoff. */
	static const u8 cutoffs[] = {
		34, 55, 79, 99, 109, 116, 121, 125, 129, 133, 139, 149, 166, 194, 224, 240,
	};
	const u8 type = DITHER_TYPE_DESKTOP;
	u8 tile[16 * 16], row[23];

	if (DITHER_TYPE_ATKINSON != 4 || type != 5 || strcmp(dither_get_name(type), "desktop")) {
		fputs("Unexpected desktop mode number or name\n", stderr);
		exit(EXIT_FAILURE);
	}
	for (int gray = 0; gray <= 255; gray++) {
		int white = 0;

		for (int i = 0; i < 16; i++)
			white += gray > cutoffs[i];
		memset(tile, gray, sizeof(tile));
		dither_gray8_to_bw(type, tile, tile, 16, 16);
		for (int i = 0; i < 16; i++) {
			int horizontal = 0, vertical = 0, rising = 0, falling = 0;

			for (int j = 0; j < 16; j++) {
				horizontal += tile[16 * i + j] == 255;
				vertical += tile[16 * j + i] == 255;
				rising += tile[16 * j + ((i + 16 - j) & 15)] == 255;
				falling += tile[16 * j + ((i + j) & 15)] == 255;
			}
			/* Diagonals are exact at even counts and within one dot at odd counts. */
			if (horizontal != white || vertical != white ||
			    abs(rising - white) > (white & 1) ||
			    abs(falling - white) > (white & 1)) {
				fprintf(stderr, "Desktop coverage mismatch at gray %d, phase %d\n",
					gray, i);
				exit(EXIT_FAILURE);
			}

			/* The clipped row crosses two tile edges and starts on an odd column. */
			memset(row, gray, sizeof(row));
			dither_gray8_row_to_bw(type, row, sizeof(row), 13, 16 + i);
			for (size_t x = 0; x < sizeof(row); x++) {
				if ((row[x] != 0 && row[x] != 255) ||
				    row[x] != tile[16 * i + ((13 + x) & 15)]) {
					fprintf(stderr, "Desktop clip mismatch at %d (%zu,%d)\n",
						gray, 13 + x, 16 + i);
					exit(EXIT_FAILURE);
				}
			}
		}
	}
}

static void check_xrgb(u8 type)
{
	enum { width = 67, x0 = 29 };
	u8 row[4 * width], gray[width];

	/* Sweep every cutoff, including sums just below the next gray level. */
	for (unsigned int y = 0; y < 32; y++) {
		for (unsigned int sum = 0; sum <= 2550; sum++) {
			unsigned int g = sum / 6 > 255 ? 255 : sum / 6;
			unsigned int rem = sum - 6 * g;
			unsigned int r = rem / 3 > 255 ? 255 : rem / 3;

			for (unsigned int i = 0; i < width; i++) {
				row[4 * i] = rem - 3 * r;
				row[4 * i + 1] = g;
				row[4 * i + 2] = r;
				row[4 * i + 3] = i;
			}
			memset(gray, sum / 10, width);
			dither_gray8_row_to_bw(type, gray, width, x0, y);
			dither_xrgb8888_row_to_bw(type, row, width, x0, y);
			if (memcmp(row, gray, width)) {
				fprintf(stderr, "XRGB mismatch: mode=%u y=%u sum=%u\n",
					(unsigned int)type, y, sum);
				exit(EXIT_FAILURE);
			}
		}
	}
}

int main(void)
{
	check_bayer(DITHER_TYPE_BAYER_4X4, 4);
	check_bayer(DITHER_TYPE_BAYER_16X16, 16);
	check_xrgb(DITHER_TYPE_BAYER_4X4);
	check_xrgb(DITHER_TYPE_BAYER_16X16);
	check_xrgb(DITHER_TYPE_BLUE_NOISE_32X32);
	check_desktop();
	check_xrgb(DITHER_TYPE_DESKTOP);
	puts("Desktop gray coverage and clipped rows match the full tile");
	puts("XRGB ordered dithering matches grayscale for every weighted sum");
	puts("Bayer rank, midpoint, endpoint and row phase checks passed");
	return 0;
}
