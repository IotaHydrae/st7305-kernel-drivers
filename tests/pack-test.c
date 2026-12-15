/* SPDX-License-Identifier: GPL-2.0+ */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "st7305-pack.h"

enum { page_size = 75, buffer_size = 3 * page_size, max_width = 300 };

static void pack_reference(u8 *dst, const u8 *gray, unsigned int x,
			   unsigned int y, unsigned int width, u8 polarity)
{
	for (unsigned int i = 0; i < width; i++) {
		unsigned int col = x + i;
		unsigned int byte = (y >> 1) * page_size + (col >> 2);
		u8 mask = 1U << (7 - 2 * (col & 3) - (y & 1));
		u8 set = ((gray[i] ^ polarity) >> 7) * mask;

		dst[byte] = (dst[byte] & ~mask) | set;
	}
}

static void check_row(unsigned int x, unsigned int y, unsigned int width,
		      u8 polarity, const u8 *gray)
{
	u8 actual[buffer_size], expected[buffer_size];

	for (unsigned int i = 0; i < sizeof(actual); i++)
		actual[i] = (u8)(0xa5 + 37 * i);
	memcpy(expected, actual, sizeof(actual));
	pack_reference(expected, gray, x, y, width, polarity);
	st7305_pack_row(actual, gray, x, y, width, page_size, polarity);
	if (memcmp(actual, expected, sizeof(actual))) {
		fprintf(stderr, "Row mismatch: x=%u y=%u width=%u polarity=%u\n",
			x, y, width, (unsigned int)polarity);
		exit(EXIT_FAILURE);
	}
}

int main(void)
{
	u8 gray[max_width];

	for (unsigned int y = 2; y <= 5; y++) {
		u8 polarity = y < 4 ? 0 : 255;

		/* Cover every bit pattern across two groups, including edge-only rows. */
		for (unsigned int pattern = 0; pattern < 256; pattern++) {
			for (unsigned int i = 0; i < 8; i++)
				gray[i] = (pattern & (1U << i)) ? 128 : 127;
			for (unsigned int x = 8; x < 12; x++)
				for (unsigned int width = 0; width <= 8; width++)
					check_row(x, y, width, polarity, gray);
		}

		/* Cover full rows and spans ending at the last byte of a page. */
		for (unsigned int i = 0; i < max_width; i++)
			gray[i] = (u8)(i * 71 + 43);
		for (unsigned int x = 0; x < max_width; x++)
			check_row(x, y, max_width - x, polarity, gray);
	}

	puts("ST7305 row packing matches the pixel reference");
	return 0;
}
