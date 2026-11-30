/* camera: frames from a V4L2 webcam (YUYV, mmap streaming), decoded to BGR. */
#ifndef PL_CAMERA_H
#define PL_CAMERA_H

#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PL_CAMERA_BUFFERS 2

struct pl_camera {
    int fd; /* -1 when closed */
    int width, height;
    size_t stride;
    struct {
        void *start;
        size_t length;
    } buffers[PL_CAMERA_BUFFERS];
    unsigned buffer_count;
    bool streaming;
};

void pl_camera_init(struct pl_camera *cam);
bool pl_camera_is_open(const struct pl_camera *cam);

/* Open and start streaming (asks for 640x480). 0, or -1 with the reason in err
 * (busy device, no YUYV...). The camera is left closed on failure. */
int pl_camera_open(struct pl_camera *cam, const char *device, char *err, size_t errlen);

/* Drop one frame. 0 or -1 (timeout, device error, or *stop set by a signal). */
int pl_camera_grab(struct pl_camera *cam, const volatile sig_atomic_t *stop);

/* Next frame as packed BGR (width*height*3 bytes). 0 or -1. */
int pl_camera_read(struct pl_camera *cam, uint8_t *bgr, const volatile sig_atomic_t *stop);

void pl_camera_close(struct pl_camera *cam);

#endif
