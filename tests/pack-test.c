/* SPDX-License-Identifier: GPL-2.0+ */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "st7305-pack.h"

enum { page_size = 75, buffer_size = 3 * page_size, max_width = 300 };

static void pack_reference(u8 *dst, const u8 *gray, unsigned int x,
			   unsigned int y, unsigned int width, u8 polarity,
			   int st7306)
{
	for (unsigned int i = 0; i < width; i++) {
		unsigned int col = x + i;
		unsigned int byte = (y >> 1) * page_size;
		u8 mask;

		if (st7306) {
			byte += col / 2;
			mask = (0xa0 >> (4 * (col % 2))) >> (y % 2);
		} else {
			byte += col / 4;
			mask = 1U << (7 - 2 * (col & 3) - (y & 1));
		}
		dst[byte] = (dst[byte] & ~mask) | (((gray[i] ^ polarity) >> 7) * mask);
	}
}

static void check_row(unsigned int x, unsigned int y, unsigned int width,
		      u8 polarity, const u8 *gray, int st7306)
{
	u8 actual[buffer_size], expected[buffer_size];

	for (unsigned int i = 0; i < sizeof(actual); i++)
		actual[i] = (u8)(0xa5 + 37 * i);
	memcpy(expected, actual, sizeof(actual));
	pack_reference(expected, gray, x, y, width, polarity, st7306);
	if (st7306)
		st7306_pack_row(actual, gray, x, y, width, page_size, polarity);
	else
		st7305_pack_row(actual, gray, x, y, width, page_size, polarity);
	if (memcmp(actual, expected, sizeof(actual))) {
		fprintf(stderr, "Row mismatch: x=%u y=%u width=%u polarity=%u st7306=%d\n",
			x, y, width, (unsigned int)polarity, st7306);
		exit(EXIT_FAILURE);
	}
}

static void check_panel(int st7306)
{
	u8 gray[max_width];
	unsigned int row_width = st7306 ? page_size * 2 : max_width;

	for (unsigned int y = 2; y <= 5; y++) {
		u8 polarity = y < 4 ? 0 : 255;

		/* Cover every bit pattern across two groups, including edge-only rows. */
		for (unsigned int pattern = 0; pattern < 256; pattern++) {
			for (unsigned int i = 0; i < 8; i++)
				gray[i] = (pattern & (1U << i)) ? 128 : 127;
			for (unsigned int x = 8; x < 12; x++)
				for (unsigned int width = 0; width <= 8; width++)
					check_row(x, y, width, polarity, gray, st7306);
		}

		/* Cover full rows and spans ending at the last byte of a page. */
		for (unsigned int i = 0; i < row_width; i++)
			gray[i] = (u8)(i * 71 + 43);
		for (unsigned int x = 0; x < row_width; x++)
			check_row(x, y, row_width - x, polarity, gray, st7306);
	}
}

static void check_page_windows(void)
{
	enum { pages = 8 };
	u8 sent[pages * page_size] = { 0 }, pixels[sizeof(sent)];

	/* All change patterns and subwindows, including empty damage. */
	for (unsigned int bits = 0; bits < (1U << pages); bits++) {
		memset(pixels, 0, sizeof(pixels));
		for (unsigned int p = 0; p < pages; p++)
			if (bits & (1U << p))
				pixels[p * page_size + (p % 2 ? page_size - 1 : 0)] = 1;

		for (unsigned int lo = 0; lo <= pages; lo++) {
			for (unsigned int hi = lo; hi <= pages; hi++) {
				unsigned int first = lo, end = hi;
				unsigned int left = hi, right = hi;

				for (unsigned int i = lo * page_size; i < hi * page_size; i++) {
					if (pixels[i] == sent[i])
						continue;
					if (left == hi)
						left = i / page_size;
					right = i / page_size + 1;
				}
				st7305_trim_pages(pixels, sent, page_size, &first, &end);
				if (first != left || end != right) {
					fprintf(stderr, "Page mismatch: bits=%x [%u,%u)\n",
						bits, lo, hi);
					exit(EXIT_FAILURE);
				}
			}
		}
	}
	puts("Page windows match the byte reference");
}

static void check_split_windows(void)
{
	enum { pages = 200 };
	u8 sent[pages * page_size] = { 0 }, pixels[sizeof(sent)] = { 0 };
	struct st7305_window windows[2];
	unsigned int n;

	/* Vary the gap across the split threshold and the full W420 range. */
	for (unsigned int last = 1; last < pages; last++) {
		pixels[0] = pixels[(last + 1) * page_size - 1] = 1;
		n = st7305_page_windows(pixels, sent, page_size, 0, pages, windows);
		if (n != (last < 7 ? 1U : 2U) || windows[0].first != 0 ||
		    windows[n - 1].end != last + 1 ||
		    (n == 2 && (windows[0].end != 1 || windows[1].first != last))) {
			fprintf(stderr, "Incorrect split for pages 0 and %u\n", last);
			exit(EXIT_FAILURE);
		}
		pixels[(last + 1) * page_size - 1] = 0;
	}

	/* Exhaust every 8-page change pattern and damage subwindow. */
	{
		enum { test_pages = 8 };
		u8 small_sent[test_pages * page_size] = { 0 };
		u8 small_pixels[sizeof(small_sent)];

		for (unsigned int bits = 0; bits < (1U << test_pages); bits++) {
			for (unsigned int lo = 0; lo <= test_pages; lo++) {
				for (unsigned int hi = lo; hi <= test_pages; hi++) {
					memset(small_pixels, 0, sizeof(small_pixels));
					for (unsigned int p = 0; p < test_pages; p++)
						if (bits & (1U << p))
							small_pixels[p * page_size + p] = 1;
					n = st7305_page_windows(small_pixels, small_sent,
							       page_size, lo, hi, windows);
					for (unsigned int p = 0; p < test_pages; p++) {
						int changed = !!(bits & (1U << p));
						int covered = 0;

						for (unsigned int w = 0; w < n; w++)
							covered |= p >= windows[w].first &&
								   p < windows[w].end;
						if (changed && p >= lo && p < hi && !covered)
							exit(EXIT_FAILURE);
					}
				}
			}
		}
	}

	/* Ignore page 0 outside damage and skip the longer of two gaps. */
	memset(pixels, 0, sizeof(pixels));
	pixels[9 * page_size] = pixels[91 * page_size] = pixels[199 * page_size] = 1;
	n = st7305_page_windows(pixels, sent, page_size, 4, pages, windows);
	if (n != 2 || windows[0].first != 9 || windows[0].end != 92 ||
	    windows[1].first != 199 || windows[1].end != 200) {
		fprintf(stderr, "Incorrect windows around the longest gap\n");
		exit(EXIT_FAILURE);
	}
	puts("W420 split page windows match the expected ranges");
}

static void check_xrgb_pack(void)
{
	u8 row[4 * max_width], gray[max_width];
	u8 expected[buffer_size], actual[buffer_size];

	for (unsigned int i = 0; i < max_width; i++) {
		u8 *p = row + 4 * i;

		p[0] = i * 73;
		p[1] = i * 31;
		p[2] = i * 11;
		p[3] = i;
		if (i < 2) {
			p[0] = 127 + i;
			p[1] = p[2] = 128;
		}
		gray[i] = (3 * p[2] + 6 * p[1] + p[0]) / 10 >= 128 ? 255 : 0;
	}

	for (unsigned int y = 2; y <= 5; y++) {
		for (unsigned int x = 0; x <= max_width; x++) {
			for (unsigned int width = 0; width <= max_width - x; width++) {
				for (unsigned int pol = 0; pol < 2; pol++) {
					u8 polarity = pol ? 255 : 0;

					for (unsigned int i = 0; i < sizeof(actual); i++)
						actual[i] = (u8)(0xa5 + 37 * i);
					memcpy(expected, actual, sizeof(actual));
					pack_reference(expected, gray + x, x, y, width,
						       polarity, 0);
					st7305_pack_xrgb(actual, row + 4 * x, x, y,
							 width, page_size, polarity);
					if (memcmp(actual, expected, sizeof(actual))) {
						fprintf(stderr, "XRGB mismatch at %u,%u width %u polarity %u\n",
							x, y, width, pol);
						exit(EXIT_FAILURE);
					}
				}
			}
		}
	}
}

int main(void)
{
	check_panel(0);
	check_xrgb_pack();
	check_page_windows();
	check_split_windows();
	check_panel(1);
	puts("ST7305/ST7306 row packing matches the pixel reference");
	return 0;
}
