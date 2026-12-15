/* SPDX-License-Identifier: GPL-2.0+ */
#ifndef ST7305_ROTATION_H
#define ST7305_ROTATION_H

#include <drm/drm_rect.h>

enum st7305_rotation_axes {
	ST7305_SWAP_AXES = 1 << 0,
	ST7305_FLIP_PANEL_X = 1 << 1,
	ST7305_FLIP_PANEL_Y = 1 << 2,
};

/* Swap logical axes first, then flip in native panel coordinates. */
static inline unsigned int st7305_rotation_axes(unsigned int rotation)
{
	switch (rotation) {
	case 90:
		return ST7305_SWAP_AXES | ST7305_FLIP_PANEL_Y;
	case 180:
		return ST7305_FLIP_PANEL_X | ST7305_FLIP_PANEL_Y;
	case 270:
		return ST7305_SWAP_AXES | ST7305_FLIP_PANEL_X;
	default: /* probe accepts only quarter turns */
		return 0;
	}
}

static inline void st7305_rect_to_panel(struct drm_rect *rect,
					unsigned int rotation, int width, int height)
{
	unsigned int axes = st7305_rotation_axes(rotation);
	struct drm_rect src = *rect;

	if (axes & ST7305_SWAP_AXES)
		src = (struct drm_rect){ rect->y1, rect->x1, rect->y2, rect->x2 };
	*rect = src;
	if (axes & ST7305_FLIP_PANEL_X) {
		rect->x1 = width - src.x2;
		rect->x2 = width - src.x1;
	}
	if (axes & ST7305_FLIP_PANEL_Y) {
		rect->y1 = height - src.y2;
		rect->y2 = height - src.y1;
	}
}

struct st7305_fb_walk {
	ptrdiff_t offset;
	ptrdiff_t pixel_step;
	ptrdiff_t row_step;
};

/* Byte steps in the logical framebuffer when walking native panel rows. */
static inline struct st7305_fb_walk
st7305_fb_walk(const struct drm_rect *panel, unsigned int rotation,
	       int width, int height, ptrdiff_t pitch, ptrdiff_t cpp)
{
	unsigned int axes = st7305_rotation_axes(rotation);
	ptrdiff_t x_step = axes & ST7305_SWAP_AXES ? pitch : cpp;
	ptrdiff_t y_step = axes & ST7305_SWAP_AXES ? cpp : pitch;
	int x = panel->x1;
	int y = panel->y1;
	struct st7305_fb_walk walk;

	/* Reverse the panel flips; the steps already account for the swap. */
	if (axes & ST7305_FLIP_PANEL_X) {
		x = width - 1 - x;
		walk.pixel_step = -x_step;
	} else {
		walk.pixel_step = x_step;
	}
	if (axes & ST7305_FLIP_PANEL_Y) {
		y = height - 1 - y;
		walk.row_step = -y_step;
	} else {
		walk.row_step = y_step;
	}
	walk.offset = x * x_step + y * y_step;
	return walk;
}

#endif
