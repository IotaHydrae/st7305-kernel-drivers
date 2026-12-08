#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dither.h"

static void reference(const u8 *src, u8 *dst, int width, int height)
{
	static const int neighbors[][2] = {
		{ 1, 0 }, { 2, 0 }, { -1, 1 }, { 0, 1 }, { 1, 1 }, { 0, 2 },
	};
	int *errors = calloc((size_t)width * height, sizeof(*errors));

	if (!errors) {
		perror("calloc");
		exit(EXIT_FAILURE);
	}
	for (int y = 0; y < height; y++) {
		for (int x = 0; x < width; x++) {
			int index = y * width + x;
			int value = src[index] + errors[index];
			int pixel = value >= 128 ? 255 : 0;
			int error = (value - pixel) / 8;

			dst[index] = pixel;
			for (size_t i = 0; i < sizeof(neighbors) / sizeof(neighbors[0]); i++) {
				int nx = x + neighbors[i][0], ny = y + neighbors[i][1];

				if (nx >= 0 && nx < width && ny < height)
					errors[ny * width + nx] += error;
			}
		}
	}
	free(errors);
}

static void check(int width, int height, int pattern)
{
	size_t size = (size_t)width * height;
	u8 *src = malloc(size), *expected = malloc(size), *actual = malloc(size);
	int *storage = calloc((size_t)width * 3, sizeof(*storage));
	int *errors[3];
	uint32_t random = 0x456789ab;

	if (!src || !expected || !actual || !storage) {
		perror("allocation");
		exit(EXIT_FAILURE);
	}
	errors[0] = storage;
	errors[1] = storage + width;
	errors[2] = storage + width * 2;
	for (size_t i = 0; i < size; i++) {
		random = random * 1664525u + 1013904223u;
		src[i] = pattern == 0 ? 0 : pattern == 1 ? 255 : random >> 24;
	}
	reference(src, expected, width, height);
	memcpy(actual, src, size);
	for (int y = 0; y < height; y++) {
		int *old = errors[0];

		dither_atkinson_row(actual + y * width, width, errors);
		errors[0] = errors[1];
		errors[1] = errors[2];
		errors[2] = old;
		memset(old, 0, (size_t)width * sizeof(*old));
	}
	if (memcmp(expected, actual, size)) {
		fprintf(stderr, "Mismatch for %dx%d pattern %d\n", width, height, pattern);
		exit(EXIT_FAILURE);
	}
	if ((pattern == 0 || pattern == 1) && memcmp(src, actual, size)) {
		fprintf(stderr, "Black/white changed for %dx%d\n", width, height);
		exit(EXIT_FAILURE);
	}
	free(storage);
	free(actual);
	free(expected);
	free(src);
}

int main(void)
{
	static const int sizes[][2] = {
		{ 1, 1 }, { 1, 7 }, { 2, 2 }, { 3, 5 }, { 8, 1 },
		{ 17, 19 }, { 300, 96 }, { 300, 400 },
	};

	for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++)
		for (int pattern = 0; pattern < 3; pattern++)
			check(sizes[i][0], sizes[i][1], pattern);
	puts("Atkinson reference comparison passed");
	return 0;
}
