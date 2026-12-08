#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <drm.h>
#include <drm_mode.h>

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

	if (argc != 2) {
		fprintf(stderr, "Usage: %s /dev/dri/cardN\n", argv[0]);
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
