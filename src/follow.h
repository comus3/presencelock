/* follow: the reaction cam's crop. A square that follows the face smoothly, and the
 * frame header of the helper's stdout protocol. Pure. */
#ifndef PL_FOLLOW_H
#define PL_FOLLOW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define RCF_HEADER_SIZE 20 /* "RCF1" | width | height | flags | seq, u32 little-endian */
#define RCF_FLAG_TRACKED 1U /* the face is tracked right now (seen within the last second) */

void rcf_pack_header(uint8_t out[RCF_HEADER_SIZE], uint32_t w, uint32_t h, uint32_t flags, uint32_t seq);
/* false on a bad magic. */
bool rcf_unpack_header(const uint8_t in[RCF_HEADER_SIZE], uint32_t *w, uint32_t *h, uint32_t *flags, uint32_t *seq);

struct rcf_crop {
    int x0, y0, side;
};

/* A square of `side` around (cx, cy), clamped inside a fw x fh frame (side at least 8). */
struct rcf_crop rcf_crop_square(double cx, double cy, double side, int fw, int fh);

struct rcf_face {
    double x, y, w, h; /* in frame pixels */
};

/* The smoothed crop: an exponential follower per axis with a dead zone (a face that only
 * jitters does not move the crop); the first face snaps; a face lost for a second lets the
 * crop drift slowly to the centre of the frame. */
struct rcf_follower {
    int fw, fh;
    double min_side, max_side;
    bool started;
    double cx, cy, side; /* where the crop is */
    double tx, ty, ts;   /* where it is going */
    double lost;         /* seconds without a face */
};

void rcf_follower_init(struct rcf_follower *f, int fw, int fh);
bool rcf_follower_seen(const struct rcf_follower *f);
/* face: NULL when none was found; dt: seconds since the last update. Sets the crop's centre
 * and side. */
void rcf_follower_update(struct rcf_follower *f, const struct rcf_face *face, double dt, double *cx, double *cy,
                         double *side);

/* Square BGR crop (side x side, at (x0, y0) of a frame fw pixels wide) to a size x size BGRA
 * image, mirrored, alpha 255. smooth: area average (camera); otherwise nearest neighbour. */
void rcf_render(const uint8_t *frame, int fw, struct rcf_crop crop, uint8_t *bgra, int size, bool smooth);

#endif
