#ifndef __DITHER_H
#define __DITHER_H

#include <linux/types.h>

enum {
	DITHER_TYPE_NONE,
	DITHER_TYPE_BAYER_4X4,
	DITHER_TYPE_BAYER_16X16,
	DITHER_TYPE_BLUE_NOISE_32X32,
	DITHER_TYPE_ATKINSON,
	DITHER_TYPE_DESKTOP,
	DITHER_TYPE_MAX,
};

const char *dither_get_name(u8 type);
/* The generic helpers support the stateless threshold-based modes only. */
void dither_gray8_to_bw(u8 type, const u8 *src, u8 *dst, int width, int height);
/* Compact a little-endian XRGB8888 row to one byte per pixel in place. */
void dither_xrgb8888_row_to_bw(u8 type, u8 *row, unsigned int width,
			       unsigned int x, unsigned int y);
void dither_gray8_row_to_bw(u8 type, u8 *gray, unsigned int width,
			    unsigned int x, unsigned int y);
/*
 * Each error row has a writable guard entry at index -1. Start with zero
 * errors, then rotate the three pointers left after each row. The old
 * current row becomes the new last row and is overwritten, not cleared.
 */
void dither_atkinson_row(u8 *gray, unsigned int width, int *errors[3]);

#endif /* __DETHER_H */
