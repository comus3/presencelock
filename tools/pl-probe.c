/* pl-probe: run a raw BGR frame through presencelock's pixel and detector code.
 *   pl-probe MODEL WIDTH HEIGHT FRAME.bgr...
 * prints, per frame: best face score, mean gray and its deviation of the detector's image
 * (what tests/parity.sh compares with OpenCV's numbers).
 *   pl-probe --faces MODEL WIDTH HEIGHT FRAME.bgr...     (MODEL with boxes: yunet_faces.onnx)
 * prints, per frame, the face the reaction cam would follow: "x y w h score" in the detector
 * image's pixels, or "none". */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "detect.h"
#include "image.h"

int main(int argc, char **argv)
{
    bool faces = argc > 1 && strcmp(argv[1], "--faces") == 0;
    if (faces) {
        argv++;
        argc--;
    }
    if (argc < 5) {
        fprintf(stderr, "usage: pl-probe MODEL WIDTH HEIGHT FRAME.bgr...\n");
        return 2;
    }
    int width = atoi(argv[2]);
    int height = atoi(argv[3]);
    if (width <= 0 || height <= 0 || width > 4096 || height > 4096) {
        fprintf(stderr, "pl-probe: bad size\n");
        return 2;
    }
    char err[256] = "";
    struct pl_detector *det = pl_detector_open(argv[1], err, sizeof err);
    if (det == NULL) {
        fprintf(stderr, "pl-probe: %s\n", err);
        return 1;
    }
    int small_height = pl_small_height(width, height);
    size_t frame_len = (size_t)width * (size_t)height * 3;
    uint8_t *frame = malloc(frame_len);
    uint8_t *small = malloc((size_t)PL_SMALL_WIDTH * (size_t)small_height * 3);
    int status = 0;
    for (int i = 4; i < argc && status == 0 && frame != NULL && small != NULL; i++) {
        FILE *f = fopen(argv[i], "rbe");
        double score = 0.0;
        if (f == NULL || fread(frame, 1, frame_len, f) != frame_len) {
            fprintf(stderr, "pl-probe: %s: not a %dx%d BGR frame\n", argv[i], width, height);
            status = 1;
        } else if (pl_resize_bgr(frame, width, height, small, PL_SMALL_WIDTH, small_height) != 0) {
            fprintf(stderr, "pl-probe: out of memory\n");
            status = 1;
        } else if (faces) {
            struct pl_box box;
            bool found = false;
            if (pl_detector_best_face(det, small, PL_SMALL_WIDTH, small_height, 0.6, &box, &found, err, sizeof err) != 0) {
                fprintf(stderr, "pl-probe: %s\n", err);
                status = 1;
            } else if (found) {
                printf("%.2f %.2f %.2f %.2f %.6f\n", box.x, box.y, box.w, box.h, box.score);
            } else {
                printf("none\n");
            }
        } else if (pl_detector_score(det, small, PL_SMALL_WIDTH, small_height, &score, err, sizeof err) != 0) {
            fprintf(stderr, "pl-probe: %s\n", err);
            status = 1;
        } else {
            struct pl_stats st = pl_gray_stats(small, PL_SMALL_WIDTH, small_height);
            printf("%.6f %.4f %.4f\n", score, st.mean, st.std);
        }
        if (f != NULL) {
            (void)fclose(f);
        }
    }
    free(frame);
    free(small);
    pl_detector_close(det);
    return status;
}
