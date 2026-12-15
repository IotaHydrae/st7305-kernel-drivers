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

int main(void)
{
	check_bayer(DITHER_TYPE_BAYER_4X4, 4);
	check_bayer(DITHER_TYPE_BAYER_16X16, 16);
	puts("Bayer rank, midpoint, endpoint and row phase checks passed");
	return 0;
}
