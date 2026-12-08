#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

enum { WIDTH = 300, HEIGHT = 400, STRIPE_WIDTH = 24 };

static volatile sig_atomic_t stop;

static void stop_animation(int signal_number)
{
    (void)signal_number;
    stop = 1;
}

static int transfer_frame(int fb, void *pixels, size_t size, int write_frame)
{
    size_t done = 0;

    if (lseek(fb, 0, SEEK_SET) == -1)
        return -1;
    while (done < size) {
        unsigned char *cursor = (unsigned char *)pixels + done;
        ssize_t count;

        if (write_frame)
            count = write(fb, cursor, size - done);
        else
            count = read(fb, cursor, size - done);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0) {
            if (count == 0)
                errno = EIO;
            return -1;
        }
        done += count;
    }
    return 0;
}

static int animate(int fb, uint32_t *pixels, time_t seconds)
{
    const struct timespec pause = { .tv_nsec = 50000000 };
    struct timespec deadline, now;
    unsigned int frames = 0;

    if (clock_gettime(CLOCK_MONOTONIC, &deadline) == -1)
        return -1;
    deadline.tv_sec += seconds;
    while (!stop) {
        unsigned int phase = (frames * 4) % (2 * STRIPE_WIDTH);

        for (unsigned int x = 0; x < WIDTH; ++x)
            pixels[x] = (x + 2 * STRIPE_WIDTH - phase) % (2 * STRIPE_WIDTH) <
                        STRIPE_WIDTH ? 0xffffffff : 0xff000000;
        for (unsigned int y = 1; y < HEIGHT; ++y)
            memcpy(pixels + y * WIDTH, pixels, WIDTH * sizeof(*pixels));

        if (transfer_frame(fb, pixels, WIDTH * HEIGHT * sizeof(*pixels), 1) < 0)
            return -1;
        ++frames;
        if (frames == 1) {
            puts("Animation started");
            fflush(stdout);
        }
        nanosleep(&pause, NULL);
        if (clock_gettime(CLOCK_MONOTONIC, &now) == -1)
            return -1;
        if (now.tv_sec > deadline.tv_sec ||
            (now.tv_sec == deadline.tv_sec && now.tv_nsec >= deadline.tv_nsec))
            break;
    }

    printf("Animation finished after %u frames\n", frames);
    return 0;
}

int main(int argc, char **argv)
{
    struct fb_fix_screeninfo fixed;
    struct fb_var_screeninfo var;
    struct sigaction handler = { .sa_handler = stop_animation };
    unsigned long seconds;
    char *end;
    int result = EXIT_FAILURE;
    int fb;
    size_t size;
    void *saved, *pixels;

    if (argc != 2 || argv[1][0] < '0' || argv[1][0] > '9') {
        fprintf(stderr, "Usage: %s SECONDS (1-600)\n", argv[0]);
        return EXIT_FAILURE;
    }
    errno = 0;
    seconds = strtoul(argv[1], &end, 10);
    if (errno || *end || seconds == 0 || seconds > 600) {
        fprintf(stderr, "Duration must be an integer from 1 to 600 seconds\n");
        return EXIT_FAILURE;
    }

    fb = open("/dev/fb0", O_RDWR);
    if (fb < 0) {
        perror("open /dev/fb0");
        return EXIT_FAILURE;
    }
    if (ioctl(fb, FBIOGET_FSCREENINFO, &fixed) < 0 ||
        ioctl(fb, FBIOGET_VSCREENINFO, &var) < 0) {
        perror("query framebuffer");
        goto close_device;
    }
    if (var.xres != WIDTH || var.yres != HEIGHT || var.bits_per_pixel != 32 ||
        fixed.line_length != WIDTH * sizeof(uint32_t) || var.xoffset || var.yoffset) {
        fputs("Expected a 300x400, 32-bit W420 framebuffer with no offset\n", stderr);
        goto close_device;
    }

    size = fixed.line_length * var.yres;
    saved = malloc(size);
    pixels = malloc(size);
    if (!saved || !pixels) {
        perror("allocate frames");
        goto free_frames;
    }
    sigemptyset(&handler.sa_mask);
    if (sigaction(SIGTERM, &handler, NULL) < 0 ||
        sigaction(SIGINT, &handler, NULL) < 0) {
        perror("install signal handlers");
        goto free_frames;
    }
    if (transfer_frame(fb, saved, size, 0) < 0) {
        perror("save framebuffer");
        goto free_frames;
    }
    result = animate(fb, pixels, seconds) < 0 ? EXIT_FAILURE : EXIT_SUCCESS;
    if (result != EXIT_SUCCESS)
        perror("animate framebuffer");
    if (transfer_frame(fb, saved, size, 1) < 0) {
        perror("restore framebuffer");
        result = EXIT_FAILURE;
    } else {
        puts("Framebuffer restored");
    }

free_frames:
    free(pixels);
    free(saved);
close_device:
    close(fb);
    return result;
}
