/* detect.c with the real model (PRESENCE_TEST_MODEL, set by `make check`).
 * Faces themselves are checked by tests/parity.sh against OpenCV on local photos:
 * no photo of anybody lives in this repository. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "detect.h"

int main(void)
{
    char err[256] = "";
    CHECK(pl_detector_open("/nonexistent/model.onnx", err, sizeof err) == NULL);
    CHECK(err[0] != '\0');

    const char *model = getenv("PRESENCE_TEST_MODEL");
    CHECK(model != NULL);
    struct pl_detector *det = model != NULL ? pl_detector_open(model, err, sizeof err) : NULL;
    CHECK(det != NULL);
    if (det == NULL) {
        fprintf(stderr, "%s\n", err);
        return check_result("test_detect");
    }

    /* no face in a black frame, a gray one, or noise; scores stay in 0..1 */
    enum { W = 320, H = 240 };
    uint8_t *img = malloc((size_t)W * H * 3);
    CHECK(img != NULL);
    if (img != NULL) {
        double score = -1.0;
        memset(img, 0, (size_t)W * H * 3);
        CHECK(pl_detector_score(det, img, W, H, &score, err, sizeof err) == 0);
        CHECK(score >= 0.0 && score < 0.6);
        memset(img, 128, (size_t)W * H * 3);
        CHECK(pl_detector_score(det, img, W, H, &score, err, sizeof err) == 0);
        CHECK(score >= 0.0 && score < 0.6);
        unsigned seed = 12345;
        for (size_t i = 0; i < (size_t)W * H * 3; i++) {
            seed = seed * 1103515245U + 12345U;
            img[i] = (uint8_t)(seed >> 16);
        }
        CHECK(pl_detector_score(det, img, W, H, &score, err, sizeof err) == 0);
        CHECK(score >= 0.0 && score <= 1.0);

        /* other sizes (another camera's aspect), growing and shrinking the blob */
        CHECK(pl_detector_score(det, img, 320, 180, &score, err, sizeof err) == 0);
        CHECK(pl_detector_score(det, img, 100, 37, &score, err, sizeof err) == 0);
        CHECK(pl_detector_score(det, img, 320, 240, &score, err, sizeof err) == 0);
        CHECK(pl_detector_score(det, img, 0, 240, &score, err, sizeof err) == -1);
        free(img);
    }
    pl_detector_close(det);
    pl_detector_close(NULL);
    return check_result("test_detect");
}
