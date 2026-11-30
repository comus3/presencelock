/* follow.c: the frame header, the crop, the follower and the rendering. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "follow.h"

static void test_header(void)
{
    uint8_t h[RCF_HEADER_SIZE];
    uint32_t w = 0;
    uint32_t hh = 0;
    uint32_t flags = 0;
    uint32_t seq = 0;
    rcf_pack_header(h, 256, 256, 1, 7);
    CHECK(memcmp(h, "RCF1", 4) == 0);
    CHECK(h[4] == 0 && h[5] == 1 && h[6] == 0 && h[7] == 0); /* 256, little-endian */
    CHECK(rcf_unpack_header(h, &w, &hh, &flags, &seq) && w == 256 && hh == 256 && flags == 1 && seq == 7);
    h[0] = 'X';
    CHECK(!rcf_unpack_header(h, &w, &hh, &flags, &seq));
    rcf_pack_header(h, 1, 1, 0, 0xFFFFFFFFU);
    CHECK(rcf_unpack_header(h, &w, &hh, &flags, &seq) && seq == 0xFFFFFFFFU);
}

static void test_crop(void)
{
    struct rcf_crop c = rcf_crop_square(320, 240, 200, 640, 480);
    CHECK(c.x0 == 220 && c.y0 == 140 && c.side == 200);
    c = rcf_crop_square(10, 10, 200, 640, 480);
    CHECK(c.x0 == 0 && c.y0 == 0);
    c = rcf_crop_square(630, 470, 200, 640, 480);
    CHECK(c.x0 == 440 && c.y0 == 280);
    c = rcf_crop_square(320, 240, 900, 640, 480);
    CHECK(c.x0 == 80 && c.y0 == 0 && c.side == 480);
    c = rcf_crop_square(320, 240, 1, 640, 480);
    CHECK(c.side == 8);
    /* never leaves the frame */
    unsigned seed = 7;
    bool inside = true;
    for (int i = 0; i < 2000; i++) {
        seed = seed * 1103515245U + 12345U;
        double cx = -100.0 + (double)((seed >> 8) % 9000) / 10.0;
        seed = seed * 1103515245U + 12345U;
        double cy = -100.0 + (double)((seed >> 8) % 7000) / 10.0;
        seed = seed * 1103515245U + 12345U;
        double side = 1.0 + (double)((seed >> 8) % 9000) / 10.0;
        c = rcf_crop_square(cx, cy, side, 640, 480);
        inside = inside && c.x0 >= 0 && c.y0 >= 0 && c.x0 + c.side <= 640 && c.y0 + c.side <= 480 && c.side >= 8;
    }
    CHECK(inside);
}

static void test_follower(void)
{
    struct rcf_follower f;
    double cx = 0.0;
    double cy = 0.0;
    double side = 0.0;
    const struct rcf_face face = {260, 150, 110, 140};

    rcf_follower_init(&f, 640, 480);
    rcf_follower_update(&f, NULL, 0.04, &cx, &cy, &side);
    CHECK(cx == 320 && cy == 240 && side == 480); /* no face yet: the centre, the whole height */
    CHECK(!rcf_follower_seen(&f));
    rcf_follower_update(&f, &face, 0.04, &cx, &cy, &side);
    CHECK(fabs(cx - 315) < 1 && fabs(side - 275) < 1 && rcf_follower_seen(&f)); /* the first face snaps */

    /* jitter of 2 % of the crop never moves it (dead zone) */
    double x0 = cx;
    double y0 = cy;
    double worst = 0.0;
    unsigned seed = 1;
    for (int i = 0; i < 120; i++) {
        struct rcf_face j = face;
        seed = seed * 1103515245U + 12345U;
        j.x += (double)((seed >> 8) % 600) / 100.0 - 3.0;
        seed = seed * 1103515245U + 12345U;
        j.y += (double)((seed >> 8) % 600) / 100.0 - 3.0;
        rcf_follower_update(&f, &j, 1.0 / 30, &cx, &cy, &side);
        worst = fmax(worst, fmax(fabs(cx - x0), fabs(cy - y0)));
    }
    CHECK(worst < 1.5);

    /* a real move is followed smoothly: monotone, no overshoot, converges, no jump */
    rcf_follower_init(&f, 640, 480);
    rcf_follower_update(&f, &face, 1.0 / 30, &cx, &cy, &side);
    struct rcf_face moved = face;
    moved.x += 150;
    double previous = cx;
    double biggest_step = 0.0;
    bool monotone = true;
    for (int i = 0; i < 90; i++) {
        rcf_follower_update(&f, &moved, 1.0 / 30, &cx, &cy, &side);
        monotone = monotone && cx >= previous - 1e-9;
        biggest_step = fmax(biggest_step, cx - previous);
        previous = cx;
    }
    CHECK(monotone);
    CHECK(fabs(cx - (moved.x + moved.w / 2)) < 1);
    CHECK(cx <= moved.x + moved.w / 2 + 1e-6);
    CHECK(biggest_step < 30);

    /* zoom follows the face size, within bounds */
    const struct rcf_face tiny = {300, 200, 40, 50};
    const struct rcf_face huge = {100, 50, 400, 380};
    rcf_follower_init(&f, 640, 480);
    rcf_follower_update(&f, &tiny, 1.0 / 30, &cx, &cy, &side);
    CHECK(side >= 0.35 * 480 - 1e-6);
    rcf_follower_init(&f, 640, 480);
    rcf_follower_update(&f, &huge, 1.0 / 30, &cx, &cy, &side);
    CHECK(side <= 480 + 1e-6);

    /* lost: held a second, then drifts to the centre */
    const struct rcf_face corner = {50, 100, 100, 120};
    rcf_follower_init(&f, 640, 480);
    rcf_follower_update(&f, &corner, 1.0 / 30, &cx, &cy, &side);
    x0 = cx;
    for (int i = 0; i < 20; i++) {
        rcf_follower_update(&f, NULL, 1.0 / 30, &cx, &cy, &side);
    }
    CHECK(rcf_follower_seen(&f) && fabs(cx - x0) < 10);
    for (int i = 0; i < 600; i++) {
        rcf_follower_update(&f, NULL, 1.0 / 30, &cx, &cy, &side);
    }
    CHECK(fabs(cx - 320) < 5 && !rcf_follower_seen(&f));
}

static void test_render(void)
{
    /* an 8x8 frame, left half black, right half white; red channel = the row */
    enum { W = 8, H = 8 };
    uint8_t frame[W * H * 3];
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            uint8_t *p = frame + (y * W + x) * 3;
            p[0] = p[1] = (uint8_t)(x < 4 ? 0 : 255);
            p[2] = (uint8_t)(y * 10);
        }
    }
    const struct rcf_crop all = {0, 0, 8};
    uint8_t out[4 * 4 * 4];

    /* halved, mirrored: white on the left now; alpha opaque; rows averaged in pairs */
    rcf_render(frame, W, all, out, 4, true);
    CHECK(out[0] == 255 && out[1] == 255 && out[3] == 255);
    CHECK(out[3 * 4] == 0 && out[3 * 4 + 3] == 255);
    CHECK(out[2] == 5);               /* rows 0 and 1: (0 + 10) / 2 */
    CHECK(out[3 * 4 * 4 + 2] == 65);  /* rows 6 and 7 */

    /* nearest neighbour (the synthetic source): picks, does not blend */
    rcf_render(frame, W, all, out, 4, false);
    CHECK(out[0] == 255 && out[3 * 4] == 0);
    CHECK(out[2] == 0 && out[4 * 4 + 2] == 20);

    /* a crop inside the frame reads only its own pixels: the white half */
    const struct rcf_crop right = {4, 2, 4};
    rcf_render(frame, W, right, out, 4, true);
    bool white = true;
    for (int i = 0; i < 16; i++) {
        white = white && out[i * 4] == 255;
    }
    CHECK(white);
    CHECK(out[2] == 20); /* its first row is the frame's row 2 */

    /* enlarging stays inside the crop and the value range */
    uint8_t big[16 * 16 * 4];
    rcf_render(frame, W, right, big, 16, true);
    white = true;
    for (int i = 0; i < 256; i++) {
        white = white && big[i * 4] == 255 && big[i * 4 + 3] == 255;
    }
    CHECK(white);
    CHECK(big[2] == 20 && big[255 * 4 + 2] == 50);
}

int main(void)
{
    test_header();
    test_crop();
    test_follower();
    test_render();
    return check_result("test_follow");
}
