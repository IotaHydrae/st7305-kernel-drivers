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
#include "st7305-rotation.h"

#define DRV_NAME "st7305"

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

	int (*init)(struct st7305 *st7305);
	int (*post_init)(struct st7305 *st7305);
	void (*draw_pixel)(u8 *dst, uint x, uint y, u8 left_offset,
			   u8 page_size, u8 gray);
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

struct st7305_dbi_context {
	struct mipi_dbi *dbi;
	int accum_err;
};

/* Stop sending commands after the first failed write. */
#define st7305_dbi_command_multi(ctx, cmd, seq...) \
	do { \
		struct st7305_dbi_context *__ctx = (ctx); \
		if (!__ctx->accum_err) \
			__ctx->accum_err = mipi_dbi_command(__ctx->dbi, cmd, ##seq); \
	} while (0)

static int st7305_default_init(struct st7305 *st7305)
{
	struct st7305_dbi_context ctx = { .dbi = st7305->dbi };
	const u8 *caset = st7305->desc->caset;
	const u8 *raset = st7305->desc->raset;

	st7305_reset(ctx.dbi);

	st7305_dbi_command_multi(&ctx, 0xd1, 0x01); /* Enable booster */
	st7305_dbi_command_multi(&ctx, 0xc0, 0x12, 0x0a); /* Gate voltage */

	/* Source voltages: VSHP, VSLP, VSHN, VSLN */
	st7305_dbi_command_multi(&ctx, 0xc1, 0x3c, 0x3e, 0x3c, 0x3c);
	st7305_dbi_command_multi(&ctx, 0xc2, 0x23, 0x21, 0x23, 0x23);
	st7305_dbi_command_multi(&ctx, 0xc4, 0x5a, 0x5c, 0x5a, 0x5a);
	st7305_dbi_command_multi(&ctx, 0xc5, 0x37, 0x35, 0x37, 0x37);

	st7305_dbi_command_multi(&ctx, 0xd8, 0x80, 0xe9);
	st7305_dbi_command_multi(&ctx, 0xb2, 0x02); /* Frame rate */

	/* Gate equalization in HPM and LPM */
	st7305_dbi_command_multi(&ctx, 0xb3, 0xe5, 0xf6, 0x17, 0x77, 0x77,
				 0x77, 0x77, 0x77, 0x77, 0x71);
	st7305_dbi_command_multi(&ctx, 0xb4, 0x05, 0x46, 0x77, 0x77, 0x77,
				 0x77, 0x76, 0x45);
	st7305_dbi_command_multi(&ctx, 0x62, 0x32, 0x03, 0x1f); /* Gate timing */
	st7305_dbi_command_multi(&ctx, 0xb7, 0x13); /* Enable source EQ */

	st7305_dbi_command_multi(&ctx, MIPI_DCS_EXIT_SLEEP_MODE);
	if (ctx.accum_err)
		return ctx.accum_err;
	msleep(120);

	st7305_dbi_command_multi(&ctx, 0xc9, 0x00); /* Select source voltage */

	st7305_dbi_command_multi(&ctx, MIPI_DCS_SET_ADDRESS_MODE,
				 ST7305_MADCTL_MX | ST7305_MADCTL_GS);
	st7305_dbi_command_multi(&ctx, MIPI_DCS_SET_PIXEL_FORMAT, 0x11);
	st7305_dbi_command_multi(&ctx, 0xb9, 0x20); /* Gamma mode */
	st7305_dbi_command_multi(&ctx, 0xb8, 0x29); /* Panel setting */

	st7305_dbi_command_multi(&ctx, MIPI_DCS_SET_COLUMN_ADDRESS, caset[0], caset[1]);
	st7305_dbi_command_multi(&ctx, MIPI_DCS_SET_PAGE_ADDRESS, raset[0], raset[1]);

	st7305_dbi_command_multi(&ctx, 0xd0, 0xff); /* Auto power down */
	st7305_dbi_command_multi(&ctx, MIPI_DCS_EXIT_IDLE_MODE); /* High power mode */
	st7305_dbi_command_multi(&ctx, 0xbb, 0x4f); /* Enable RAM clear */

	if (st7305->te)
		st7305_dbi_command_multi(&ctx, MIPI_DCS_SET_TEAR_ON, 0x00);
	else
		st7305_dbi_command_multi(&ctx, MIPI_DCS_SET_TEAR_OFF);

	st7305_dbi_command_multi(&ctx, MIPI_DCS_ENTER_INVERT_MODE);
	st7305_dbi_command_multi(&ctx, MIPI_DCS_SET_DISPLAY_ON);
	if (ctx.accum_err)
		return ctx.accum_err;

	return st7305->desc->post_init(st7305);
}

static void st7305_panel_enable(struct st7305 *st7305)
{
	int ret;

	memset(st7305->dbidev->tx_buf, 0, st7305->desc->bufsize);
	st7305->needs_full_refresh = true;
	st7305->te_timed_out = false;
	if (st7305->desc->init)
		ret = st7305->desc->init(st7305);
	else
		ret = st7305_default_init(st7305);
	st7305->panel_ready = !ret;
	if (ret)
		dev_err_ratelimited(st7305->dev, "Failed to initialize panel: %d\n", ret);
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

static inline void st7305_draw_pixel(u8 *dst, uint x, uint y, u8 left_offset,
				     u8 page_size, u8 gray)
{
	uint new_x = x + left_offset;
	u32 byte_idx = ((y >> 1) * page_size) + (new_x >> 2);
	u32 bit_idx = ((new_x & 3) << 1) | (y & 1);
	u8 mask = BIT(7 - bit_idx);
	u8 set = (gray >> 7) * mask;

	dst[byte_idx] = (dst[byte_idx] & ~mask) | set;
}

static inline void st7306_draw_pixel(u8 *dst, uint x, uint y, u8 left_offset,
				     u8 page_size, u8 gray)
{
	uint new_x = x + left_offset;

	uint real_x = new_x >> 1;
	uint real_y = y >> 1;
	uint byte_idx = real_y * page_size + real_x;

	uint y_bit = y & 1;
	uint x_bit = new_x & 1;

	uint base_bit = (x_bit << 2) + y_bit;
	u8 mask = BIT(7 - base_bit) | BIT(5 - base_bit);

	u8 val = dst[byte_idx];
	u8 on = -(gray >> 7); // (gray>>7)=0|1 -> 0x00|0xFF

	dst[byte_idx] = (val & ~mask) | (on & mask);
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
	__le32 *line = st7305->scanline;
	u8 polarity = desc->set_bit_is_black ? 0xff : 0;
	u8 *gray = (u8 *)line;
	struct st7305_fb_walk walk;
	int *errors[3];
	const u8 *src;
	unsigned int x;
	int y;

	walk = st7305_fb_walk(clip, dbidev->rotation, mode->hdisplay,
			      mode->vdisplay, fb->pitches[0], sizeof(*line));
	src = (const u8 *)vaddr + fb->offsets[0] + walk.offset;

	if (dither_type == DITHER_TYPE_ATKINSON) {
		memset(st7305->dither_errors, 0, 3 * width * sizeof(*errors[0]));
		errors[0] = st7305->dither_errors;
		errors[1] = errors[0] + width;
		errors[2] = errors[1] + width;
	}

	for (y = clip->y1; y < clip->y2; y++) {
		const u8 *row = src + (y - clip->y1) * walk.row_step;

		if (walk.pixel_step == (ptrdiff_t)sizeof(*line)) {
			memcpy(line, row, width * sizeof(*line));
		} else {
			for (x = 0; x < width; x++)
				memcpy(&line[x], row + (ptrdiff_t)x * walk.pixel_step,
				       sizeof(*line));
		}
		/* Compact the row in place. Each gray byte replaces data already read. */
		for (x = 0; x < width; x++) {
			u32 pixel = le32_to_cpu(line[x]);
			u8 r = pixel >> 16;
			u8 g = pixel >> 8;
			u8 b = pixel;

			gray[x] = (3 * r + 6 * g + b) / 10;
		}
		if (dither_type == DITHER_TYPE_ATKINSON) {
			int *old = errors[0];

			dither_atkinson_row(gray, width, errors);
			errors[0] = errors[1];
			errors[1] = errors[2];
			errors[2] = old;
			memset(errors[2], 0, width * sizeof(*errors[2]));
		} else if (dither_type != DITHER_TYPE_NONE) {
			dither_gray8_row_to_bw(dither_type, gray, width, clip->x1, y);
		}

		for (x = 0; x < width; x++)
			desc->draw_pixel(dst, clip->x1 + x, y, desc->left_offset,
					 desc->page_size, gray[x] ^ polarity);
	}
}

static int st7305_buf_copy(void *dst, struct drm_framebuffer *fb,
			   struct drm_rect *clip, u8 dither_type)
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

	st7305_xrgb8888_to_mono(dst, src, fb, clip, dither_type);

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

static void st7305_fb_dirty(struct drm_framebuffer *fb, struct drm_rect *rect,
			    u8 dither_type)
{
	struct mipi_dbi_dev *dbidev = drm_to_mipi_dbi_dev(fb->dev);
	struct mipi_dbi *dbi = &dbidev->dbi;
	struct st7305 *st7305 = dbi_to_st7305(&dbidev->dbi);
	const struct st7305_panel_desc *desc;
	u8 *pixels = (u8 *)dbidev->tx_buf;
	size_t len;
	int ret;
	int idx;

	if (!drm_dev_enter(fb->dev, &idx))
		return;
	if (READ_ONCE(st7305->removing))
		goto out;

	if (!st7305->panel_ready) {
		st7305_panel_enable(st7305);
		if (!st7305->panel_ready)
			goto out;
	}

	DRM_DEBUG_KMS("Flushing [FB:%d] " DRM_RECT_FMT "\n", fb->base.id,
		      DRM_RECT_ARG(rect));

	ret = st7305_buf_copy(dbidev->tx_buf, fb, rect, dither_type);
	if (ret)
		goto err_msg;

	desc = st7305->desc;
	len = desc->bufsize;
	if (desc->partial_refresh) {
		unsigned int first_page = rect->y1 / 2;
		unsigned int end_page = DIV_ROUND_UP(rect->y2, 2);

		ret = mipi_dbi_command(dbi, MIPI_DCS_SET_PAGE_ADDRESS,
				       desc->raset[0] + first_page,
				       desc->raset[0] + end_page - 1);
		if (ret)
			goto err_msg;

		pixels += first_page * desc->page_size;
		len = (end_page - first_page) * desc->page_size;
	}

	st7305_wait_te(st7305);
	if (READ_ONCE(st7305->removing))
		goto out;

	ret = mipi_dbi_command_buf(dbi, MIPI_DCS_WRITE_MEMORY_START, pixels, len);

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
	if (st7305->needs_full_refresh)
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
	struct drm_rect rect;

	if (!pipe->crtc.state->active || !fb)
		return;

	if (st7305_requires_full_refresh(st7305, dither_type)) {
		rect.x1 = 0;
		rect.y1 = 0;
		rect.x2 = fb->width;
		rect.y2 = fb->height;
	} else if (!drm_atomic_helper_damage_merged(old_state, state, &rect)) {
		return;
	}

	st7305_rect_to_panel(&rect, dbidev->rotation, mode->hdisplay,
			     mode->vdisplay);
	st7305_fb_dirty(fb, &rect, dither_type);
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

static int ydp154h008_v3_post_init(struct st7305 *st7305)
{
	struct st7305_dbi_context ctx = { .dbi = st7305->dbi };

	st7305_dbi_command_multi(&ctx, 0xd6, 0x17, 0x02); /* Load NVM */
	/* Gate voltage (VGH 12 V, VGL -6 V) and source voltages */
	st7305_dbi_command_multi(&ctx, 0xc0, 0x08, 0x02);
	st7305_dbi_command_multi(&ctx, 0xc1, 0x19, 0x19, 0x19, 0x19);
	st7305_dbi_command_multi(&ctx, 0xc2, 0x31, 0x31, 0x31, 0x31);
	st7305_dbi_command_multi(&ctx, 0xc4, 0x19, 0x19, 0x19, 0x19);
	st7305_dbi_command_multi(&ctx, 0xc5, 0x27, 0x27, 0x27, 0x27);
	st7305_dbi_command_multi(&ctx, 0xb0, 0x32); /* 200 gate lines */

	return ctx.accum_err;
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
	.draw_pixel = st7305_draw_pixel,
};

static int ydp213h001_v3_post_init(struct st7305 *st7305)
{
	struct st7305_dbi_context ctx = { .dbi = st7305->dbi };

	st7305_dbi_command_multi(&ctx, 0xd6, 0x17, 0x02); /* Load NVM */
	st7305_dbi_command_multi(&ctx, 0xc0, 0x0e, 0x05); /* Gate voltage */
	st7305_dbi_command_multi(&ctx, 0xb0, 0x3f); /* 252 gate lines */

	return ctx.accum_err;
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
	.draw_pixel = st7305_draw_pixel,
};

static int ydp290h001_v3_post_init(struct st7305 *st7305)
{
	struct st7305_dbi_context ctx = { .dbi = st7305->dbi };

	st7305_dbi_command_multi(&ctx, 0xd6, 0x17, 0x02); /* Load NVM */
	st7305_dbi_command_multi(&ctx, 0xd8, 0xa6, 0xe9);
	st7305_dbi_command_multi(&ctx, 0xb2, 0x12); /* HPM 32 Hz, LPM 1 Hz */
	st7305_dbi_command_multi(&ctx, 0xb0, 0x60); /* 384 gate lines */

	return ctx.accum_err;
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
	.draw_pixel = st7305_draw_pixel,
};

static int w420hc018mono_12z_init(struct st7305 *st7305)
{
	const struct st7305_panel_desc *desc = st7305->desc;
	struct mipi_dbi *dbi = st7305->dbi;
	struct st7305_dbi_context ctx = { .dbi = dbi };

	gpiod_set_raw_value_cansleep(dbi->reset, 1);
	usleep_range(10000, 11000);
	st7305_reset(dbi);

	st7305_dbi_command_multi(&ctx, 0xd6, 0x17, 0x02); /* Load NVM */
	st7305_dbi_command_multi(&ctx, 0xd1, 0x01); /* Enable booster */

	/* Gate and source voltages */
	st7305_dbi_command_multi(&ctx, 0xc0, 0x11, 0x04);
	st7305_dbi_command_multi(&ctx, 0xc1, 0x41, 0x41, 0x41, 0x41);
	st7305_dbi_command_multi(&ctx, 0xc2, 0x19, 0x19, 0x19, 0x19);
	st7305_dbi_command_multi(&ctx, 0xc4, 0x41, 0x41, 0x41, 0x41);
	st7305_dbi_command_multi(&ctx, 0xc5, 0x19, 0x19, 0x19, 0x19);

	/* Oscillator and frame rate (HPM 32 Hz, LPM 1 Hz) */
	st7305_dbi_command_multi(&ctx, 0xd8, 0xa6, 0xe9);
	st7305_dbi_command_multi(&ctx, 0xb2, 0x12);

	/* Gate equalization in HPM and LPM */
	st7305_dbi_command_multi(&ctx, 0xb3, 0xe5, 0xf6, 0x05, 0x46, 0x77,
				 0x77, 0x77, 0x77, 0x76, 0x45);
	st7305_dbi_command_multi(&ctx, 0xb4, 0x05, 0x46, 0x77, 0x77, 0x77,
				 0x77, 0x76, 0x45);

	/* Gate timing, source equalization and 400 gate lines */
	st7305_dbi_command_multi(&ctx, 0x62, 0x32, 0x03, 0x1f);
	st7305_dbi_command_multi(&ctx, 0xb7, 0x13);
	st7305_dbi_command_multi(&ctx, 0xb0, 0x64);

	st7305_dbi_command_multi(&ctx, MIPI_DCS_EXIT_SLEEP_MODE);
	if (ctx.accum_err)
		return ctx.accum_err;
	msleep(255);

	/* Display format and polarity */
	st7305_dbi_command_multi(&ctx, 0xc9, 0x00);
	st7305_dbi_command_multi(&ctx, MIPI_DCS_SET_ADDRESS_MODE,
				 ST7305_W420_ADDRESS_MODE);
	st7305_dbi_command_multi(&ctx, MIPI_DCS_SET_PIXEL_FORMAT, 0x11);
	st7305_dbi_command_multi(&ctx, 0xb9, 0x20);
	st7305_dbi_command_multi(&ctx, 0xb8, 0x29);
	st7305_dbi_command_multi(&ctx, MIPI_DCS_EXIT_INVERT_MODE);

	st7305_dbi_command_multi(&ctx, MIPI_DCS_SET_COLUMN_ADDRESS,
				 desc->caset[0], desc->caset[1]);
	st7305_dbi_command_multi(&ctx, MIPI_DCS_SET_PAGE_ADDRESS,
				 desc->raset[0], desc->raset[1]);

	if (st7305->te)
		st7305_dbi_command_multi(&ctx, MIPI_DCS_SET_TEAR_ON, 0x00);
	else
		st7305_dbi_command_multi(&ctx, MIPI_DCS_SET_TEAR_OFF);

	st7305_dbi_command_multi(&ctx, 0xd0, 0xff); /* Auto power down */
	st7305_dbi_command_multi(&ctx, MIPI_DCS_EXIT_IDLE_MODE); /* High power mode */
	st7305_dbi_command_multi(&ctx, MIPI_DCS_SET_DISPLAY_ON);

	return ctx.accum_err;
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
	.draw_pixel = st7305_draw_pixel,
};

static int ydp420h001_v3_post_init(struct st7305 *st7305)
{
	struct st7305_dbi_context ctx = { .dbi = st7305->dbi };

	st7305_dbi_command_multi(&ctx, 0xd6, 0x17, 0x02); /* Load NVM */
	/* Gate and source voltages */
	st7305_dbi_command_multi(&ctx, 0xc0, 0x11, 0x04);
	st7305_dbi_command_multi(&ctx, 0xc1, 0x37, 0x37, 0x37, 0x37);
	st7305_dbi_command_multi(&ctx, 0xc2, 0x19, 0x19, 0x19, 0x19);
	st7305_dbi_command_multi(&ctx, 0xc4, 0x41, 0x41, 0x41, 0x41);
	st7305_dbi_command_multi(&ctx, 0xc5, 0x19, 0x19, 0x19, 0x19);
	st7305_dbi_command_multi(&ctx, 0xb0, 0x64); /* 400 gate lines */

	return ctx.accum_err;
}

#undef st7305_dbi_command_multi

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
	.draw_pixel = st7306_draw_pixel,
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
	st7305->scanline = devm_kmalloc_array(dev, width, sizeof(*st7305->scanline),
					      GFP_KERNEL);
	if (!st7305->scanline)
		return -ENOMEM;
	st7305->dither_errors = devm_kmalloc_array(dev, 3 * width,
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
