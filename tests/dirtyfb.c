#define _POSIX_C_SOURCE 200809L
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <drm.h>
#include <drm_fourcc.h>
#include <drm_mode.h>

#define W420_SPI "/sys/bus/spi/devices/spi0.0"

static int read_counter(const char *path, unsigned long long *value)
{
	FILE *file = fopen(path, "r");
	int ok;

	if (!file) {
		perror(path);
		return -1;
	}
	ok = fscanf(file, "%llu", value) == 1;
	fclose(file);
	if (!ok)
		fprintf(stderr, "Cannot read %s\n", path);
	return ok ? 0 : -1;
}

static int check_transfer(int fd, uint32_t fb_id, struct drm_clip_rect *clips,
			  unsigned int count, unsigned int expected)
{
	struct drm_mode_fb_dirty_cmd update = {
		.fb_id = fb_id, .clips_ptr = (uintptr_t)clips, .num_clips = count,
	};
	const char *path = W420_SPI "/statistics/bytes_tx";
	unsigned long long before, after;

	if (read_counter(path, &before))
		return -1;
	if (ioctl(fd, DRM_IOCTL_MODE_DIRTYFB, &update) < 0) {
		perror("submit clips");
		return -1;
	}
	if (read_counter(path, &after))
		return -1;
	if (after - before != expected) {
		fprintf(stderr, "%u clips: sent %llu SPI bytes, expected %u\n",
			count, after - before, expected);
		return -1;
	}
	return 0;
}

static int check_clips(int fd, uint32_t fb_id)
{
	struct drm_mode_fb_cmd2 fb = { .fb_id = fb_id };
	struct drm_mode_map_dumb map = { 0 };
	struct drm_mode_fb_dirty_cmd full = { .fb_id = fb_id };
	struct drm_clip_rect clips[DRM_MODE_FB_DIRTY_MAX_CLIPS];
	struct drm_clip_rect gap = { 150, 201, 151, 202 };
	const unsigned int counts[] = { 8, 9, DRM_MODE_FB_DIRTY_MAX_CLIPS, 3 };
	const unsigned int inside = 200 * 300 + 151, outside = 201 * 300 + 150;
	unsigned long long dither;
	uint32_t *pixels, saved_inside, saved_outside;
	sigset_t blocked, previous;
	int ret = EXIT_FAILURE;

	if (read_counter(W420_SPI "/config/dither_type", &dither))
		return EXIT_FAILURE;
	if (ioctl(fd, DRM_IOCTL_MODE_GETFB2, &fb) < 0) {
		perror("get framebuffer");
		return EXIT_FAILURE;
	}
	if ((dither != 0 && dither != 5) || fb.width != 300 || fb.height != 400 ||
	    fb.pixel_format != DRM_FORMAT_XRGB8888 || fb.pitches[0] != 1200 ||
	    fb.offsets[0] || fb.modifier[0] || !fb.handles[0]) {
		fputs("Expected linear W420 300x400 XRGB8888, offset 0, dither 0 or 5\n", stderr);
		return EXIT_FAILURE;
	}
	map.handle = fb.handles[0];
	if (ioctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &map) < 0) {
		perror("map framebuffer");
		return EXIT_FAILURE;
	}
	pixels = mmap(NULL, fb.pitches[0] * fb.height, PROT_READ | PROT_WRITE,
		      MAP_SHARED, fd, map.offset);
	if (pixels == MAP_FAILED) {
		perror("mmap framebuffer");
		return EXIT_FAILURE;
	}

	/* Defer termination until both pixels are restored. */
	sigemptyset(&blocked);
	sigaddset(&blocked, SIGINT);
	sigaddset(&blocked, SIGTERM);
	if (sigprocmask(SIG_BLOCK, &blocked, &previous)) {
		perror("block signals");
		goto unmap;
	}
	saved_inside = pixels[inside];
	saved_outside = pixels[outside];
	pixels[inside] = pixels[outside] = 0;
	if (ioctl(fd, DRM_IOCTL_MODE_DIRTYFB, &full) < 0) {
		perror("prime framebuffer");
		goto restore;
	}

	for (size_t i = 0; i < sizeof(counts) / sizeof(*counts); i++) {
		unsigned int count = counts[i];
		/* Desktop gray 128 is black at both test pixels and white at (0, 0). */
		uint32_t dark = dither == 5 ? 0x808080 : 0;
		uint32_t color = i % 2 ? dark : 0xffffff;

		if (count == 3) {
			/* Overlaps exceed the bounding area, leaving a one-column gap. */
			clips[0] = (struct drm_clip_rect){ 0, 0, 150, 400 };
			clips[1] = (struct drm_clip_rect){ 151, 0, 300, 400 };
			clips[2] = (struct drm_clip_rect){ 0, 0, 300, 199 };
		} else {
			for (unsigned int k = 0; k < count - 2; k++)
				clips[k] = (struct drm_clip_rect){ k, 0, k + 1, 1 };
			clips[count - 2] = (struct drm_clip_rect){ 299, 399, 300, 400 };
			clips[count - 1] = (struct drm_clip_rect){ 151, 200, 152, 201 };
		}

		/* Both pixels share a byte. One page costs 75 data + 4 command bytes. */
		pixels[outside] = color;
		if (check_transfer(fd, fb_id, clips, count, 0))
			goto restore;
		pixels[inside] = color;
		if (check_transfer(fd, fb_id, clips, count, 79) ||
		    check_transfer(fd, fb_id, &gap, 1, 79))
			goto restore;
	}
	ret = EXIT_SUCCESS;
restore:
	pixels[inside] = saved_inside;
	pixels[outside] = saved_outside;
	if (ioctl(fd, DRM_IOCTL_MODE_DIRTYFB, &full) < 0) {
		perror("restore framebuffer");
		ret = EXIT_FAILURE;
	}
	sigprocmask(SIG_SETMASK, &previous, NULL);
unmap:
	munmap(pixels, fb.pitches[0] * fb.height);
	return ret;
}

int main(int argc, char **argv)
{
	uint32_t crtcs[8];
	struct drm_mode_card_res resources = {
		.crtc_id_ptr = (uintptr_t)crtcs,
		.count_crtcs = sizeof(crtcs) / sizeof(crtcs[0]),
	};
	struct drm_mode_crtc crtc = { 0 };
	struct drm_mode_fb_dirty_cmd update = { 0 };
	int fd, ret = EXIT_FAILURE;

	if (argc != 2 && (argc != 3 || strcmp(argv[2], "--check-clips"))) {
		fprintf(stderr, "Usage: %s /dev/dri/cardN [--check-clips]\n", argv[0]);
		return EXIT_FAILURE;
	}
	fd = open(argv[1], O_RDWR);
	if (fd < 0) {
		perror("open DRM device");
		return EXIT_FAILURE;
	}
	if (ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &resources) < 0) {
		perror("get DRM resources");
		goto out;
	}
	if (resources.count_crtcs != 1) {
		fprintf(stderr, "Expected exactly one CRTC, found %u\n",
			resources.count_crtcs);
		goto out;
	}
	crtc.crtc_id = crtcs[0];
	if (ioctl(fd, DRM_IOCTL_MODE_GETCRTC, &crtc) < 0) {
		perror("get DRM CRTC");
		goto out;
	}
	if (!crtc.fb_id) {
		fprintf(stderr, "DRM CRTC has no framebuffer\n");
		goto out;
	}
	if (argc == 3) {
		ret = check_clips(fd, crtc.fb_id);
		if (ret == EXIT_SUCCESS)
			puts("W420 sparse and overlapping clip checks passed");
		goto out;
	}
	update.fb_id = crtc.fb_id;
	if (ioctl(fd, DRM_IOCTL_MODE_DIRTYFB, &update) < 0) {
		perror("refresh DRM framebuffer");
		goto out;
	}
	ret = EXIT_SUCCESS;
out:
	close(fd);
	return ret;
}
