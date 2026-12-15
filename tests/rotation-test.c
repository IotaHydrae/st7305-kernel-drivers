#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>

#include "st7305-rotation.h"

enum { panel_width = 5, panel_height = 3 };

struct rotation_case {
	unsigned int angle;
	int width, height;
	const char *pixels;
};

static struct drm_rect expected_panel_rect(const struct rotation_case *test,
					    const struct drm_rect *source)
{
	struct drm_rect panel = { panel_width, panel_height, 0, 0 };

	for (int y = source->y1; y < source->y2; y++) {
		for (int x = source->x1; x < source->x2; x++) {
			int pixel = test->pixels[y * test->width + x] - 'A';
			int px = pixel % panel_width;
			int py = pixel / panel_width;

			if (px < panel.x1)
				panel.x1 = px;
			if (py < panel.y1)
				panel.y1 = py;
			if (px >= panel.x2)
				panel.x2 = px + 1;
			if (py >= panel.y2)
				panel.y2 = py + 1;
		}
	}

	return panel;
}

static void expect_rect(unsigned int angle, const char *direction,
			const struct drm_rect *input, const struct drm_rect *actual,
			const struct drm_rect *expected)
{
	if (actual->x1 == expected->x1 && actual->y1 == expected->y1 &&
	    actual->x2 == expected->x2 && actual->y2 == expected->y2)
		return;

	fprintf(stderr,
		"%u degrees, %s [%d,%d)-[%d,%d): got [%d,%d)-[%d,%d), expected [%d,%d)-[%d,%d)\n",
		angle, direction, input->x1, input->y1, input->x2, input->y2,
		actual->x1, actual->y1, actual->x2, actual->y2,
		expected->x1, expected->y1, expected->x2, expected->y2);
	exit(EXIT_FAILURE);
}

static void check_walk(const struct rotation_case *test, const struct drm_rect *panel)
{
	enum { cpp = 4, pitch = 24 };
	char framebuffer[5 * pitch] = { 0 };
	struct st7305_fb_walk walk = st7305_fb_walk(panel, test->angle,
						   panel_width, panel_height,
						   pitch, cpp);

	for (int y = 0; y < test->height; y++)
		for (int x = 0; x < test->width; x++)
			framebuffer[y * pitch + x * cpp] = test->pixels[y * test->width + x];

	for (int y = panel->y1; y < panel->y2; y++) {
		for (int x = panel->x1; x < panel->x2; x++) {
			ptrdiff_t offset = walk.offset + (y - panel->y1) * walk.row_step +
					   (x - panel->x1) * walk.pixel_step;
			char expected = 'A' + y * panel_width + x;

			if (offset >= 0 && offset < test->height * pitch &&
			    framebuffer[offset] == expected)
				continue;
			fprintf(stderr, "%u degrees, panel pixel (%d,%d): offset %td did not read %c\n",
				test->angle, x, y, offset, expected);
			exit(EXIT_FAILURE);
		}
	}
}

static void check_rect(const struct rotation_case *test, struct drm_rect logical)
{
	struct drm_rect panel = expected_panel_rect(test, &logical);
	struct drm_rect actual = logical;

	st7305_rect_to_panel(&actual, test->angle, panel_width, panel_height);
	expect_rect(test->angle, "logical to panel", &logical, &actual, &panel);

	check_walk(test, &panel);
}

static void check_rotation(const struct rotation_case *test)
{
	for (int y1 = 0; y1 < test->height; y1++)
		for (int x1 = 0; x1 < test->width; x1++)
			for (int y2 = y1 + 1; y2 <= test->height; y2++)
				for (int x2 = x1 + 1; x2 <= test->width; x2++)
					check_rect(test, (struct drm_rect){ x1, y1, x2, y2 });
}

int main(void)
{
	/* Each letter labels one physical pixel, with A at the top left. */
	static const struct rotation_case cases[] = {
		{ 0, 5, 3, "ABCDE"
			   "FGHIJ"
			   "KLMNO" },
		{ 90, 3, 5, "KFA"
			    "LGB"
			    "MHC"
			    "NID"
			    "OJE" },
		{ 180, 5, 3, "ONMLK"
			     "JIHGF"
			     "EDCBA" },
		{ 270, 3, 5, "EJO"
			     "DIN"
			     "CHM"
			     "BGL"
			     "AFK" },
	};

	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
		check_rotation(&cases[i]);
	puts("Rotation rectangle and framebuffer stride checks passed for 0, 90, 180 and 270 degrees");
	return 0;
}
