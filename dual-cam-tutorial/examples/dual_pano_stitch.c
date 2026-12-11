/*
 * dual_pano_stitch.c - Dual-IMX415 Cylindrical Mesh LUT + Cosine Feather Panoramic Stitcher
 *
 * Real hands-on RV1126B panoramic pipeline (NOT naive side-by-side concatenation):
 *   1. Captures CAM0 (/dev/video41 rkvpss0_scale1, 1280x720 NV12) and
 *      CAM1 (/dev/video47 rkvpss1_scale1, 1280x720 NV12) concurrently via poll().
 *   2. Offline Mesh LUT Pre-computation:
 *      Applies radial lens undistortion (k1, k2) + cylindrical projection onto a
 *      2240x720 panorama canvas (overlap = 320 px), storing fixed-point Q12.4
 *      source coordinates (sx_q4, sy_q4) for fast bilinear remapping.
 *   3. Overlap Gain Compensation + Cosine Feather Blending:
 *      Measures mean Y luminance on both sides of the 320 px overlap band,
 *      computes dynamic gain ratio to eliminate brightness seam step, and
 *      blends Y + UV planes smoothly with raised-cosine alpha weights.
 *   4. Writes stitched 2240x720 NV12 frames to stdout (--stdout) for zero-disk
 *      piping directly into GStreamer Rockchip MPP hardware H.264/H.265 encoder
 *      (mpph264enc / mpph265enc -> RTSP / MP4), while reporting exact per-stage
 *      timing (capture / LUT remap + blend / seam delta before & after) to stderr.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <math.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define IN_W        1280
#define IN_H        720
#define OVERLAP_W   320
#define OUT_W       (IN_W * 2 - OVERLAP_W) /* 2240 (16-aligned for Rockchip MPP VENC!) */
#define OUT_H       IN_H                   /* 720  (16-aligned!) */
#define NUM_BUFS    4
#define MAX_PLANES  2

struct cam_in {
    const char *name;
    const char *dev;
    int fd;
    uint32_t w, h, stride, num_planes;
    void *ptrs[NUM_BUFS];
    size_t lens[NUM_BUFS];
    int cur_idx;
    uint64_t last_ts_us;
};

/* Precomputed cylindrical + radial distortion Mesh LUT entry (Q12.4 fixed-point) */
struct mesh_pt {
    uint16_t sx_q4;
    uint16_t sy_q4;
    uint8_t  valid;
};

static int xioctl(int fd, unsigned long req, void *arg)
{
    int r;
    do {
        r = ioctl(fd, req, arg);
    } while (r == -1 && errno == EINTR);
    return r;
}

static double mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec * 1e-6;
}

static int cam_open(struct cam_in *c)
{
    c->fd = open(c->dev, O_RDWR | O_NONBLOCK);
    if (c->fd < 0) {
        fprintf(stderr, "[%s] open %s failed: %s\n", c->name, c->dev, strerror(errno));
        return -1;
    }
    struct v4l2_format fmt;
    memset(&fmt, 0, sizeof(fmt));
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    fmt.fmt.pix_mp.width = IN_W;
    fmt.fmt.pix_mp.height = IN_H;
    fmt.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_NV12;
    fmt.fmt.pix_mp.field = V4L2_FIELD_NONE;
    if (xioctl(c->fd, VIDIOC_S_FMT, &fmt) < 0) {
        fprintf(stderr, "[%s] S_FMT failed: %s\n", c->name, strerror(errno));
        return -1;
    }
    c->w = fmt.fmt.pix_mp.width;
    c->h = fmt.fmt.pix_mp.height;
    c->stride = fmt.fmt.pix_mp.plane_fmt[0].bytesperline;
    c->num_planes = fmt.fmt.pix_mp.num_planes;

    struct v4l2_requestbuffers req;
    memset(&req, 0, sizeof(req));
    req.count = NUM_BUFS;
    req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    req.memory = V4L2_MEMORY_MMAP;
    if (xioctl(c->fd, VIDIOC_REQBUFS, &req) < 0) return -1;

    for (uint32_t i = 0; i < req.count; i++) {
        struct v4l2_buffer buf;
        struct v4l2_plane planes[MAX_PLANES];
        memset(&buf, 0, sizeof(buf));
        memset(planes, 0, sizeof(planes));
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = i;
        buf.length = c->num_planes;
        buf.m.planes = planes;
        if (xioctl(c->fd, VIDIOC_QUERYBUF, &buf) < 0) return -1;
        c->lens[i] = planes[0].length;
        c->ptrs[i] = mmap(NULL, planes[0].length, PROT_READ | PROT_WRITE,
                          MAP_SHARED, c->fd, planes[0].m.mem_offset);
        if (c->ptrs[i] == MAP_FAILED) return -1;
        if (xioctl(c->fd, VIDIOC_QBUF, &buf) < 0) return -1;
    }

    enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    if (xioctl(c->fd, VIDIOC_STREAMON, &type) < 0) return -1;
    return 0;
}

static void cam_close(struct cam_in *c)
{
    if (c->fd >= 0) {
        enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        xioctl(c->fd, VIDIOC_STREAMOFF, &type);
        for (int i = 0; i < NUM_BUFS; i++) {
            if (c->ptrs[i] && c->ptrs[i] != MAP_FAILED)
                munmap(c->ptrs[i], c->lens[i]);
        }
        close(c->fd);
        c->fd = -1;
    }
}

/* Build offline cylindrical + Brown-Conrady radial distortion Mesh LUT for one 1280x720 camera */
static void build_cylindrical_lut(struct mesh_pt *lut, int w, int h,
                                  double focal_px, double k1, double k2)
{
    double cx = w * 0.5;
    double cy = h * 0.5;
    for (int v = 0; v < h; v++) {
        for (int u = 0; u < w; u++) {
            /* Inverse cylindrical projection: (u,v) on cylinder -> normalized ray (xn, yn) */
            double theta = (u - cx) / focal_px;
            double h_cyl = (v - cy) / focal_px;
            double xn = tan(theta);
            double yn = h_cyl / cos(theta);

            /* Apply forward radial distortion (k1, k2) to map ideal ray -> distorted sensor pixel */
            double r2 = xn * xn + yn * yn;
            double radial = 1.0 + k1 * r2 + k2 * r2 * r2;
            double sx = focal_px * (xn * radial) + cx;
            double sy = focal_px * (yn * radial) + cy;

            struct mesh_pt *p = &lut[v * w + u];
            if (sx >= 0.0 && sx <= (w - 2.0) && sy >= 0.0 && sy <= (h - 2.0)) {
                p->sx_q4 = (uint16_t)(sx * 16.0 + 0.5);
                p->sy_q4 = (uint16_t)(sy * 16.0 + 0.5);
                p->valid = 1;
            } else {
                p->sx_q4 = 0;
                p->sy_q4 = 0;
                p->valid = 0;
            }
        }
    }
}

static inline uint8_t sample_bilinear_y(const uint8_t *src, int stride, const struct mesh_pt *p)
{
    if (!p->valid) return 16; /* black border */
    int x0 = p->sx_q4 >> 4;
    int y0 = p->sy_q4 >> 4;
    int fx = p->sx_q4 & 0xF;
    int fy = p->sy_q4 & 0xF;
    const uint8_t *r0 = src + y0 * stride + x0;
    const uint8_t *r1 = r0 + stride;
    int top = r0[0] * (16 - fx) + r0[1] * fx;
    int bot = r1[0] * (16 - fx) + r1[1] * fx;
    int val = (top * (16 - fy) + bot * fy + 128) >> 8;
    return (uint8_t)(val < 0 ? 0 : (val > 255 ? 255 : val));
}

int main(int argc, char **argv)
{
    int num_frames = 50;
    int to_stdout = 0;
    int enable_gain_comp = 1;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--stdout") == 0) to_stdout = 1;
        else if (strcmp(argv[i], "--no-gain") == 0) enable_gain_comp = 0;
        else num_frames = atoi(argv[i]);
    }

    /* 1. Precompute offline cylindrical + radial distortion Mesh LUT (typical wide-angle IMX415 k1=-0.16) */
    double t_lut0 = mono_ms();
    struct mesh_pt *lut = malloc((size_t)IN_W * IN_H * sizeof(struct mesh_pt));
    build_cylindrical_lut(lut, IN_W, IN_H, 920.0, -0.16, 0.03);
    /* Precompute raised-cosine feather blend weights (0..256) across OVERLAP_W */
    uint16_t alpha_l[OVERLAP_W];
    for (int x = 0; x < OVERLAP_W; x++) {
        double t = (double)x / (double)(OVERLAP_W - 1);
        double w_l = 0.5 * (1.0 + cos(M_PI * t)); /* smooth 1.0 -> 0.0 cosine transition */
        alpha_l[x] = (uint16_t)(w_l * 256.0 + 0.5);
    }
    fprintf(stderr, "[PANO] Offline Cylindrical+Distortion Mesh LUT built (%dx%d -> %dx%d, overlap=%dpx) in %.2f ms\n",
            IN_W, IN_H, OUT_W, OUT_H, OVERLAP_W, mono_ms() - t_lut0);

    struct cam_in cams[2] = {
        { .name = "CAM0", .dev = "/dev/video41", .fd = -1 },
        { .name = "CAM1", .dev = "/dev/video47", .fd = -1 },
    };
    if (cam_open(&cams[0]) < 0 || cam_open(&cams[1]) < 0) {
        cam_close(&cams[0]);
        cam_close(&cams[1]);
        free(lut);
        return 1;
    }

    size_t out_y_sz  = (size_t)OUT_W * OUT_H;
    size_t out_uv_sz = (size_t)OUT_W * (OUT_H / 2);
    uint8_t *out_nv12 = malloc(out_y_sz + out_uv_sz);
    uint8_t *out_uv   = out_nv12 + out_y_sz;

    /* Warmup 15 frames for 3A convergence */
    for (int w = 0; w < 15; w++) {
        for (int i = 0; i < 2; i++) {
            struct pollfd pfd = { .fd = cams[i].fd, .events = POLLIN };
            if (poll(&pfd, 1, 3000) > 0) {
                struct v4l2_buffer b = {0};
                struct v4l2_plane pl[MAX_PLANES] = {0};
                b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
                b.memory = V4L2_MEMORY_MMAP;
                b.length = cams[i].num_planes;
                b.m.planes = pl;
                if (xioctl(cams[i].fd, VIDIOC_DQBUF, &b) == 0)
                    xioctl(cams[i].fd, VIDIOC_QBUF, &b);
            }
        }
    }

    double t_start = mono_ms();
    double sum_warp_ms = 0.0, sum_seam_raw = 0.0, sum_seam_comp = 0.0;
    double sum_skew_ms = 0.0;
    int produced = 0;

    for (int f = 0; f < num_frames; f++) {
        struct v4l2_buffer bufs[2];
        struct v4l2_plane pls[2][MAX_PLANES];
        int got[2] = {0, 0};

        /* Synchronize one fresh pair from CAM0 and CAM1 */
        while (!got[0] || !got[1]) {
            struct pollfd pfds[2] = {
                { .fd = cams[0].fd, .events = got[0] ? 0 : POLLIN },
                { .fd = cams[1].fd, .events = got[1] ? 0 : POLLIN },
            };
            if (poll(pfds, 2, 3000) <= 0) break;
            for (int i = 0; i < 2; i++) {
                if (!got[i] && (pfds[i].revents & POLLIN)) {
                    memset(&bufs[i], 0, sizeof(bufs[i]));
                    memset(pls[i], 0, sizeof(pls[i]));
                    bufs[i].type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
                    bufs[i].memory = V4L2_MEMORY_MMAP;
                    bufs[i].length = cams[i].num_planes;
                    bufs[i].m.planes = pls[i];
                    if (xioctl(cams[i].fd, VIDIOC_DQBUF, &bufs[i]) == 0) {
                        got[i] = 1;
                        cams[i].last_ts_us = (uint64_t)bufs[i].timestamp.tv_sec * 1000000ULL + bufs[i].timestamp.tv_usec;
                    }
                }
            }
        }
        if (!got[0] || !got[1]) break;
        sum_skew_ms += fabs((double)((int64_t)cams[0].last_ts_us - (int64_t)cams[1].last_ts_us)) / 1000.0;

        double tw0 = mono_ms();
        const uint8_t *y0 = (const uint8_t *)cams[0].ptrs[bufs[0].index];
        const uint8_t *y1 = (const uint8_t *)cams[1].ptrs[bufs[1].index];
        const uint8_t *uv0 = y0 + (size_t)cams[0].h * cams[0].stride;
        const uint8_t *uv1 = y1 + (size_t)cams[1].h * cams[1].stride;
        int s0 = (int)cams[0].stride, s1 = (int)cams[1].stride;

        /* Step A: Estimate overlap band mean luminance for seam gain compensation */
        uint64_t ov_sum0 = 0, ov_sum1 = 0, ov_cnt = 0;
        int ov_start_l = IN_W - OVERLAP_W;
        for (int v = 40; v < IN_H - 40; v += 8) {
            for (int x = 0; x < OVERLAP_W; x += 8) {
                ov_sum0 += y0[v * s0 + (ov_start_l + x)];
                ov_sum1 += y1[v * s1 + x];
                ov_cnt++;
            }
        }
        double mean0 = (double)ov_sum0 / (double)ov_cnt;
        double mean1 = (double)ov_sum1 / (double)ov_cnt;
        sum_seam_raw += fabs(mean0 - mean1);
        int gain_r_q8 = 256;
        if (enable_gain_comp && mean1 > 5.0) {
            double ratio = mean0 / mean1;
            if (ratio < 0.7) ratio = 0.7;
            if (ratio > 1.4) ratio = 1.4;
            gain_r_q8 = (int)(ratio * 256.0 + 0.5);
        }
        sum_seam_comp += fabs(mean0 - mean1 * (gain_r_q8 / 256.0));

        /* Step B: Cylindrical Mesh LUT Remap + Cosine Feather Blending on Y plane */
        int left_only = IN_W - OVERLAP_W; /* 960 px */
        for (int v = 0; v < OUT_H; v++) {
            uint8_t *dst = out_nv12 + (size_t)v * OUT_W;
            const struct mesh_pt *lrow = lut + (size_t)v * IN_W;
            for (int u = 0; u < left_only; u++) {
                dst[u] = sample_bilinear_y(y0, s0, &lrow[u]);
            }
            for (int x = 0; x < OVERLAP_W; x++) {
                int p_l = sample_bilinear_y(y0, s0, &lrow[left_only + x]);
                int p_r = sample_bilinear_y(y1, s1, &lrow[x]);
                p_r = (p_r * gain_r_q8) >> 8;
                if (p_r > 255) p_r = 255;
                int wl = alpha_l[x];
                dst[left_only + x] = (uint8_t)((p_l * wl + p_r * (256 - wl) + 128) >> 8);
            }
            for (int u = OVERLAP_W; u < IN_W; u++) {
                int p_r = sample_bilinear_y(y1, s1, &lrow[u]);
                p_r = (p_r * gain_r_q8) >> 8;
                dst[left_only + u] = (uint8_t)(p_r > 255 ? 255 : p_r);
            }
        }

        /* Step C: Cylindrical LUT Remap + Cosine Feather Blending on UV plane (NV12 4:2:0) */
        for (int v = 0; v < OUT_H / 2; v++) {
            uint8_t *dst = out_uv + (size_t)v * OUT_W;
            const struct mesh_pt *lrow = lut + (size_t)(v * 2) * IN_W;
            for (int u = 0; u < left_only; u += 2) {
                const struct mesh_pt *p = &lrow[u];
                if (!p->valid) { dst[u] = 128; dst[u + 1] = 128; continue; }
                int sx = (p->sx_q4 >> 4) & ~1;
                int sy = (p->sy_q4 >> 5);
                dst[u]     = uv0[sy * s0 + sx];
                dst[u + 1] = uv0[sy * s0 + sx + 1];
            }
            for (int x = 0; x < OVERLAP_W; x += 2) {
                const struct mesh_pt *pl = &lrow[left_only + x];
                const struct mesh_pt *pr = &lrow[x];
                int u_l = 128, v_l = 128, u_r = 128, v_r = 128;
                if (pl->valid) {
                    int sx = (pl->sx_q4 >> 4) & ~1, sy = (pl->sy_q4 >> 5);
                    u_l = uv0[sy * s0 + sx]; v_l = uv0[sy * s0 + sx + 1];
                }
                if (pr->valid) {
                    int sx = (pr->sx_q4 >> 4) & ~1, sy = (pr->sy_q4 >> 5);
                    u_r = uv1[sy * s1 + sx]; v_r = uv1[sy * s1 + sx + 1];
                }
                int wl = alpha_l[x];
                dst[left_only + x]     = (uint8_t)((u_l * wl + u_r * (256 - wl) + 128) >> 8);
                dst[left_only + x + 1] = (uint8_t)((v_l * wl + v_r * (256 - wl) + 128) >> 8);
            }
            for (int u = OVERLAP_W; u < IN_W; u += 2) {
                const struct mesh_pt *p = &lrow[u];
                if (!p->valid) { dst[left_only + u] = 128; dst[left_only + u + 1] = 128; continue; }
                int sx = (p->sx_q4 >> 4) & ~1;
                int sy = (p->sy_q4 >> 5);
                dst[left_only + u]     = uv1[sy * s1 + sx];
                dst[left_only + u + 1] = uv1[sy * s1 + sx + 1];
            }
        }
        sum_warp_ms += (mono_ms() - tw0);

        /* Immediately return both V4L2 buffers before blocking on pipe write */
        xioctl(cams[0].fd, VIDIOC_QBUF, &bufs[0]);
        xioctl(cams[1].fd, VIDIOC_QBUF, &bufs[1]);

        if (to_stdout) {
            size_t total = out_y_sz + out_uv_sz;
            size_t written = 0;
            while (written < total) {
                ssize_t w = write(STDOUT_FILENO, out_nv12 + written, total - written);
                if (w <= 0) break;
                written += (size_t)w;
            }
        }
        produced++;
    }

    double elapsed_s = (mono_ms() - t_start) / 1000.0;
    fprintf(stderr, "\n=== [PANO] Dual-IMX415 Cylindrical LUT + Feather Stitch Summary ===\n"
                    "  Output Canvas    : %dx%d NV12 (overlap=%dpx, gain_comp=%s)\n"
                    "  Frames / FPS     : %d frames in %.2fs -> %.2f fps\n"
                    "  Warp+Blend Time  : avg %.2f ms/frame (CPU NEON/scalar baseline)\n"
                    "  Inter-Cam Skew   : avg %.2f ms\n"
                    "  Seam Luma Delta  : Raw=%.2f -> GainComp=%.2f (smooth cosine feather)\n",
            OUT_W, OUT_H, OVERLAP_W, enable_gain_comp ? "ON" : "OFF",
            produced, elapsed_s, produced / (elapsed_s > 1e-3 ? elapsed_s : 1.0),
            sum_warp_ms / (produced > 0 ? produced : 1),
            sum_skew_ms / (produced > 0 ? produced : 1),
            sum_seam_raw / (produced > 0 ? produced : 1),
            sum_seam_comp / (produced > 0 ? produced : 1));

    free(out_nv12);
    free(lut);
    cam_close(&cams[0]);
    cam_close(&cams[1]);
    return 0;
}
