#include <screen/screen.h>
#include <stdio.h>
#include <stdlib.h>

/*
 * Capture PlayBook's physical display via QNX Screen screen_read_display()
 * and write a raw P6 PPM image (1024x600).
 */
int main(int argc, char **argv) {
    const char *out_path = (argc > 1) ? argv[1] : "/tmp/pb_screen.ppm";
    screen_context_t ctx = NULL;
    if (screen_create_context(&ctx, SCREEN_DISPLAY_MANAGER_CONTEXT) != 0) {
        if (screen_create_context(&ctx, SCREEN_WINDOW_MANAGER_CONTEXT) != 0) {
            perror("screen_create_context");
            return 1;
        }
    }
    int ndisps = 0;
    screen_get_context_property_iv(ctx, SCREEN_PROPERTY_DISPLAY_COUNT, &ndisps);
    if (ndisps <= 0) {
        fprintf(stderr, "no displays\n");
        return 2;
    }
    screen_display_t *disps = calloc((size_t)ndisps, sizeof(screen_display_t));
    screen_get_context_property_pv(ctx, SCREEN_PROPERTY_DISPLAYS, (void **)disps);

    int size[2] = {0, 0};
    screen_get_display_property_iv(disps[0], SCREEN_PROPERTY_SIZE, size);
    int w = size[0], h = size[1];
    fprintf(stderr, "Display 0: %dx%d\n", w, h);

    screen_pixmap_t pix = NULL;
    screen_create_pixmap(&pix, ctx);
    int usage = SCREEN_USAGE_READ | SCREEN_USAGE_NATIVE;
    int fmt = SCREEN_FORMAT_RGBA8888;
    screen_set_pixmap_property_iv(pix, SCREEN_PROPERTY_USAGE, &usage);
    screen_set_pixmap_property_iv(pix, SCREEN_PROPERTY_FORMAT, &fmt);
    screen_set_pixmap_property_iv(pix, SCREEN_PROPERTY_BUFFER_SIZE, size);
    screen_create_pixmap_buffer(pix);

    screen_buffer_t buf = NULL;
    screen_get_pixmap_property_pv(pix, SCREEN_PROPERTY_RENDER_BUFFERS, (void **)&buf);
    int rect[4] = {0, 0, w, h};
    if (screen_read_display(disps[0], buf, 1, rect, 0) != 0) {
        perror("screen_read_display");
        return 3;
    }

    unsigned char *ptr = NULL;
    int stride = 0;
    screen_get_buffer_property_pv(buf, SCREEN_PROPERTY_POINTER, (void **)&ptr);
    screen_get_buffer_property_iv(buf, SCREEN_PROPERTY_STRIDE, &stride);

    FILE *f = fopen(out_path, "wb");
    if (!f) {
        perror("fopen");
        return 4;
    }
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    unsigned char *row = malloc((size_t)w * 3);
    for (int y = 0; y < h; y++) {
        unsigned char *src = ptr + y * stride;
        for (int x = 0; x < w; x++) {
            /* QNX RGBA8888 is BGRA in memory on little-endian */
            row[x * 3 + 0] = src[x * 4 + 2];
            row[x * 3 + 1] = src[x * 4 + 1];
            row[x * 3 + 2] = src[x * 4 + 0];
        }
        fwrite(row, 1, (size_t)w * 3, f);
    }
    fclose(f);
    free(row);
    screen_destroy_pixmap(pix);
    screen_destroy_context(ctx);
    fprintf(stderr, "Wrote %s\n", out_path);
    return 0;
}
