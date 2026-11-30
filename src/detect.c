#include "detect.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <onnxruntime/onnxruntime_c_api.h>

#include "image.h"

#define HEADS 3
static const int STRIDES[HEADS] = {8, 16, 32};
static const char *const INPUT_NAMES[1] = {"input"};
#define OUTPUTS_MAX (HEADS * 3)
/* scores first: presence asks for the first HEADS * 2 only */
static const char *const OUTPUT_NAMES[OUTPUTS_MAX] = {"cls_8", "cls_16", "cls_32", "obj_8",  "obj_16",
                                                      "obj_32", "bbox_8", "bbox_16", "bbox_32"};
#define CANDIDATES_MAX 512
#define NMS_IOU 0.3

struct pl_detector {
    const OrtApi *api;
    OrtEnv *env;
    OrtSession *session;
    OrtMemoryInfo *memory;
    float *blob;
    size_t blob_len; /* floats */
};

/* Consumes the status: false and the message in err when it is an error. */
static bool ok(const OrtApi *api, OrtStatus *status, char *err, size_t errlen)
{
    if (status == NULL) {
        return true;
    }
    snprintf(err, errlen, "onnxruntime: %s", api->GetErrorMessage(status));
    api->ReleaseStatus(status);
    return false;
}

bool pl_model_beside_program(const char *name, char *path, size_t len)
{
    char exe[4096];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (n <= 0) {
        return false;
    }
    exe[n] = '\0';
    char *slash = strrchr(exe, '/');
    if (slash == NULL) {
        return false;
    }
    *slash = '\0';
    int written = snprintf(path, len, "%s/%s", exe, name);
    return written > 0 && (size_t)written < len;
}

struct pl_detector *pl_detector_open(const char *model_path, char *err, size_t errlen)
{
    const OrtApi *api = OrtGetApiBase()->GetApi(ORT_API_VERSION);
    if (api == NULL) {
        snprintf(err, errlen, "onnxruntime: library older than its headers");
        return NULL;
    }
    struct pl_detector *det = calloc(1, sizeof *det);
    if (det == NULL) {
        snprintf(err, errlen, "out of memory");
        return NULL;
    }
    det->api = api;
    OrtSessionOptions *opts = NULL;
    bool good = ok(api, api->CreateEnv(ORT_LOGGING_LEVEL_ERROR, "presencelock", &det->env), err, errlen)
        && ok(api, api->CreateSessionOptions(&opts), err, errlen)
        && ok(api, api->SetIntraOpNumThreads(opts, 1), err, errlen)
        && ok(api, api->SetInterOpNumThreads(opts, 1), err, errlen)
        && ok(api, api->SetSessionExecutionMode(opts, ORT_SEQUENTIAL), err, errlen)
        && ok(api, api->DisableCpuMemArena(opts), err, errlen)
        && ok(api, api->CreateSession(det->env, model_path, opts, &det->session), err, errlen)
        && ok(api, api->CreateCpuMemoryInfo(OrtDeviceAllocator, OrtMemTypeDefault, &det->memory), err, errlen);
    if (opts != NULL) {
        api->ReleaseSessionOptions(opts);
    }
    if (!good) {
        pl_detector_close(det);
        return NULL;
    }
    return det;
}

static float unit(float v)
{
    return v < 0.0F ? 0.0F : (v > 1.0F ? 1.0F : v);
}

/* A head's tensor as floats, checked to hold `count` of them. NULL (reason in err) otherwise. */
static const float *tensor(const OrtApi *api, OrtValue *value, size_t count, char *err, size_t errlen)
{
    OrtTensorTypeAndShapeInfo *info = NULL;
    size_t got = 0;
    void *raw = NULL;
    if (!ok(api, api->GetTensorTypeAndShape(value, &info), err, errlen)) {
        return NULL;
    }
    bool good = ok(api, api->GetTensorShapeElementCount(info, &got), err, errlen);
    api->ReleaseTensorTypeAndShapeInfo(info);
    if (!good || !ok(api, api->GetTensorMutableData(value, &raw), err, errlen)) {
        return NULL;
    }
    if (got != count || raw == NULL) {
        snprintf(err, errlen, "model output has %zu values, expected %zu", got, count);
        return NULL;
    }
    return raw;
}

/* Run the network on the image, zero padded to the strides: the first `wanted` outputs. */
static int run(struct pl_detector *det, const uint8_t *bgr, int w, int h, size_t wanted, OrtValue **outputs,
               int *pw, int *ph, char *err, size_t errlen)
{
    const OrtApi *api = det->api;
    if (w <= 0 || h <= 0) {
        snprintf(err, errlen, "empty image");
        return -1;
    }
    *pw = pl_pad32(w);
    *ph = pl_pad32(h);
    size_t need = (size_t)*pw * (size_t)*ph * 3;
    if (need > det->blob_len) {
        float *grown = realloc(det->blob, need * sizeof *grown);
        if (grown == NULL) {
            snprintf(err, errlen, "out of memory");
            return -1;
        }
        det->blob = grown;
        det->blob_len = need;
    }
    pl_blob(bgr, w, h, det->blob, *pw, *ph);
    const int64_t shape[4] = {1, 3, *ph, *pw};
    OrtValue *input = NULL;
    int result = -1;
    if (ok(api, api->CreateTensorWithDataAsOrtValue(det->memory, det->blob, need * sizeof *det->blob, shape, 4,
                                                   ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &input), err, errlen)
        && ok(api, api->Run(det->session, NULL, INPUT_NAMES, (const OrtValue *const *)&input, 1, OUTPUT_NAMES,
                            wanted, outputs), err, errlen)) {
        result = 0;
    }
    if (input != NULL) {
        api->ReleaseValue(input);
    }
    return result;
}

static void release(const OrtApi *api, OrtValue **outputs, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        if (outputs[i] != NULL) {
            api->ReleaseValue(outputs[i]);
        }
    }
}

static double cell_score(const float *cls, const float *obj, size_t i)
{
    return sqrt((double)(unit(cls[i]) * unit(obj[i])));
}

int pl_detector_score(struct pl_detector *det, const uint8_t *bgr, int w, int h, double *score,
                      char *err, size_t errlen)
{
    const OrtApi *api = det->api;
    OrtValue *outputs[OUTPUTS_MAX] = {NULL};
    int pw = 0;
    int ph = 0;
    if (run(det, bgr, w, h, HEADS * 2, outputs, &pw, &ph, err, errlen) != 0) {
        return -1;
    }
    double best = 0.0;
    int result = 0;
    for (int k = 0; k < HEADS && result == 0; k++) {
        size_t cells = (size_t)(pw / STRIDES[k]) * (size_t)(ph / STRIDES[k]);
        const float *cls = tensor(api, outputs[k], cells, err, errlen);
        const float *obj = cls != NULL ? tensor(api, outputs[k + HEADS], cells, err, errlen) : NULL;
        if (obj == NULL) {
            result = -1;
            break;
        }
        for (size_t i = 0; i < cells; i++) {
            double s = cell_score(cls, obj, i);
            if (s > best) {
                best = s;
            }
        }
    }
    release(api, outputs, OUTPUTS_MAX);
    if (result == 0) {
        *score = best;
    }
    return result;
}

static int by_score_down(const void *a, const void *b)
{
    const struct pl_box *x = a;
    const struct pl_box *y = b;
    return x->score < y->score ? 1 : (x->score > y->score ? -1 : 0);
}

static double overlap(const struct pl_box *a, const struct pl_box *b)
{
    double x0 = fmax(a->x, b->x);
    double y0 = fmax(a->y, b->y);
    double x1 = fmin(a->x + a->w, b->x + b->w);
    double y1 = fmin(a->y + a->h, b->y + b->h);
    double inter = fmax(0.0, x1 - x0) * fmax(0.0, y1 - y0);
    double both = a->w * a->h + b->w * b->h - inter;
    return both > 0.0 ? inter / both : 0.0;
}

int pl_detector_best_face(struct pl_detector *det, const uint8_t *bgr, int w, int h, double min_score,
                          struct pl_box *best, bool *found, char *err, size_t errlen)
{
    const OrtApi *api = det->api;
    OrtValue *outputs[OUTPUTS_MAX] = {NULL};
    static struct pl_box boxes[CANDIDATES_MAX];
    size_t count = 0;
    int pw = 0;
    int ph = 0;
    *found = false;
    if (run(det, bgr, w, h, OUTPUTS_MAX, outputs, &pw, &ph, err, errlen) != 0) {
        return -1;
    }
    int result = 0;
    for (int k = 0; k < HEADS && result == 0; k++) {
        int stride = STRIDES[k];
        int cols = pw / stride;
        int rows = ph / stride;
        size_t cells = (size_t)cols * (size_t)rows;
        const float *cls = tensor(api, outputs[k], cells, err, errlen);
        const float *obj = cls != NULL ? tensor(api, outputs[k + HEADS], cells, err, errlen) : NULL;
        const float *box = obj != NULL ? tensor(api, outputs[k + 2 * HEADS], cells * 4, err, errlen) : NULL;
        if (box == NULL) {
            result = -1;
            break;
        }
        for (size_t i = 0; i < cells && count < CANDIDATES_MAX; i++) {
            double s = cell_score(cls, obj, i);
            if (s < min_score) {
                continue;
            }
            double col = (double)(i % (size_t)cols);
            double row = (double)(i / (size_t)cols);
            double cx = (col + (double)box[i * 4]) * stride;
            double cy = (row + (double)box[i * 4 + 1]) * stride;
            struct pl_box *b = &boxes[count++];
            b->w = exp((double)box[i * 4 + 2]) * stride;
            b->h = exp((double)box[i * 4 + 3]) * stride;
            b->x = cx - b->w / 2;
            b->y = cy - b->h / 2;
            b->score = s;
        }
    }
    release(api, outputs, OUTPUTS_MAX);
    if (result != 0) {
        return -1;
    }
    /* greedy overlap suppression, best scores first; then the largest area x score that is left */
    qsort(boxes, count, sizeof boxes[0], by_score_down);
    double best_value = -1.0;
    for (size_t i = 0; i < count; i++) {
        bool kept = true;
        for (size_t j = 0; j < i && kept; j++) {
            kept = boxes[j].score < 0.0 || overlap(&boxes[i], &boxes[j]) <= NMS_IOU;
        }
        if (!kept) {
            boxes[i].score = -1.0; /* suppressed: suppresses nobody itself */
            continue;
        }
        double value = boxes[i].w * boxes[i].h * boxes[i].score;
        if (value > best_value) {
            best_value = value;
            *best = boxes[i];
            *found = true;
        }
    }
    return 0;
}

void pl_detector_close(struct pl_detector *det)
{
    if (det == NULL) {
        return;
    }
    if (det->memory != NULL) {
        det->api->ReleaseMemoryInfo(det->memory);
    }
    if (det->session != NULL) {
        det->api->ReleaseSession(det->session);
    }
    if (det->env != NULL) {
        det->api->ReleaseEnv(det->env);
    }
    free(det->blob);
    free(det);
}
