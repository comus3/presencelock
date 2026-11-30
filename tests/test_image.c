/* image.c against values worked out from OpenCV's formulas. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "image.h"

static void test_yuyv(void)
{
    /* two rows of two pixels, stride 6 (2 padding bytes the decoder must skip) */
    const uint8_t yuyv[12] = {
        16, 128, 235, 128, 0xEE, 0xEE, /* black, white */
        128, 128, 128, 128, 0xEE, 0xEE, /* mid gray twice */
    };
    uint8_t bgr[12];
    memset(bgr, 0x55, sizeof bgr);
    pl_yuyv_to_bgr(yuyv, 6, 2, 2, bgr);
    CHECK(bgr[0] == 0 && bgr[1] == 0 && bgr[2] == 0);
    CHECK(bgr[3] == 255 && bgr[4] == 255 && bgr[5] == 255);
    CHECK(bgr[6] == 130 && bgr[7] == 130 && bgr[8] == 130); /* (128-16)*1.164 */
    CHECK(bgr[9] == 130 && bgr[10] == 130 && bgr[11] == 130);

    /* below black and saturated chroma clip instead of wrapping */
    const uint8_t hot[4] = {0, 255, 255, 255};
    uint8_t out[6];
    pl_yuyv_to_bgr(hot, 4, 2, 1, out);
    CHECK(out[0] == 255); /* Y=0, U=255: blue (516 * 127 >> 8) clips */
    CHECK(out[1] == 0);
    CHECK(out[2] == 203); /* red: 1.596 * 127 */
    CHECK(out[3] == 255 && out[5] == 255);
}

static void test_resize(void)
{
    /* halving averages 2x2 blocks, rounding to nearest */
    uint8_t src[4 * 2 * 3];
    for (int i = 0; i < 4 * 2; i++) {
        src[i * 3] = (uint8_t)(i * 10);
        src[i * 3 + 1] = 200;
        src[i * 3 + 2] = (uint8_t)(i % 2 == 0 ? 0 : 255);
    }
    uint8_t dst[2 * 1 * 3];
    CHECK(pl_resize_bgr(src, 4, 2, dst, 2, 1) == 0);
    CHECK(dst[0] == 25);  /* (0 + 10 + 40 + 50 + 2) / 4 */
    CHECK(dst[3] == 45);  /* (20 + 30 + 60 + 70 + 2) / 4 */
    CHECK(dst[1] == 200 && dst[4] == 200);
    CHECK(dst[2] == 128 && dst[5] == 128); /* (0 + 255 + 0 + 255 + 2) / 4 */

    /* same size: unchanged */
    uint8_t same[sizeof src];
    CHECK(pl_resize_bgr(src, 4, 2, same, 4, 2) == 0);
    CHECK(memcmp(src, same, sizeof src) == 0);

    /* enlarging stays inside the source's range and keeps the corners */
    uint8_t big[8 * 4 * 3];
    CHECK(pl_resize_bgr(src, 4, 2, big, 8, 4) == 0);
    CHECK(big[0] == src[0]);
    CHECK(big[(8 * 4 - 1) * 3] == src[(4 * 2 - 1) * 3]);

    CHECK(pl_resize_bgr(src, 0, 2, dst, 2, 1) == -1);
    CHECK(pl_resize_bgr(src, 4, 2, dst, 0, 1) == -1);
}

static void test_sizes(void)
{
    CHECK(pl_small_height(640, 480) == 240);
    CHECK(pl_small_height(1280, 720) == 180);
    CHECK(pl_small_height(0, 480) == 0);
    CHECK(pl_pad32(240) == 256);
    CHECK(pl_pad32(320) == 320);
    CHECK(pl_pad32(1) == 32);
    CHECK(pl_pad32(33) == 64);
    CHECK(pl_pad32(0) == 32);
}

static void test_stats(void)
{
    uint8_t flat[4 * 3];
    memset(flat, 77, sizeof flat);
    struct pl_stats st = pl_gray_stats(flat, 2, 2);
    CHECK(st.mean == 77.0);
    CHECK(st.std == 0.0);

    /* half black, half white: mean 127.5, deviation 127.5 */
    uint8_t halves[4 * 3] = {0, 0, 0, 255, 255, 255, 0, 0, 0, 255, 255, 255};
    st = pl_gray_stats(halves, 2, 2);
    CHECK(st.mean == 127.5);
    CHECK(st.std == 127.5);

    /* the weights: pure blue, green, red */
    const uint8_t blue[3] = {255, 0, 0};
    const uint8_t green[3] = {0, 255, 0};
    const uint8_t red[3] = {0, 0, 255};
    CHECK(pl_gray_stats(blue, 1, 1).mean == 29.0);
    CHECK(pl_gray_stats(green, 1, 1).mean == 150.0);
    CHECK(pl_gray_stats(red, 1, 1).mean == 76.0);

    CHECK(pl_gray_stats(flat, 0, 0).mean == 0.0);
}

static void test_blob(void)
{
    /* 2x1 image into a 4x2 blob: planes B, G, R; zero padding right and below */
    const uint8_t bgr[6] = {1, 2, 3, 4, 5, 6};
    float blob[4 * 2 * 3];
    for (size_t i = 0; i < sizeof blob / sizeof blob[0]; i++) {
        blob[i] = -1.0F;
    }
    pl_blob(bgr, 2, 1, blob, 4, 2);
    CHECK(blob[0] == 1.0F && blob[1] == 4.0F && blob[2] == 0.0F && blob[3] == 0.0F);
    CHECK(blob[4] == 0.0F && blob[7] == 0.0F);
    CHECK(blob[8] == 2.0F && blob[9] == 5.0F);
    CHECK(blob[16] == 3.0F && blob[17] == 6.0F && blob[18] == 0.0F);
    CHECK(blob[23] == 0.0F);
}

int main(void)
{
    test_yuyv();
    test_resize();
    test_sizes();
    test_stats();
    test_blob();
    return check_result("test_image");
}
