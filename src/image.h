/* image: pixel work between the camera and the detector, bit-compatible with what
 * OpenCV did in presencelock.py (YUYV decode, INTER_LINEAR resize, BGR2GRAY). Pure. */
#ifndef PL_IMAGE_H
#define PL_IMAGE_H

#include <stddef.h>
#include <stdint.h>

#define PL_SMALL_WIDTH 320

struct pl_stats {
    double mean; /* mean gray, 0-255 */
    double std;  /* its standard deviation */
};

/* YUYV 4:2:2 (stride bytes per row, w even) to packed BGR (w*h*3 bytes). */
void pl_yuyv_to_bgr(const uint8_t *yuyv, size_t stride, int w, int h, uint8_t *bgr);

/* Height of the detector's image for a w x h frame (width PL_SMALL_WIDTH). */
int pl_small_height(int w, int h);

/* Bilinear resize of packed BGR, as cv2.resize(INTER_LINEAR). 0 on success, -1 out of memory. */
int pl_resize_bgr(const uint8_t *src, int sw, int sh, uint8_t *dst, int dw, int dh);

struct pl_stats pl_gray_stats(const uint8_t *bgr, int w, int h);

/* Next multiple of 32 (the detector's strides): 240 -> 256, 320 -> 320. */
int pl_pad32(int v);

/* Packed BGR to the network's float CHW blob of pw x ph, zero padded right and bottom. */
void pl_blob(const uint8_t *bgr, int w, int h, float *blob, int pw, int ph);

#endif
