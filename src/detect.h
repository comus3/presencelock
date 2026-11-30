/* detect: is there a face? YuNet (yunet_presence.onnx) through onnxruntime's C API,
 * one thread. Only the best face score is computed: presence needs no boxes. */
#ifndef PL_DETECT_H
#define PL_DETECT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct pl_detector;

/* Where a model file is expected: next to the running program (`make install` puts the models
 * there). false when the path does not fit. */
bool pl_model_beside_program(const char *name, char *path, size_t len);

/* NULL on failure, with the reason in err. */
struct pl_detector *pl_detector_open(const char *model_path, char *err, size_t errlen);

/* Best face score (0..1) in a packed BGR image, as cv2.FaceDetectorYN scores faces.
 * 0 on success, -1 on failure with the reason in err. */
int pl_detector_score(struct pl_detector *det, const uint8_t *bgr, int w, int h, double *score,
                      char *err, size_t errlen);

struct pl_box {
    double x, y, w, h; /* in the image's pixels */
    double score;
};

/* The face to follow in a packed BGR image: among the faces scoring at least min_score (after
 * the usual overlap suppression), the one with the largest area x score, as the reaction cam
 * picked it with OpenCV. *found says whether there is one. Needs a model with the box outputs
 * (yunet_faces.onnx). 0 on success, -1 on failure with the reason in err. */
int pl_detector_best_face(struct pl_detector *det, const uint8_t *bgr, int w, int h, double min_score,
                          struct pl_box *best, bool *found, char *err, size_t errlen);

void pl_detector_close(struct pl_detector *det);

#endif
