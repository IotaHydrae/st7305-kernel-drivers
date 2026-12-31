// SPDX-License-Identifier: GPL-2.0+
/*
 * DRM driver for display panels connected to a Sitronix st7305
 * display controller in SPI mode.
 *
 * This driver is inspired by:
 *   https://github.com/DuRuofu/esp-idf-st7305-Ink-screen
 *
 * Copyright (c) 2025 DuRuofu <duruofu@qq.com>
 * Copyright (c) 2025 Wooden Chair <hua.zheng@embeddedboys.com>
 */

#include <linux/atomic.h>
#include <linux/backlight.h>
#include <linux/bitmap.h>
#include <linux/delay.h>
#include <linux/dma-buf.h>
#include <linux/gpio/consumer.h>
#include <linux/module.h>
#include <linux/property.h>
#include <linux/spi/spi.h>
#include <linux/wait.h>
#include <video/mipi_display.h>

#include <drm/drm_atomic_helper.h>
#include <drm/drm_damage_helper.h>
#include <drm/drm_drv.h>
#include <drm/drm_fb_cma_helper.h>
#include <drm/drm_fb_helper.h>
#include <drm/drm_framebuffer.h>
#include <drm/drm_gem_cma_helper.h>
#include <drm/drm_gem_framebuffer_helper.h>
#include <drm/drm_managed.h>
#include <drm/drm_mipi_dbi.h>
#include <drm/drm_modeset_lock.h>
#include <drm/drm_rect.h>

#include "dither.h"
#include "st7305-pack.h"
#include "st7305-rotation.h"

#define DRV_NAME "st7305"
#define ST7305_BATCH_ROWS 2

/* TE period is 62.5 ms at the slowest HPM rate (16 Hz); allow a few frames. */
#define ST7305_TE_TIMEOUT_MS 200

#define ST7305_MADCTL_MY BIT(7) // Page Address Order
#define ST7305_MADCTL_MX BIT(6) // Column Address Order
#define ST7305_MADCTL_MV BIT(5) // Page/Column Order
#define ST7305_W420_ADDRESS_MODE 0x48 /* Mirror columns, data order */
#define ST7305_MADCTL_GS BIT(3) // Data refresh Bottom to Top

struct st7305 {
	struct device *dev;
	struct mipi_dbi_dev *dbidev;
	struct mipi_dbi *dbi;
	struct drm_device *drm;

	struct gpio_desc *te;
	atomic_t te_seq;
	wait_queue_head_t te_wq;
	bool te_timed_out;
	bool removing;

	u8 dither_type;
	u8 last_dither_type;
	bool panel_ready;
	bool needs_full_refresh;
	__le32 *scanline;
	int *dither_errors;
	u8 *sent_pages;

	const struct st7305_panel_desc *desc;
};

struct st7305_panel_desc {
	const struct drm_display_mode *mode;

	u8 caset[2]; // column address start->end
	u8 raset[2]; // row address start->end

	u8 left_offset; // offset pixels from the left

	u8 page_size; // each page contains two rows
	u8 page_count;

	size_t bufsize;
	bool set_bit_is_black;
	bool partial_refresh;

	void (*init)(struct st7305 *st7305);
	void (*post_init)(struct st7305 *st7305);
	void (*pack_row)(u8 *dst, const u8 *gray, unsigned int x,
			 unsigned int y, unsigned int width, u8 page_size,
			 u8 polarity);
};

static inline struct st7305 *dbi_to_st7305(struct mipi_dbi *dbi)
{
	return spi_get_drvdata(dbi->spi);
}

static inline struct st7305 *dbidev_to_st7305(struct mipi_dbi_dev *dbidev)
{
	return dbi_to_st7305(&dbidev->dbi);
}

/*
 * The device tree node may specify the wrong GPIO
 * active behavior, hard-coded as low active here
 */
static inline void st7305_reset(struct mipi_dbi *dbi)
{
	gpiod_set_raw_value(dbi->reset, 0);
	msleep(10);
	gpiod_set_raw_value(dbi->reset, 1);
	msleep(10);
}

static irqreturn_t st7305_irq_handler(int irq, void *dev_id)
{
	struct st7305 *st7305 = (struct st7305 *)dev_id;

	atomic_inc(&st7305->te_seq);
	wake_up(&st7305->te_wq);
	return IRQ_HANDLED;
}

static void st7305_default_init(struct st7305 *st7305)
{
	struct mipi_dbi *dbi = st7305->dbi;
	const u8 *caset = st7305->desc->caset;
	const u8 *raset = st7305->desc->raset;

	st7305_reset(dbi);

	mipi_dbi_command(dbi, 0xd1, 0x01); /* Enable booster */
	mipi_dbi_command(dbi, 0xc0, 0x12, 0x0a); /* Gate voltage */

	/* Source voltages: VSHP, VSLP, VSHN, VSLN */
	mipi_dbi_command(dbi, 0xc1, 0x3c, 0x3e, 0x3c, 0x3c);
	mipi_dbi_command(dbi, 0xc2, 0x23, 0x21, 0x23, 0x23);
	mipi_dbi_command(dbi, 0xc4, 0x5a, 0x5c, 0x5a, 0x5a);
	mipi_dbi_command(dbi, 0xc5, 0x37, 0x35, 0x37, 0x37);

	mipi_dbi_command(dbi, 0xd8, 0x80, 0xe9);
	mipi_dbi_command(dbi, 0xb2, 0x02); /* Frame rate */

	/* Gate equalization in HPM and LPM */
	mipi_dbi_command(dbi, 0xb3, 0xe5, 0xf6, 0x17, 0x77, 0x77,
			 0x77, 0x77, 0x77, 0x77, 0x71);
	mipi_dbi_command(dbi, 0xb4, 0x05, 0x46, 0x77, 0x77, 0x77,
			 0x77, 0x76, 0x45);
	mipi_dbi_command(dbi, 0x62, 0x32, 0x03, 0x1f); /* Gate timing */
	mipi_dbi_command(dbi, 0xb7, 0x13); /* Enable source EQ */

	mipi_dbi_command(dbi, MIPI_DCS_EXIT_SLEEP_MODE);
	msleep(120);

	mipi_dbi_command(dbi, 0xc9, 0x00); /* Select source voltage */

	mipi_dbi_command(dbi, MIPI_DCS_SET_ADDRESS_MODE,
			 ST7305_MADCTL_MX | ST7305_MADCTL_GS);
	mipi_dbi_command(dbi, MIPI_DCS_SET_PIXEL_FORMAT, 0x11);
	mipi_dbi_command(dbi, 0xb9, 0x20); /* Gamma mode */
	mipi_dbi_command(dbi, 0xb8, 0x29); /* Panel setting */

	mipi_dbi_command(dbi, MIPI_DCS_SET_COLUMN_ADDRESS, caset[0], caset[1]);
	mipi_dbi_command(dbi, MIPI_DCS_SET_PAGE_ADDRESS, raset[0], raset[1]);

	mipi_dbi_command(dbi, 0xd0, 0xff); /* Auto power down */
	mipi_dbi_command(dbi, MIPI_DCS_EXIT_IDLE_MODE); /* High power mode */
	mipi_dbi_command(dbi, 0xbb, 0x4f); /* Enable RAM clear */

	if (st7305->te)
		mipi_dbi_command(dbi, MIPI_DCS_SET_TEAR_ON, 0x00);
	else
		mipi_dbi_command(dbi, MIPI_DCS_SET_TEAR_OFF);

	mipi_dbi_command(dbi, MIPI_DCS_ENTER_INVERT_MODE);
	mipi_dbi_command(dbi, MIPI_DCS_SET_DISPLAY_ON);

	st7305->desc->post_init(st7305);
}

static void st7305_panel_enable(struct st7305 *st7305)
{
	memset(st7305->dbidev->tx_buf, 0, st7305->desc->bufsize);
	st7305->needs_full_refresh = true;
	st7305->te_timed_out = false;

	/* Panel setup is best effort; send the whole initialization sequence. */
	if (st7305->desc->init)
		st7305->desc->init(st7305);
	else
		st7305_default_init(st7305);
	st7305->panel_ready = true;
}

static void st7305_pipe_enable(struct drm_simple_display_pipe *pipe,
			       struct drm_crtc_state *crtc_state,
			       struct drm_plane_state *plane_state)
{
	struct mipi_dbi_dev *dbidev = drm_to_mipi_dbi_dev(pipe->crtc.dev);
	int idx;

	if (!drm_dev_enter(pipe->crtc.dev, &idx))
		return;
	st7305_panel_enable(dbidev_to_st7305(dbidev));
	drm_dev_exit(idx);
}

static void st7305_pipe_disable(struct drm_simple_display_pipe *pipe)
{
	struct mipi_dbi_dev *dbidev = drm_to_mipi_dbi_dev(pipe->crtc.dev);
	struct mipi_dbi *dbi = &dbidev->dbi;
	struct st7305 *st7305 = dbidev_to_st7305(dbidev);

	DRM_DEBUG_KMS("\n");

	st7305->panel_ready = false;
	mipi_dbi_command(dbi, MIPI_DCS_SET_DISPLAY_OFF);
}

static void st7305_xrgb8888_to_mono(u8 *dst, const void *vaddr,
				    struct drm_framebuffer *fb,
				    const struct drm_rect *clip, u8 dither_type)
{
	struct mipi_dbi_dev *dbidev = drm_to_mipi_dbi_dev(fb->dev);
	struct st7305 *st7305 = dbidev_to_st7305(dbidev);
	const struct st7305_panel_desc *desc = st7305->desc;
	const struct drm_display_mode *mode = desc->mode;
	unsigned int width = drm_rect_width(clip);
	unsigned int cached = 0;
	__le32 *line = st7305->scanline;
	u8 polarity = desc->set_bit_is_black ? 0xff : 0;
	u8 *gray;
	struct st7305_fb_walk walk;
	int *errors[3];
	const u8 *src;
	unsigned int x;
	int y;

	walk = st7305_fb_walk(clip, dbidev->rotation, mode->hdisplay,
			      mode->vdisplay, fb->pitches[0], sizeof(*line));
	src = (const u8 *)vaddr + fb->offsets[0] + walk.offset;

	if (dither_type == DITHER_TYPE_ATKINSON) {
		unsigned int stride = width + 1;

		memset(st7305->dither_errors, 0, 2 * stride * sizeof(*errors[0]));
		errors[0] = st7305->dither_errors + 1;
		errors[1] = errors[0] + stride;
		errors[2] = errors[1] + stride;
		errors[2][-1] = 0;
	}

	for (y = clip->y1; y < clip->y2; y++) {
		const u8 *row = src + (y - clip->y1) * walk.row_step;

		if (cached) {
			line += width;
			cached--;
		} else if (walk.pixel_step == (ptrdiff_t)sizeof(*line)) {
			/* Batch WC reads only when there is no gap between clipped rows. */
			line = st7305->scanline;
			if (walk.row_step == (ptrdiff_t)(width * sizeof(*line)))
				cached = min_t(unsigned int, ST7305_BATCH_ROWS, clip->y2 - y) - 1;
			memcpy(line, row, (cached + 1) * width * sizeof(*line));
		} else {
			for (x = 0; x < width; x++)
				memcpy(&line[x], row + (ptrdiff_t)x * walk.pixel_step,
				       sizeof(*line));
		}
		gray = (u8 *)line;
		if (dither_type == DITHER_TYPE_NONE && desc->pack_row == st7305_pack_row) {
			st7305_pack_xrgb(dst, gray, clip->x1 + desc->left_offset, y,
					 width, desc->page_size, polarity);
			continue;
		}
		/* Compact the row in place. Each output byte replaces data already read. */
		if (dither_type == DITHER_TYPE_NONE) {
			for (x = 0; x < width; x++) {
				u32 pixel = le32_to_cpu(line[x]);
				u8 r = pixel >> 16, g = pixel >> 8, b = pixel;

				/* floor(luma / 10) >= 128 iff luma >= 1280. */
				gray[x] = -(3 * r + 6 * g + b >= 1280);
			}
		} else if (dither_type == DITHER_TYPE_ATKINSON) {
			int *old = errors[0];

			for (x = 0; x < width; x++) {
				u32 pixel = le32_to_cpu(line[x]);
				u8 r = pixel >> 16, g = pixel >> 8, b = pixel;

				gray[x] = (3 * r + 6 * g + b) / 10;
			}
			dither_atkinson_row(gray, width, errors);
			errors[0] = errors[1];
			errors[1] = errors[2];
			errors[2] = old;
		} else {
			dither_xrgb8888_row_to_bw(dither_type, gray, width, clip->x1, y);
		}

		desc->pack_row(dst, gray, clip->x1 + desc->left_offset, y, width,
			       desc->page_size, polarity);
	}
}

struct st7305_damage {
	struct drm_rect bounds;
	struct drm_atomic_helper_damage_iter clips;
	enum {
		ST7305_DAMAGE_SINGLE,
		ST7305_DAMAGE_SPARSE,
		ST7305_DAMAGE_DENSE,
	} type;
};

/* Between consecutive clip edges in Y, every row has the same dirty columns. */
static void st7305_copy_dense(void *dst, const void *src, struct drm_framebuffer *fb,
			      const struct st7305_damage *damage, u8 dither_type)
{
	struct mipi_dbi_dev *dbidev = drm_to_mipi_dbi_dev(fb->dev);
	const struct drm_display_mode *mode = dbidev_to_st7305(dbidev)->desc->mode;
	const struct drm_rect *bounds = &damage->bounds;
	/* A page is at most U8_MAX bytes, with at most four columns per byte. */
	DECLARE_BITMAP(columns, 4 * U8_MAX);
	struct drm_rect run = { };
	unsigned int x1, x2;
	int y, next;

	for (y = bounds->y1; y < bounds->y2; y = next) {
		struct drm_atomic_helper_damage_iter iter = damage->clips;
		struct drm_rect clip;

		next = bounds->y2;
		bitmap_zero(columns, bounds->x2);
		drm_atomic_for_each_plane_damage(&iter, &clip) {
			st7305_rect_to_panel(&clip, dbidev->rotation, mode->hdisplay,
					     mode->vdisplay);
			if (clip.y2 <= y)
				continue;
			if (clip.y1 > y) {
				next = min(next, clip.y1);
				continue;
			}
			next = min(next, clip.y2);
			bitmap_set(columns, clip.x1, drm_rect_width(&clip));
		}

		bitmap_for_each_set_region(columns, x1, x2, bounds->x1, bounds->x2) {
			/* Keep adjacent full-width rows eligible for batched reads. */
			if (run.y2 == y && run.x1 == x1 && run.x2 == x2) {
				run.y2 = next;
				continue;
			}
			if (run.y2)
				st7305_xrgb8888_to_mono(dst, src, fb, &run, dither_type);
			run = (struct drm_rect){ x1, y, x2, next };
		}
	}
	if (run.y2)
		st7305_xrgb8888_to_mono(dst, src, fb, &run, dither_type);
}

static int st7305_buf_copy(void *dst, struct drm_framebuffer *fb,
			   const struct st7305_damage *damage, u8 dither_type)
{
	struct drm_gem_cma_object *cma_obj = drm_fb_cma_get_gem_obj(fb, 0);
	struct dma_buf_attachment *import_attach = cma_obj->base.import_attach;
	void *src = cma_obj->vaddr;
	int ret;

	if (import_attach) {
		ret = dma_buf_begin_cpu_access(import_attach->dmabuf,
					       DMA_FROM_DEVICE);
		if (ret)
			return ret;
	}

	if (damage->type == ST7305_DAMAGE_SINGLE) {
		st7305_xrgb8888_to_mono(dst, src, fb, &damage->bounds, dither_type);
	} else if (damage->type == ST7305_DAMAGE_SPARSE) {
		struct mipi_dbi_dev *dbidev = drm_to_mipi_dbi_dev(fb->dev);
		const struct drm_display_mode *mode = dbidev_to_st7305(dbidev)->desc->mode;
		struct drm_atomic_helper_damage_iter iter = damage->clips;
		struct drm_rect clip;

		drm_atomic_for_each_plane_damage(&iter, &clip) {
			st7305_rect_to_panel(&clip, dbidev->rotation, mode->hdisplay,
					     mode->vdisplay);
			st7305_xrgb8888_to_mono(dst, src, fb, &clip, dither_type);
		}
	} else {
		st7305_copy_dense(dst, src, fb, damage, dither_type);
	}

	if (import_attach)
		return dma_buf_end_cpu_access(import_attach->dmabuf, DMA_FROM_DEVICE);

	return 0;
}

static void st7305_wait_te(struct st7305 *st7305)
{
	int seq;

	/* Retry TE only after the panel is reinitialized. */
	if (!st7305->te || st7305->te_timed_out)
		return;

	seq = atomic_read(&st7305->te_seq);

	/* An IRQ after the snapshot counts even if it arrives before we sleep. */
	if (wait_event_timeout(st7305->te_wq,
			       READ_ONCE(st7305->removing) ||
			       atomic_read(&st7305->te_seq) != seq,
			       msecs_to_jiffies(ST7305_TE_TIMEOUT_MS)))
		return;
	if (READ_ONCE(st7305->removing))
		return;

	st7305->te_timed_out = true;
	dev_warn(st7305->dev,
		 "TE wait timed out after %d ms; skipping TE until panel reinit\n",
		 ST7305_TE_TIMEOUT_MS);
}

static void st7305_fb_dirty(struct drm_framebuffer *fb,
			    const struct st7305_damage *damage, u8 dither_type)
{
	const struct drm_rect *rect = &damage->bounds;
	struct mipi_dbi_dev *dbidev = drm_to_mipi_dbi_dev(fb->dev);
	struct mipi_dbi *dbi = &dbidev->dbi;
	struct st7305 *st7305 = dbi_to_st7305(&dbidev->dbi);
	const struct st7305_panel_desc *desc = st7305->desc;
	struct st7305_window windows[2];
	u8 *frame = (u8 *)dbidev->tx_buf;
	unsigned int window_count = 1;
	unsigned int i;
	int ret;
	int idx;

	if (!drm_dev_enter(fb->dev, &idx))
		return;
	if (READ_ONCE(st7305->removing))
		goto out;

	if (!st7305->panel_ready)
		st7305_panel_enable(st7305);

	DRM_DEBUG_KMS("Flushing [FB:%d] " DRM_RECT_FMT "\n", fb->base.id,
		      DRM_RECT_ARG(rect));

	ret = st7305_buf_copy(dbidev->tx_buf, fb, damage, dither_type);
	if (ret)
		goto err_msg;

	if (desc->partial_refresh) {
		unsigned int first_page = rect->y1 / 2;
		unsigned int end_page = DIV_ROUND_UP(rect->y2, 2);

		windows[0] = (struct st7305_window){ first_page, end_page };
		/* A successful full transfer seeds the optional page cache. */
		if (st7305->sent_pages && !st7305->needs_full_refresh &&
		    dither_type == st7305->last_dither_type) {
			window_count = st7305_page_windows(frame, st7305->sent_pages,
							   desc->page_size, first_page,
							   end_page, windows);
			if (!window_count)
				goto out;
		}
	}

	for (i = 0; i < window_count; i++) {
		size_t offset = 0, len = desc->bufsize;

		if (READ_ONCE(st7305->removing))
			goto out;
		if (desc->partial_refresh) {
			ret = mipi_dbi_command(dbi, MIPI_DCS_SET_PAGE_ADDRESS,
					       desc->raset[0] + windows[i].first,
					       desc->raset[0] + windows[i].end - 1);
			if (ret)
				goto err_msg;

			offset = windows[i].first * desc->page_size;
			len = (windows[i].end - windows[i].first) * desc->page_size;
		}

		/* Both windows belong to the same TE interval. */
		if (!i)
			st7305_wait_te(st7305);
		if (READ_ONCE(st7305->removing))
			goto out;

		ret = mipi_dbi_command_buf(dbi, MIPI_DCS_WRITE_MEMORY_START,
					   frame + offset, len);
		if (ret)
			goto err_msg;
		if (st7305->sent_pages)
			memcpy(st7305->sent_pages + offset, frame + offset, len);
	}

err_msg:
	st7305->needs_full_refresh = ret != 0;
	if (ret)
		dev_err_ratelimited(st7305->dev, "Failed to update display: %d\n", ret);
	else
		st7305->last_dither_type = dither_type;

out:
	drm_dev_exit(idx);
}

static bool st7305_requires_full_refresh(const struct st7305 *st7305,
					 u8 dither_type)
{
	if (!st7305->panel_ready || st7305->needs_full_refresh)
		return true;

	if (dither_type != st7305->last_dither_type)
		return true;

	switch (dither_type) {
	case DITHER_TYPE_NONE:
		return false;
	case DITHER_TYPE_ATKINSON:
		/* Error diffusion must start at the top-left corner. */
		return true;
	default:
		return !st7305->desc->partial_refresh;
	}
}

static void st7305_pipe_update(struct drm_simple_display_pipe *pipe,
			       struct drm_plane_state *old_state)
{
	struct mipi_dbi_dev *dbidev = drm_to_mipi_dbi_dev(pipe->crtc.dev);
	struct st7305 *st7305 = dbidev_to_st7305(dbidev);
	struct drm_plane_state *state = pipe->plane.state;
	struct drm_framebuffer *fb = state->fb;
	const struct drm_display_mode *mode = st7305->desc->mode;
	u8 dither_type = READ_ONCE(st7305->dither_type);
	struct st7305_damage damage;
	struct drm_rect *rect = &damage.bounds;
	bool full;

	if (!pipe->crtc.state->active || !fb)
		return;

	damage.type = ST7305_DAMAGE_SINGLE;
	full = st7305_requires_full_refresh(st7305, dither_type);
	if (full) {
		*rect = (struct drm_rect){ 0, 0, fb->width, fb->height };
	} else if (!drm_atomic_helper_damage_merged(old_state, state, rect)) {
		return;
	}

	if (!full && drm_plane_get_damage_clips_count(state) > 1) {
		struct drm_atomic_helper_damage_iter iter;
		struct drm_rect clip;
		int remaining = drm_rect_width(rect) * drm_rect_height(rect);

		drm_atomic_helper_damage_iter_init(&damage.clips, old_state, state);
		iter = damage.clips;
		damage.type = ST7305_DAMAGE_SPARSE;
		drm_atomic_for_each_plane_damage(&iter, &clip) {
			if (drm_rect_equals(&clip, rect)) {
				damage.type = ST7305_DAMAGE_SINGLE;
				break;
			}
			/* Overlap can exhaust the area budget while leaving holes. */
			remaining -= drm_rect_width(&clip) * drm_rect_height(&clip);
			if (remaining <= 0) {
				damage.type = ST7305_DAMAGE_DENSE;
				break;
			}
		}
	}
	st7305_rect_to_panel(rect, dbidev->rotation, mode->hdisplay, mode->vdisplay);
	st7305_fb_dirty(fb, &damage, dither_type);
}

static const u32 st7305_formats[] = {
	DRM_FORMAT_XRGB8888,
};

static const struct drm_simple_display_pipe_funcs st7305_pipe_funcs = {
	.enable = st7305_pipe_enable,
	.disable = st7305_pipe_disable,
	.update = st7305_pipe_update,
	.prepare_fb = drm_gem_fb_simple_display_pipe_prepare_fb,
};

static const struct drm_mode_config_helper_funcs st7305_mode_config_helpers = {
	/* Initialize the panel and enable TE before the first memory write. */
	.atomic_commit_tail = drm_atomic_helper_commit_tail_rpm,
};

static ssize_t dither_type_show(struct device *dev,
				struct device_attribute *attr, char *buf)
{
	struct st7305 *st7305 = dev_get_drvdata(dev);
	return scnprintf(buf, PAGE_SIZE, "%u\n", READ_ONCE(st7305->dither_type));
}

static ssize_t dither_type_store(struct device *dev,
				 struct device_attribute *attr, const char *buf,
				 size_t count)
{
	struct st7305 *st7305 = dev_get_drvdata(dev);
	struct drm_plane *plane = &st7305->dbidev->pipe.plane;
	struct drm_framebuffer *fb;
	unsigned long val;
	int ret;

	ret = kstrtoul(buf, 10, &val);
	if (ret)
		return ret;

	if (val >= DITHER_TYPE_MAX)
		return -EINVAL;

	ret = drm_modeset_lock_single_interruptible(&plane->mutex);
	if (ret)
		return ret;

	WRITE_ONCE(st7305->dither_type, val);
	fb = plane->state->fb;
	if (fb)
		drm_framebuffer_get(fb);
	drm_modeset_unlock(&plane->mutex);

	if (fb) {
		/* The DRM commit takes the plane lock again. */
		ret = drm_atomic_helper_dirtyfb(fb, NULL, 0, 0, NULL, 0);
		drm_framebuffer_put(fb);
		if (ret)
			return ret;
	}

	return count;
}

static DEVICE_ATTR_RW(dither_type);

static struct attribute *st7305_attrs[] = {
	&dev_attr_dither_type.attr,
	NULL,
};

static const struct attribute_group st7305_attr_group = {
	.name = "config",
	.attrs = st7305_attrs
};

static void ydp154h008_v3_post_init(struct st7305 *st7305)
{
	struct mipi_dbi *dbi = st7305->dbi;

	mipi_dbi_command(dbi, 0xd6, 0x17, 0x02); /* Load NVM */
	/* Gate voltage (VGH 12 V, VGL -6 V) and source voltages */
	mipi_dbi_command(dbi, 0xc0, 0x08, 0x02);
	mipi_dbi_command(dbi, 0xc1, 0x19, 0x19, 0x19, 0x19);
	mipi_dbi_command(dbi, 0xc2, 0x31, 0x31, 0x31, 0x31);
	mipi_dbi_command(dbi, 0xc4, 0x19, 0x19, 0x19, 0x19);
	mipi_dbi_command(dbi, 0xc5, 0x27, 0x27, 0x27, 0x27);
	mipi_dbi_command(dbi, 0xb0, 0x32); /* 200 gate lines */
}

static const struct drm_display_mode ydp154h008_v3_mode = {
	DRM_SIMPLE_MODE(200, 200, 28, 28),
};

static const struct st7305_panel_desc ydp154h008_v3_desc = {
	.mode = &ydp154h008_v3_mode,

	.caset[0] = 0x16,
	.caset[1] = 0x26,

	.raset[0] = 0x00,
	.raset[1] = 0x63,

	.left_offset = 4,

	.page_size = 51, // 200/8*2=50≈51 (3 bytes per write)
	.page_count = 100, // 200/2=100

	.bufsize = 51 * 100,

	.post_init = ydp154h008_v3_post_init,
	.pack_row = st7305_pack_row,
};

static void ydp213h001_v3_post_init(struct st7305 *st7305)
{
	struct mipi_dbi *dbi = st7305->dbi;

	mipi_dbi_command(dbi, 0xd6, 0x17, 0x02); /* Load NVM */
	mipi_dbi_command(dbi, 0xc0, 0x0e, 0x05); /* Gate voltage */
	mipi_dbi_command(dbi, 0xb0, 0x3f); /* 252 gate lines */
}

static const struct drm_display_mode ydp213h001_v3_mode = {
	DRM_SIMPLE_MODE(122, 250, 24, 49),
};

static const struct st7305_panel_desc ydp213h001_v3_desc = {
	.mode = &ydp213h001_v3_mode,

	.caset[0] = 0x19,
	.caset[1] = 0x23,

	.raset[0] = 0x00,
	.raset[1] = 0x7C,

	.left_offset = 10,

	.page_size = 33, // 122/4=30.5≈33 (3 bytes per write)
	.page_count = 125, // 252/2=125

	.bufsize = 33 * 125,

	.post_init = ydp213h001_v3_post_init,
	.pack_row = st7305_pack_row,
};

static void ydp290h001_v3_post_init(struct st7305 *st7305)
{
	struct mipi_dbi *dbi = st7305->dbi;

	mipi_dbi_command(dbi, 0xd6, 0x17, 0x02); /* Load NVM */
	mipi_dbi_command(dbi, 0xd8, 0xa6, 0xe9);
	mipi_dbi_command(dbi, 0xb2, 0x12); /* HPM 32 Hz, LPM 1 Hz */
	mipi_dbi_command(dbi, 0xb0, 0x60); /* 384 gate lines */
}

static const struct drm_display_mode ydp290h001_v3_mode = {
	DRM_SIMPLE_MODE(168, 384, 29, 67),
};

static const struct st7305_panel_desc ydp290h001_v3_desc = {
	.mode = &ydp290h001_v3_mode,

	.caset[0] = 0x17,
	.caset[1] = 0x24, // 0X24-0X17=14 // 14*4*3=168

	.raset[0] = 0x00,
	.raset[1] = 0xBF, // 192*2=384

	.left_offset = 0,

	.page_size = 42, // 168/8*2=42
	.page_count = 192,

	.bufsize = 42 * 192,

	.post_init = ydp290h001_v3_post_init,
	.pack_row = st7305_pack_row,
};

static void w420hc018mono_12z_init(struct st7305 *st7305)
{
	const struct st7305_panel_desc *desc = st7305->desc;
	struct mipi_dbi *dbi = st7305->dbi;

	gpiod_set_raw_value_cansleep(dbi->reset, 1);
	usleep_range(10000, 11000);
	st7305_reset(dbi);

	mipi_dbi_command(dbi, 0xd6, 0x17, 0x02); /* Load NVM */
	mipi_dbi_command(dbi, 0xd1, 0x01); /* Enable booster */

	/* Gate and source voltages */
	mipi_dbi_command(dbi, 0xc0, 0x11, 0x04);
	mipi_dbi_command(dbi, 0xc1, 0x41, 0x41, 0x41, 0x41);
	mipi_dbi_command(dbi, 0xc2, 0x19, 0x19, 0x19, 0x19);
	mipi_dbi_command(dbi, 0xc4, 0x41, 0x41, 0x41, 0x41);
	mipi_dbi_command(dbi, 0xc5, 0x19, 0x19, 0x19, 0x19);

	/* Oscillator and frame rate (HPM 32 Hz, LPM 1 Hz) */
	mipi_dbi_command(dbi, 0xd8, 0xa6, 0xe9);
	mipi_dbi_command(dbi, 0xb2, 0x12);

	/* Gate equalization in HPM and LPM */
	mipi_dbi_command(dbi, 0xb3, 0xe5, 0xf6, 0x05, 0x46, 0x77,
			 0x77, 0x77, 0x77, 0x76, 0x45);
	mipi_dbi_command(dbi, 0xb4, 0x05, 0x46, 0x77, 0x77, 0x77,
			 0x77, 0x76, 0x45);

	/* Gate timing, source equalization and 400 gate lines */
	mipi_dbi_command(dbi, 0x62, 0x32, 0x03, 0x1f);
	mipi_dbi_command(dbi, 0xb7, 0x13);
	mipi_dbi_command(dbi, 0xb0, 0x64);

	mipi_dbi_command(dbi, MIPI_DCS_EXIT_SLEEP_MODE);
	msleep(255);

	/* Display format and polarity */
	mipi_dbi_command(dbi, 0xc9, 0x00);
	mipi_dbi_command(dbi, MIPI_DCS_SET_ADDRESS_MODE,
			 ST7305_W420_ADDRESS_MODE);
	mipi_dbi_command(dbi, MIPI_DCS_SET_PIXEL_FORMAT, 0x11);
	mipi_dbi_command(dbi, 0xb9, 0x20);
	mipi_dbi_command(dbi, 0xb8, 0x29);
	mipi_dbi_command(dbi, MIPI_DCS_EXIT_INVERT_MODE);

	mipi_dbi_command(dbi, MIPI_DCS_SET_COLUMN_ADDRESS,
			 desc->caset[0], desc->caset[1]);
	mipi_dbi_command(dbi, MIPI_DCS_SET_PAGE_ADDRESS,
			 desc->raset[0], desc->raset[1]);

	if (st7305->te)
		mipi_dbi_command(dbi, MIPI_DCS_SET_TEAR_ON, 0x00);
	else
		mipi_dbi_command(dbi, MIPI_DCS_SET_TEAR_OFF);

	mipi_dbi_command(dbi, 0xd0, 0xff); /* Auto power down */
	mipi_dbi_command(dbi, MIPI_DCS_EXIT_IDLE_MODE); /* High power mode */
	mipi_dbi_command(dbi, MIPI_DCS_SET_DISPLAY_ON);
}

static const struct drm_display_mode w420hc018mono_12z_mode = {
	DRM_SIMPLE_MODE(300, 400, 64, 85),
};

static const struct st7305_panel_desc w420hc018mono_12z_desc = {
	.mode = &w420hc018mono_12z_mode,

	.caset[0] = 0x12,
	.caset[1] = 0x2a,

	.raset[0] = 0x00,
	.raset[1] = 0xC7,

	.page_size = 75,
	.page_count = 200,

	.bufsize = 75 * 200,
	.set_bit_is_black = true,
	.partial_refresh = true,

	.init = w420hc018mono_12z_init,
	.pack_row = st7305_pack_row,
};

static void ydp420h001_v3_post_init(struct st7305 *st7305)
{
	struct mipi_dbi *dbi = st7305->dbi;

	mipi_dbi_command(dbi, 0xd6, 0x17, 0x02); /* Load NVM */
	/* Gate and source voltages */
	mipi_dbi_command(dbi, 0xc0, 0x11, 0x04);
	mipi_dbi_command(dbi, 0xc1, 0x37, 0x37, 0x37, 0x37);
	mipi_dbi_command(dbi, 0xc2, 0x19, 0x19, 0x19, 0x19);
	mipi_dbi_command(dbi, 0xc4, 0x41, 0x41, 0x41, 0x41);
	mipi_dbi_command(dbi, 0xc5, 0x19, 0x19, 0x19, 0x19);
	mipi_dbi_command(dbi, 0xb0, 0x64); /* 400 gate lines */
}

static const struct drm_display_mode ydp420h001_v3_mode = {
	DRM_SIMPLE_MODE(300, 400, 64, 85),
};

static const struct st7305_panel_desc ydp420h001_v3_desc = {
	.mode = &ydp420h001_v3_mode,

	.caset[0] = 0x05,
	.caset[1] = 0x36,

	.raset[0] = 0x00,
	.raset[1] = 0xC7,

	.left_offset = 0,

	.page_size = 150,
	.page_count = 200,

	.bufsize = 150 * 200,

	.post_init = ydp420h001_v3_post_init,

	/*
	 * The ST7306 supports multi-color displays, and while its internal
	 * display RAM layout differs slightly from the ST7305, the two are
	 * otherwise largely compatible.
	 */
	.pack_row = st7306_pack_row,
};

DEFINE_DRM_GEM_CMA_FOPS(st7305_fops);

static struct drm_driver st7305_driver = {
	.driver_features = DRIVER_GEM | DRIVER_MODESET | DRIVER_ATOMIC,
	.fops = &st7305_fops,
	DRM_GEM_CMA_DRIVER_OPS_VMAP,
	.debugfs_init = mipi_dbi_debugfs_init,
	.name = "st7305",
	.desc = "Sitronix ST7305",
	.date = "20251022",
	.major = 1,
	.minor = 0,
};

static const struct of_device_id st7305_of_match[] = {
	{ .compatible = "sitronix,st7305", .data = &ydp290h001_v3_desc },

	/* FIXME: The screen needs to load the driver twice before it can display content. */
	{ .compatible = "osptek,ydp154h008-v3", .data = &ydp154h008_v3_desc },

	/* FIXME: display freezes after a few seconds */
	{ .compatible = "osptek,ydp213h001-v3", .data = &ydp213h001_v3_desc },

	{ .compatible = "osptek,ydp290h001-v3", .data = &ydp290h001_v3_desc },
	{ .compatible = "osptek,ydp420h001-v3", .data = &ydp420h001_v3_desc },
	{ .compatible = "wlk,w290hc019mono-12z", .data = &ydp290h001_v3_desc },
	{ .compatible = "wlk,w420hc018mono-12z",
	  .data = &w420hc018mono_12z_desc },
	{},
};
MODULE_DEVICE_TABLE(of, st7305_of_match);

static const struct spi_device_id st7305_id[] = {
	{ "st7305", (kernel_ulong_t)&ydp290h001_v3_desc },
	{ "ydp154h008-v3", (kernel_ulong_t)&ydp154h008_v3_desc },
	{ "ydp213h001-v3", (kernel_ulong_t)&ydp213h001_v3_desc },
	{ "ydp290h001-v3", (kernel_ulong_t)&ydp290h001_v3_desc },
	{ "ydp420h001-v3", (kernel_ulong_t)&ydp420h001_v3_desc },
	{ "w290hc019mono-12z", (kernel_ulong_t)&ydp290h001_v3_desc },
	{ "w420hc018mono-12z", (kernel_ulong_t)&w420hc018mono_12z_desc },
	{},
};
MODULE_DEVICE_TABLE(spi, st7305_id);

static int st7305_probe(struct spi_device *spi)
{
	const struct drm_display_mode *mode;
	struct device *dev = &spi->dev;
	struct mipi_dbi_dev *dbidev;
	struct drm_device *drm;
	struct st7305 *st7305;
	struct mipi_dbi *dbi;
	struct gpio_desc *dc;
	u16 width;
	u32 rotation = 0;
	size_t bufsize;
	int ret;
	int irq;

	device_property_read_u32(dev, "rotation", &rotation);
	if (rotation != 0 && rotation != 90 && rotation != 180 && rotation != 270)
		return dev_err_probe(dev, -EINVAL, "Unsupported rotation: %u\n",
				     rotation);

	st7305 = devm_kzalloc(dev, sizeof(*st7305), GFP_KERNEL);
	if (!st7305)
		return -ENOMEM;

	dbidev = devm_drm_dev_alloc(dev, &st7305_driver, struct mipi_dbi_dev,
				    drm);
	if (IS_ERR(dbidev))
		return PTR_ERR(dbidev);

	dbi = &dbidev->dbi;
	drm = &dbidev->drm;

	st7305->dev = dev;
	st7305->dbidev = dbidev;
	st7305->drm = drm;
	st7305->dbi = dbi;
	st7305->desc = device_get_match_data(dev);
	if (!st7305->desc) {
		const struct spi_device_id *id = spi_get_device_id(spi);

		if (id)
			st7305->desc = (const struct st7305_panel_desc *)id->driver_data;
	}
	if (!st7305->desc)
		return dev_err_probe(dev, -ENODEV, "No matching panel descriptor\n");

	st7305->dither_type = DITHER_TYPE_NONE;
	// st7305->dither_type = DITHER_TYPE_BAYER_16X16;

	mode = st7305->desc->mode;
	width = mode->hdisplay;
	bufsize = st7305->desc->bufsize;
	if (st7305->desc->partial_refresh)
		st7305->sent_pages = devm_kmalloc(dev, bufsize, GFP_KERNEL);
	st7305->scanline = devm_kmalloc_array(dev, ST7305_BATCH_ROWS * width,
					      sizeof(*st7305->scanline),
					      GFP_KERNEL);
	if (!st7305->scanline)
		return -ENOMEM;
	st7305->dither_errors = devm_kmalloc_array(dev, 3 * (width + 1),
						   sizeof(*st7305->dither_errors), GFP_KERNEL);
	if (!st7305->dither_errors)
		return -ENOMEM;

	dev_info(dev, "bufsize: %zu (bytes)\n", bufsize);

	dbi->reset = devm_gpiod_get(dev, "reset", GPIOD_OUT_LOW);
	if (IS_ERR(dbi->reset)) {
		DRM_DEV_ERROR(dev, "Failed to get gpio 'reset'\n");
		return PTR_ERR(dbi->reset);
	}

	st7305->te = devm_gpiod_get_optional(dev, "te", GPIOD_IN);
	if (IS_ERR(st7305->te))
		return dev_err_probe(dev, PTR_ERR(st7305->te), "Failed to get TE GPIO\n");

	if (st7305->te) {
		dev_info(dev, "Device supports TE\n");
		init_waitqueue_head(&st7305->te_wq);
		atomic_set(&st7305->te_seq, 0);

		irq = gpiod_to_irq(st7305->te);
		if (irq < 0)
			return dev_err_probe(dev, irq, "Failed to get TE IRQ\n");

		ret = devm_request_irq(dev, irq, st7305_irq_handler,
				       IRQF_TRIGGER_RISING, DRV_NAME "-te", st7305);
		if (ret)
			return dev_err_probe(dev, ret, "Failed to request TE IRQ\n");
	}

	/*
	 * we are using 8-bit data, so we are not actually swapping anything,
	 * but setting mipi->swap_bytes makes mipi_dbi_typec3_command() do the
	 * right thing and not use 16-bit transfers (which results in swapped
	 * bytes on little-endian systems and causes out of order data to be
	 * sent to the display).
	 */
	dbi->swap_bytes = true;

	dc = devm_gpiod_get(dev, "dc", GPIOD_OUT_LOW);
	if (IS_ERR(dc)) {
		DRM_DEV_ERROR(dev, "Failed to get gpio 'dc'\n");
		return PTR_ERR(dc);
	}

	ret = mipi_dbi_spi_init(spi, dbi, dc);
	if (ret)
		return ret;

	/* SDO signal is not available on this panel. */
	dbi->read_commands = NULL;

	ret = mipi_dbi_dev_init_with_formats(dbidev, &st7305_pipe_funcs,
					     st7305_formats,
					     ARRAY_SIZE(st7305_formats), mode,
					     rotation, bufsize);
	if (ret)
		return ret;

	drm->mode_config.helper_private = &st7305_mode_config_helpers;
	drm_mode_config_reset(drm);

	spi_set_drvdata(spi, st7305);
	ret = drm_dev_register(drm, 0);
	if (ret)
		return ret;

	drm_fbdev_generic_setup(drm, 0);

	ret = sysfs_create_group(&dev->kobj, &st7305_attr_group);
	if (ret)
		dev_err(dev, "Failed to create device attrs\n");

	dev_info(dev, "%ux%u mipi-dbi@%uMHz, rotation %u - ready\n",
		 dbidev->mode.hdisplay, dbidev->mode.vdisplay,
		 spi->max_speed_hz / 1000000, rotation);

	return 0;
}

static int st7305_remove(struct spi_device *spi)
{
	struct st7305 *st7305 = spi_get_drvdata(spi);
	struct drm_device *drm = st7305->drm;

	DRM_DEBUG_KMS("\n");

	sysfs_remove_group(&st7305->dev->kobj, &st7305_attr_group);

	/* Wake in-flight refreshes before unplug waits for drm_dev_exit(). */
	WRITE_ONCE(st7305->removing, true);
	if (st7305->te)
		wake_up_all(&st7305->te_wq);

	drm_dev_unplug(drm);
	drm_atomic_helper_shutdown(drm);

	return 0;
}

static void st7305_shutdown(struct spi_device *spi)
{
	struct st7305 *st7305 = spi_get_drvdata(spi);
	drm_atomic_helper_shutdown(st7305->drm);
}

static struct spi_driver st7305_spi_driver = {
	.driver =
	{
		.name = DRV_NAME,
		.of_match_table = st7305_of_match,
	},
	.id_table = st7305_id,
	.probe = st7305_probe,
	.remove = st7305_remove,
	.shutdown = st7305_shutdown,
};
module_spi_driver(st7305_spi_driver);

MODULE_DESCRIPTION("Sitronix ST7305 DRM driver");
MODULE_AUTHOR("Wooden Chair <hua.zheng@embeddedboys.com>");
MODULE_LICENSE("GPL");
