/* SPDX-License-Identifier: GPL-2.0+ */
#ifndef ST7305_PACK_H
#define ST7305_PACK_H

#include <linux/types.h>
#include <linux/string.h>

/* All page ranges use an exclusive end. */
struct st7305_window {
	unsigned int first, end;
};

static inline void st7305_trim_pages(const u8 *pixels, const u8 *sent,
				     unsigned int size, unsigned int *first,
				     unsigned int *end)
{
	while (*first < *end) {
		unsigned int off = *first * size;

		if (memcmp(pixels + off, sent + off, size))
			break;
		(*first)++;
	}
	while (*end > *first + 1) {
		unsigned int off = (*end - 1) * size;

		if (memcmp(pixels + off, sent + off, size))
			break;
		(*end)--;
	}
}

/*
 * At 10 MHz six W420 pages cost 360 us. Amortize a second RASET/RAMWR
 * over at least that much data, and bound command overhead to one split.
 */
static inline unsigned int st7305_page_windows(const u8 *pixels, const u8 *sent,
					       unsigned int size, unsigned int first,
					       unsigned int end, struct st7305_window windows[2])
{
	const unsigned int min_gap = 6;
	unsigned int p, gap = 0, longest = 0, split = 0;

	st7305_trim_pages(pixels, sent, size, &first, &end);
	if (first == end)
		return 0;

	windows[0] = (struct st7305_window){ first, end };
	if (end - first < min_gap + 2)
		return 1;

	/* The first and last pages are already known to differ. */
	for (p = first + 1; p < end - 1; p++) {
		if (memcmp(pixels + p * size, sent + p * size, size)) {
			gap = 0;
			continue;
		}
		if (++gap > longest) {
			longest = gap;
			split = p + 1;
		}
	}
	if (longest < min_gap)
		return 1;

	windows[0].end = split - longest;
	windows[1] = (struct st7305_window){ split, end };
	return 2;
}

/* XRGB8888 is B,G,R,X in memory. */
static __always_inline unsigned int st7305_white(const u8 *p)
{
	return 3 * p[2] + 6 * p[1] + p[0] >= 1280;
}

static inline void st7305_pack_xrgb_edge(u8 *dst, const u8 *row,
					 unsigned int slot, unsigned int count,
					 unsigned int parity, u8 polarity)
{
	u8 mask = 0, bits = 0;
	unsigned int shift = 7 - 2 * slot - parity;
	unsigned int i;

	for (i = 0; i < count; i++) {
		mask |= 1U << (shift - 2 * i);
		bits |= st7305_white(row + 4 * i) << (shift - 2 * i);
	}
	*dst = (*dst & ~mask) | (bits ^ (polarity & mask));
}

static inline void st7305_pack_xrgb(u8 *dst, const u8 *row, unsigned int x,
				    unsigned int y, unsigned int width,
				    u8 page_size, u8 polarity)
{
	unsigned int parity = y & 1;
	unsigned int slot = x & 3;
	u8 mask = 0xaa >> parity;
	u8 invert = polarity & mask;

	if (!width)
		return;

	dst += (y >> 1) * page_size + (x >> 2);
	if (slot) {
		unsigned int count = 4 - slot;

		if (count > width)
			count = width;
		st7305_pack_xrgb_edge(dst, row, slot, count, parity, polarity);
		dst++;
		row += 4 * count;
		width -= count;
	}

	for (; width >= 4; width -= 4, row += 16, dst++) {
		u8 bits = (st7305_white(row) << 7) | (st7305_white(row + 4) << 5) |
			  (st7305_white(row + 8) << 3) | (st7305_white(row + 12) << 1);

		*dst = (*dst & ~mask) | ((bits >> parity) ^ invert);
	}

	if (width)
		st7305_pack_xrgb_edge(dst, row, 0, width, parity, polarity);
}

/* Update only the requested columns of one row in a shared page byte. */
static inline void st7305_pack_edge(u8 *dst, const u8 *gray,
				    unsigned int slot, unsigned int count,
				    unsigned int parity, u8 polarity)
{
	u8 mask = 0, bits = 0;
	unsigned int shift = 7 - 2 * slot - parity;
	unsigned int i;

	for (i = 0; i < count; i++) {
		mask |= 1U << (shift - 2 * i);
		bits |= (gray[i] >> 7) << (shift - 2 * i);
	}
	*dst = (*dst & ~mask) | (bits ^ (polarity & mask));
}

static inline void st7305_pack_row(u8 *dst, const u8 *gray,
				   unsigned int x, unsigned int y,
				   unsigned int width, u8 page_size, u8 polarity)
{
	unsigned int parity = y & 1;
	unsigned int slot = x & 3;
	u8 mask = 0xaa >> parity;
	u8 invert = polarity & mask;

	if (!width)
		return;

	/* Two rows share each byte; even rows occupy bits 7, 5, 3, 1. */
	dst += (y >> 1) * page_size + (x >> 2);
	if (slot) {
		unsigned int count = 4 - slot;

		if (count > width)
			count = width;
		st7305_pack_edge(dst, gray, slot, count, parity, polarity);
		dst++;
		gray += count;
		width -= count;
	}

	while (width >= 4) {
		u8 bits = (gray[0] & 0x80) | ((gray[1] & 0x80) >> 2) |
			  ((gray[2] & 0x80) >> 4) | ((gray[3] & 0x80) >> 6);

		*dst = (*dst & ~mask) | ((bits >> parity) ^ invert);
		dst++;
		gray += 4;
		width -= 4;
	}

	if (width)
		st7305_pack_edge(dst, gray, 0, width, parity, polarity);
}

static inline void st7306_pack_row(u8 *dst, const u8 *gray,
				   unsigned int x, unsigned int y,
				   unsigned int width, u8 page_size, u8 polarity)
{
	unsigned int parity = y & 1;
	u8 mask = 0xaa >> parity;
	u8 invert = polarity & 0x80 ? mask : 0;

	if (!width)
		return;

	/* Each of two pixels uses a duplicated bit within the row mask. */
	dst += (y >> 1) * page_size + (x >> 1);
	if (x & 1) {
		u8 edge = mask & 0x0f;

		*dst = (*dst & ~edge) | (-((*gray++ ^ polarity) >> 7) & edge);
		dst++;
		width--;
	}
	while (width >= 2) {
		u8 bits = ((gray[0] & 0x80) | ((gray[1] & 0x80) >> 4)) >> parity;

		*dst = (*dst & ~mask) | ((bits | (bits >> 2)) ^ invert);
		dst++;
		gray += 2;
		width -= 2;
	}
	if (width) {
		u8 edge = mask & 0xf0;

		*dst = (*dst & ~edge) | (-((*gray ^ polarity) >> 7) & edge);
	}
}

#endif
