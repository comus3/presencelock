#include "image.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* OpenCV's ITU-R BT.601 fixed point (imgproc/color_yuv), 20 bits. */
#define YUV_SHIFT 20
#define YUV_CY 1220542
#define YUV_CUB 2116026
#define YUV_CUG (-409993)
#define YUV_CVG (-852492)
#define YUV_CVR 1673527

static uint8_t clip8(int v)
{
    return (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
}

static void yuv_pixel(int y, int u, int v, uint8_t *bgr)
{
    const int round = 1 << (YUV_SHIFT - 1);
    int yy = (y > 16 ? y - 16 : 0) * YUV_CY;
    int ruv = round + YUV_CVR * v;
    int guv = round + YUV_CVG * v + YUV_CUG * u;
    int buv = round + YUV_CUB * u;
    bgr[0] = clip8((yy + buv) >> YUV_SHIFT);
    bgr[1] = clip8((yy + guv) >> YUV_SHIFT);
    bgr[2] = clip8((yy + ruv) >> YUV_SHIFT);
}

void pl_yuyv_to_bgr(const uint8_t *yuyv, size_t stride, int w, int h, uint8_t *bgr)
{
    for (int row = 0; row < h; row++) {
        const uint8_t *s = yuyv + (size_t)row * stride;
        uint8_t *d = bgr + (size_t)row * (size_t)w * 3;
        for (int x = 0; x + 1 < w; x += 2, s += 4, d += 6) {
            int u = s[1] - 128;
            int v = s[3] - 128;
            yuv_pixel(s[0], u, v, d);
            yuv_pixel(s[2], u, v, d + 3);
        }
    }
}

int pl_small_height(int w, int h)
{
    return w > 0 ? (int)((long)h * PL_SMALL_WIDTH / w) : 0;
}

/* cv2's INTER_LINEAR for 8-bit images: 11-bit coefficients, two taps per axis. */
#define COEF_BITS 11
#define COEF_SCALE (1 << COEF_BITS)

struct tap {
    int at;      /* first source index */
    int next;    /* second source index (clamped) */
    int c0, c1;  /* weights, sum COEF_SCALE */
};

static struct tap make_tap(int d, double scale, int size)
{
    float f = (float)(((double)d + 0.5) * scale - 0.5);
    int s = (int)floorf(f);
    f -= (float)s;
    if (s < 0) {
        s = 0;
        f = 0.0F;
    }
    if (s >= size - 1) {
        s = size - 1;
        f = 0.0F;
    }
    struct tap t;
    t.at = s;
    t.next = s + 1 < size ? s + 1 : size - 1;
    t.c0 = (int)lrintf((1.0F - f) * (float)COEF_SCALE);
    t.c1 = (int)lrintf(f * (float)COEF_SCALE);
    return t;
}

int pl_resize_bgr(const uint8_t *src, int sw, int sh, uint8_t *dst, int dw, int dh)
{
    if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) {
        return -1;
    }
    struct tap *xt = calloc((size_t)dw, sizeof *xt);
    int *rows = calloc((size_t)dw * 3 * 2, sizeof *rows);
    if (xt == NULL || rows == NULL) {
        free(xt);
        free(rows);
        return -1;
    }
    double sx = (double)sw / (double)dw;
    double sy = (double)sh / (double)dh;
    for (int x = 0; x < dw; x++) {
        xt[x] = make_tap(x, sx, sw);
    }
    int *row0 = rows;
    int *row1 = rows + (size_t)dw * 3;
    for (int y = 0; y < dh; y++) {
        struct tap yt = make_tap(y, sy, sh);
        const uint8_t *s0 = src + (size_t)yt.at * (size_t)sw * 3;
        const uint8_t *s1 = src + (size_t)yt.next * (size_t)sw * 3;
        for (int x = 0; x < dw; x++) {
            const struct tap *t = &xt[x];
            for (int c = 0; c < 3; c++) {
                row0[x * 3 + c] = s0[t->at * 3 + c] * t->c0 + s0[t->next * 3 + c] * t->c1;
                row1[x * 3 + c] = s1[t->at * 3 + c] * t->c0 + s1[t->next * 3 + c] * t->c1;
            }
        }
        uint8_t *d = dst + (size_t)y * (size_t)dw * 3;
        for (int i = 0; i < dw * 3; i++) {
            int v = (((yt.c0 * (row0[i] >> 4)) >> 16) + ((yt.c1 * (row1[i] >> 4)) >> 16) + 2) >> 2;
            d[i] = clip8(v);
        }
    }
    free(xt);
    free(rows);
    return 0;
}

struct pl_stats pl_gray_stats(const uint8_t *bgr, int w, int h)
{
    /* cv2 BGR2GRAY: 14-bit fixed point of 0.114 B + 0.587 G + 0.299 R */
    struct pl_stats st = {0.0, 0.0};
    size_t n = (size_t)w * (size_t)h;
    if (n == 0) {
        return st;
    }
    uint64_t sum = 0;
    uint64_t squares = 0;
    for (size_t i = 0; i < n; i++) {
        const uint8_t *p = bgr + i * 3;
        unsigned gray = (p[0] * 1868U + p[1] * 9617U + p[2] * 4899U + (1U << 13)) >> 14;
        sum += gray;
        squares += (uint64_t)gray * gray;
    }
    st.mean = (double)sum / (double)n;
    double var = (double)squares / (double)n - st.mean * st.mean;
    st.std = var > 0.0 ? sqrt(var) : 0.0;
    return st;
}

int pl_pad32(int v)
{
    return v <= 0 ? 32 : ((v - 1) / 32 + 1) * 32;
}

void pl_blob(const uint8_t *bgr, int w, int h, float *blob, int pw, int ph)
{
    size_t plane = (size_t)pw * (size_t)ph;
    memset(blob, 0, plane * 3 * sizeof *blob);
    for (int y = 0; y < h && y < ph; y++) {
        const uint8_t *s = bgr + (size_t)y * (size_t)w * 3;
        size_t row = (size_t)y * (size_t)pw;
        for (int x = 0; x < w && x < pw; x++, s += 3) {
            blob[row + (size_t)x] = (float)s[0];
            blob[plane + row + (size_t)x] = (float)s[1];
            blob[2 * plane + row + (size_t)x] = (float)s[2];
        }
    }
}
