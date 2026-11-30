#include "follow.h"

#include <math.h>
#include <string.h>

#define ZOOM 2.5      /* crop side / face width */
#define TAU_POS 0.18
#define TAU_SIZE 0.40
#define DEAD 0.04     /* of the crop side */
#define LOST_S 1.0
#define DRIFT_TAU 2.5
#define DOWN 0.12     /* the crop centre sits this fraction of the face height below the face */

static void put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)((v >> 24) & 0xFF);
}

static uint32_t get_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

void rcf_pack_header(uint8_t out[RCF_HEADER_SIZE], uint32_t w, uint32_t h, uint32_t flags, uint32_t seq)
{
    memcpy(out, "RCF1", 4);
    put_u32(out + 4, w);
    put_u32(out + 8, h);
    put_u32(out + 12, flags);
    put_u32(out + 16, seq);
}

bool rcf_unpack_header(const uint8_t in[RCF_HEADER_SIZE], uint32_t *w, uint32_t *h, uint32_t *flags, uint32_t *seq)
{
    if (memcmp(in, "RCF1", 4) != 0) {
        return false;
    }
    *w = get_u32(in + 4);
    *h = get_u32(in + 8);
    *flags = get_u32(in + 12);
    *seq = get_u32(in + 16);
    return true;
}

static double clampd(double v, double lo, double hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

/* Python's round(): halves go to the even neighbour. */
static int round_even(double v)
{
    return (int)nearbyint(v);
}

struct rcf_crop rcf_crop_square(double cx, double cy, double side, int fw, int fh)
{
    struct rcf_crop c;
    double most = fw < fh ? fw : fh;
    c.side = round_even(fmax(8.0, fmin(side, most)));
    c.x0 = round_even(fmin(fmax(cx - c.side / 2.0, 0.0), (double)(fw - c.side)));
    c.y0 = round_even(fmin(fmax(cy - c.side / 2.0, 0.0), (double)(fh - c.side)));
    return c;
}

void rcf_follower_init(struct rcf_follower *f, int fw, int fh)
{
    memset(f, 0, sizeof *f);
    f->fw = fw;
    f->fh = fh;
    f->min_side = 0.35 * fh;
    f->max_side = fw < fh ? fw : fh;
}

bool rcf_follower_seen(const struct rcf_follower *f)
{
    return f->started && f->lost < LOST_S;
}

void rcf_follower_update(struct rcf_follower *f, const struct rcf_face *face, double dt, double *cx, double *cy,
                         double *side)
{
    double tau_p = TAU_POS;
    double tau_s = TAU_SIZE;
    if (face != NULL) {
        double tx = face->x + face->w / 2;
        double ty = face->y + face->h / 2 + DOWN * face->h;
        double ts = clampd(face->w * ZOOM, f->min_side, f->max_side);
        f->lost = 0.0;
        if (!f->started) {
            f->started = true;
            f->cx = f->tx = tx;
            f->cy = f->ty = ty;
            f->side = f->ts = ts;
        } else {
            double dead = DEAD * f->side;
            if (fabs(tx - f->tx) > dead || fabs(ty - f->ty) > dead) {
                f->tx = tx;
                f->ty = ty;
            }
            if (fabs(ts - f->ts) > 2 * dead) {
                f->ts = ts;
            }
        }
    } else if (!f->started) {
        *cx = f->fw / 2.0;
        *cy = f->fh / 2.0;
        *side = f->max_side;
        return;
    } else {
        f->lost += dt;
        tau_p = tau_s = TAU_SIZE;
        if (f->lost >= LOST_S) {
            f->tx = f->fw / 2.0;
            f->ty = f->fh / 2.0;
            f->ts = 0.8 * f->max_side;
            tau_p = tau_s = DRIFT_TAU;
        }
    }
    double kp = 1 - exp(-dt / tau_p);
    double ks = 1 - exp(-dt / tau_s);
    f->cx += (f->tx - f->cx) * kp;
    f->cy += (f->ty - f->cy) * kp;
    f->side += (f->ts - f->side) * ks;
    *cx = f->cx;
    *cy = f->cy;
    *side = f->side;
}

/* Mean of the source pixels a destination pixel covers, edges weighted by coverage. */
static void area_pixel(const uint8_t *frame, int fw, struct rcf_crop crop, double sx0, double sx1, double sy0,
                       double sy1, uint8_t *out)
{
    double sum[3] = {0.0, 0.0, 0.0};
    double total = 0.0;
    int y_first = (int)floor(sy0);
    int y_last = (int)ceil(sy1) - 1;
    int x_first = (int)floor(sx0);
    int x_last = (int)ceil(sx1) - 1;
    for (int y = y_first; y <= y_last; y++) {
        double wy = fmin(sy1, y + 1.0) - fmax(sy0, (double)y);
        int yy = y < 0 ? 0 : (y >= crop.side ? crop.side - 1 : y);
        const uint8_t *row = frame + ((size_t)(crop.y0 + yy) * (size_t)fw + (size_t)crop.x0) * 3;
        for (int x = x_first; x <= x_last; x++) {
            double w = wy * (fmin(sx1, x + 1.0) - fmax(sx0, (double)x));
            int xx = x < 0 ? 0 : (x >= crop.side ? crop.side - 1 : x);
            const uint8_t *p = row + (size_t)xx * 3;
            sum[0] += w * p[0];
            sum[1] += w * p[1];
            sum[2] += w * p[2];
            total += w;
        }
    }
    for (int c = 0; c < 3; c++) {
        double v = total > 0.0 ? sum[c] / total + 0.5 : 0.0;
        out[c] = (uint8_t)(v < 0.0 ? 0.0 : (v > 255.0 ? 255.0 : v));
    }
}

void rcf_render(const uint8_t *frame, int fw, struct rcf_crop crop, uint8_t *bgra, int size, bool smooth)
{
    double scale = (double)crop.side / (double)size;
    for (int y = 0; y < size; y++) {
        uint8_t *row = bgra + (size_t)y * (size_t)size * 4;
        for (int x = 0; x < size; x++) {
            uint8_t *out = row + (size_t)(size - 1 - x) * 4; /* mirrored */
            if (smooth && crop.side > size) {
                area_pixel(frame, fw, crop, x * scale, (x + 1) * scale, y * scale, (y + 1) * scale, out);
            } else if (smooth) {
                /* enlarging (a face close to the camera): a half-pixel window, i.e. bilinear */
                double mx = (x + 0.5) * scale;
                double my = (y + 0.5) * scale;
                area_pixel(frame, fw, crop, mx - 0.5, mx + 0.5, my - 0.5, my + 0.5, out);
            } else {
                /* nearest neighbour: index = i * side // size */
                int sx = (int)((long)x * crop.side / size);
                int sy = (int)((long)y * crop.side / size);
                const uint8_t *p = frame + ((size_t)(crop.y0 + sy) * (size_t)fw + (size_t)(crop.x0 + sx)) * 3;
                out[0] = p[0];
                out[1] = p[1];
                out[2] = p[2];
            }
            out[3] = 255;
        }
    }
}
