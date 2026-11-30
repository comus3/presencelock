#include "camera.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <linux/videodev2.h>

#include "image.h"

#define FRAME_TIMEOUT_MS 3000
#define BAD_FRAMES_MAX 5 /* corrupt frames (USB hiccup) skipped before giving up */

static int xioctl(int fd, unsigned long request, void *arg)
{
    int r;
    do {
        r = ioctl(fd, request, arg);
    } while (r == -1 && errno == EINTR);
    return r;
}

void pl_camera_init(struct pl_camera *cam)
{
    memset(cam, 0, sizeof *cam);
    cam->fd = -1;
}

bool pl_camera_is_open(const struct pl_camera *cam)
{
    return cam->fd >= 0;
}

static int fail(struct pl_camera *cam, char *err, size_t errlen, const char *what)
{
    snprintf(err, errlen, "%s: %s", what, strerror(errno));
    pl_camera_close(cam);
    return -1;
}

int pl_camera_open(struct pl_camera *cam, const char *device, char *err, size_t errlen)
{
    pl_camera_close(cam);
    cam->fd = open(device, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (cam->fd < 0) {
        return fail(cam, err, errlen, device);
    }
    struct v4l2_format fmt;
    memset(&fmt, 0, sizeof fmt);
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    fmt.fmt.pix.width = 640;
    fmt.fmt.pix.height = 480;
    fmt.fmt.pix.pixelformat = V4L2_PIX_FMT_YUYV;
    fmt.fmt.pix.field = V4L2_FIELD_ANY;
    if (xioctl(cam->fd, VIDIOC_S_FMT, &fmt) < 0) {
        return fail(cam, err, errlen, "VIDIOC_S_FMT");
    }
    if (fmt.fmt.pix.pixelformat != V4L2_PIX_FMT_YUYV || fmt.fmt.pix.width == 0 || fmt.fmt.pix.height == 0
        || fmt.fmt.pix.width > 4096 || fmt.fmt.pix.height > 4096 || fmt.fmt.pix.width % 2 != 0
        || fmt.fmt.pix.bytesperline < fmt.fmt.pix.width * 2) {
        errno = ENOTSUP;
        return fail(cam, err, errlen, "camera gives no usable YUYV format");
    }
    cam->width = (int)fmt.fmt.pix.width;
    cam->height = (int)fmt.fmt.pix.height;
    cam->stride = fmt.fmt.pix.bytesperline;

    struct v4l2_requestbuffers req;
    memset(&req, 0, sizeof req);
    req.count = PL_CAMERA_BUFFERS;
    req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    req.memory = V4L2_MEMORY_MMAP;
    if (xioctl(cam->fd, VIDIOC_REQBUFS, &req) < 0) {
        return fail(cam, err, errlen, "VIDIOC_REQBUFS");
    }
    if (req.count < 1) {
        errno = ENOMEM;
        return fail(cam, err, errlen, "VIDIOC_REQBUFS");
    }
    unsigned count = req.count < PL_CAMERA_BUFFERS ? req.count : PL_CAMERA_BUFFERS;
    for (unsigned i = 0; i < count; i++) {
        struct v4l2_buffer buf;
        memset(&buf, 0, sizeof buf);
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = i;
        if (xioctl(cam->fd, VIDIOC_QUERYBUF, &buf) < 0) {
            return fail(cam, err, errlen, "VIDIOC_QUERYBUF");
        }
        void *start = mmap(NULL, buf.length, PROT_READ | PROT_WRITE, MAP_SHARED, cam->fd, (off_t)buf.m.offset);
        if (start == MAP_FAILED) {
            return fail(cam, err, errlen, "mmap");
        }
        cam->buffers[i].start = start;
        cam->buffers[i].length = buf.length;
        cam->buffer_count = i + 1;
        if (xioctl(cam->fd, VIDIOC_QBUF, &buf) < 0) {
            return fail(cam, err, errlen, "VIDIOC_QBUF");
        }
    }
    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (xioctl(cam->fd, VIDIOC_STREAMON, &type) < 0) {
        return fail(cam, err, errlen, "VIDIOC_STREAMON");
    }
    cam->streaming = true;
    return 0;
}

/* Wait for a frame and take it out of the driver's queue. */
static int dequeue(struct pl_camera *cam, struct v4l2_buffer *buf, const volatile sig_atomic_t *stop)
{
    for (int bad = 0; bad <= BAD_FRAMES_MAX; bad++) {
        struct pollfd pfd = {.fd = cam->fd, .events = POLLIN, .revents = 0};
        int r;
        do {
            r = poll(&pfd, 1, FRAME_TIMEOUT_MS);
        } while (r == -1 && errno == EINTR && (stop == NULL || !*stop));
        if (r <= 0 || (pfd.revents & POLLIN) == 0) {
            return -1;
        }
        memset(buf, 0, sizeof *buf);
        buf->type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf->memory = V4L2_MEMORY_MMAP;
        if (xioctl(cam->fd, VIDIOC_DQBUF, buf) < 0) {
            if (errno == EAGAIN) {
                continue;
            }
            return -1;
        }
        if (buf->index >= cam->buffer_count) {
            return -1;
        }
        size_t need = cam->stride * (size_t)(cam->height - 1) + (size_t)cam->width * 2;
        if ((buf->flags & V4L2_BUF_FLAG_ERROR) == 0 && buf->bytesused >= need
            && cam->buffers[buf->index].length >= need) {
            return 0;
        }
        if (xioctl(cam->fd, VIDIOC_QBUF, buf) < 0) { /* corrupt or short frame: next one */
            return -1;
        }
    }
    return -1;
}

int pl_camera_grab(struct pl_camera *cam, const volatile sig_atomic_t *stop)
{
    struct v4l2_buffer buf;
    if (!cam->streaming || dequeue(cam, &buf, stop) < 0) {
        return -1;
    }
    return xioctl(cam->fd, VIDIOC_QBUF, &buf) < 0 ? -1 : 0;
}

int pl_camera_read(struct pl_camera *cam, uint8_t *bgr, const volatile sig_atomic_t *stop)
{
    struct v4l2_buffer buf;
    if (!cam->streaming || dequeue(cam, &buf, stop) < 0) {
        return -1;
    }
    pl_yuyv_to_bgr(cam->buffers[buf.index].start, cam->stride, cam->width, cam->height, bgr);
    return xioctl(cam->fd, VIDIOC_QBUF, &buf) < 0 ? -1 : 0;
}

void pl_camera_close(struct pl_camera *cam)
{
    if (cam->fd >= 0 && cam->streaming) {
        int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        (void)xioctl(cam->fd, VIDIOC_STREAMOFF, &type);
    }
    for (unsigned i = 0; i < cam->buffer_count; i++) {
        (void)munmap(cam->buffers[i].start, cam->buffers[i].length);
    }
    if (cam->fd >= 0) {
        (void)close(cam->fd);
    }
    pl_camera_init(cam);
}
