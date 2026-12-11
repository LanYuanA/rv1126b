/*
 * isp_metrics_ab.c - Decoupled Dual-IMX415 Hardware FPS & Quantitative IQ Analyzer
 *
 * Phase 1 (Zero-CPU HW FPS measurement):
 *   Streams 4K NV12 from CAM0 (/dev/video23) and CAM1 (/dev/video31),
 *   skips `skip_frames` for 3A convergence, then measures exact hardware FPS
 *   over `fps_frames` with zero pixel processing inside the poll() loop
 *   (eliminating CPU slow-consumer backpressure).
 *
 * Phase 2 (Snapshot Pixel IQ Analysis):
 *   Copies the last converged 4K NV12 frame per camera into userspace memory,
 *   stops streaming cleanly, and computes quantitative IQ metrics:
 *     - Y luminance mean, P5 (shadow floor), P50 (median), P95 (highlight)
 *     - Dark-region (Y < P20) mean U / V (directly detects BLC-before-AWB purple tint!)
 *     - Global mean U / V and WB neutrality deviation
 *     - Flat-patch noise floor (sigma proxy) & edge sharpness (mean |Laplacian| + P90 edge)
 *     - Dual-camera consistency delta (|dY|, |dU|, |dV|, |TS_skew|)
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

#define NUM_BUFS 4
#define MAX_PLANES 2

struct cam_ctx {
    const char *name;
    const char *dev;
    const char *subdev;
    int fd;
    uint32_t w, h, stride, num_planes;
    void *buf_ptr[NUM_BUFS];
    size_t buf_len[NUM_BUFS];
    uint8_t *snap;
    size_t snap_len;
    int got;
    int measured;
    uint64_t first_ts_us;
    uint64_t last_ts_us;
    uint32_t first_seq;
    uint32_t last_seq;
};

struct iq_metrics {
    double y_mean;
    int y_p5, y_p50, y_p95;
    double clip_hi_pct, clip_lo_pct;
    double noise_flat_std;
    double sharpness_lap;
    double edge_p95_lap;
    double u_mean, v_mean, wb_err;
    double dark_u_mean, dark_v_mean;
};

static int xioctl(int fd, unsigned long req, void *arg)
{
    int r;
    do {
        r = ioctl(fd, req, arg);
    } while (r == -1 && errno == EINTR);
    return r;
}

static int read_subdev_ctrl(const char *subdev, uint32_t cid, int32_t *val)
{
    int fd = open(subdev, O_RDWR);
    if (fd < 0) return -1;
    struct v4l2_control c = { .id = cid, .value = 0 };
    int r = xioctl(fd, VIDIOC_G_CTRL, &c);
    close(fd);
    if (r == 0) *val = c.value;
    return r;
}

static int cam_open_init(struct cam_ctx *c, uint32_t w, uint32_t h)
{
    c->fd = open(c->dev, O_RDWR | O_NONBLOCK);
    if (c->fd < 0) {
        fprintf(stderr, "[%s] open %s failed: %s\n", c->name, c->dev, strerror(errno));
        return -1;
    }

    struct v4l2_format fmt;
    memset(&fmt, 0, sizeof(fmt));
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    fmt.fmt.pix_mp.width = w;
    fmt.fmt.pix_mp.height = h;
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

        c->buf_len[i] = planes[0].length;
        c->buf_ptr[i] = mmap(NULL, planes[0].length, PROT_READ | PROT_WRITE,
                             MAP_SHARED, c->fd, planes[0].m.mem_offset);
        if (c->buf_ptr[i] == MAP_FAILED) return -1;
        if (xioctl(c->fd, VIDIOC_QBUF, &buf) < 0) return -1;
    }

    c->snap = malloc(c->buf_len[0]);
    if (!c->snap) return -1;

    enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    if (xioctl(c->fd, VIDIOC_STREAMON, &type) < 0) return -1;
    return 0;
}

static void cam_close(struct cam_ctx *c)
{
    if (c->fd >= 0) {
        enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        xioctl(c->fd, VIDIOC_STREAMOFF, &type);
        for (int i = 0; i < NUM_BUFS; i++) {
            if (c->buf_ptr[i] && c->buf_ptr[i] != MAP_FAILED)
                munmap(c->buf_ptr[i], c->buf_len[i]);
        }
        close(c->fd);
        c->fd = -1;
    }
}

static void analyze_nv12(const uint8_t *nv12, uint32_t w, uint32_t h, uint32_t stride,
                         struct iq_metrics *m)
{
    uint64_t hist[256] = {0};
    uint64_t lap_hist[1024] = {0};
    uint64_t y_sum = 0, y_cnt = 0;
    uint64_t hi_cnt = 0, lo_cnt = 0;
    uint64_t lap_sum = 0, lap_cnt = 0;
    double flat_diff_sq = 0.0;
    uint64_t flat_cnt = 0;

    for (uint32_t y = 2; y < h - 2; y += 2) {
        const uint8_t *row = nv12 + (size_t)y * stride;
        const uint8_t *up  = nv12 + (size_t)(y - 1) * stride;
        const uint8_t *dn  = nv12 + (size_t)(y + 1) * stride;
        for (uint32_t x = 2; x < w - 2; x += 2) {
            uint8_t v = row[x];
            hist[v]++;
            y_sum += v;
            y_cnt++;
            if (v >= 250) hi_cnt++;
            if (v <= 5) lo_cnt++;

            int lap = abs(4 * (int)v - (int)row[x - 1] - (int)row[x + 1] - (int)up[x] - (int)dn[x]);
            lap_sum += (uint64_t)lap;
            lap_cnt++;
            lap_hist[lap < 1024 ? lap : 1023]++;

            /* Noise proxy in locally flat regions (|Laplacian| <= 6) */
            if (lap <= 6) {
                int d = (int)v - (int)row[x + 1];
                flat_diff_sq += (double)(d * d);
                flat_cnt++;
            }
        }
    }

    m->y_mean = (double)y_sum / (double)y_cnt;
    m->clip_hi_pct = 100.0 * (double)hi_cnt / (double)y_cnt;
    m->clip_lo_pct = 100.0 * (double)lo_cnt / (double)y_cnt;
    m->sharpness_lap = (double)lap_sum / (double)lap_cnt;
    /* For i.i.d. noise of std sigma, E[(x1-x2)^2] = 2*sigma^2 => sigma = sqrt(mean_sq / 2) */
    m->noise_flat_std = flat_cnt > 0 ? sqrt((flat_diff_sq / (double)flat_cnt) * 0.5) : 0.0;

    uint64_t acc = 0;
    int got5 = 0, got20 = 0, got50 = 0, got95 = 0;
    int y_p20 = 0;
    m->y_p5 = m->y_p50 = m->y_p95 = 0;
    for (int i = 0; i < 256; i++) {
        acc += hist[i];
        if (!got5  && acc * 100 >= y_cnt * 5)  { m->y_p5  = i; got5  = 1; }
        if (!got20 && acc * 100 >= y_cnt * 20) { y_p20    = i; got20 = 1; }
        if (!got50 && acc * 100 >= y_cnt * 50) { m->y_p50 = i; got50 = 1; }
        if (!got95 && acc * 100 >= y_cnt * 95) { m->y_p95 = i; got95 = 1; }
    }

    acc = 0;
    m->edge_p95_lap = 0;
    for (int i = 0; i < 1024; i++) {
        acc += lap_hist[i];
        if (acc * 100 >= lap_cnt * 95) {
            m->edge_p95_lap = (double)i;
            break;
        }
    }

    /* UV plane + Dark-region (shadow) UV check for BLC-before-AWB purple tint */
    const uint8_t *uv = nv12 + (size_t)h * stride;
    uint64_t u_sum = 0, v_sum = 0, uv_cnt = 0;
    uint64_t du_sum = 0, dv_sum = 0, duv_cnt = 0;
    for (uint32_t y = 0; y < h / 2; y += 2) {
        const uint8_t *yrow = nv12 + (size_t)(y * 2) * stride;
        const uint8_t *uvrow = uv + (size_t)y * stride;
        for (uint32_t x = 0; x < w; x += 4) {
            uint8_t u = uvrow[x];
            uint8_t v = uvrow[x + 1];
            u_sum += u;
            v_sum += v;
            uv_cnt++;
            if (yrow[x] <= y_p20) {
                du_sum += u;
                dv_sum += v;
                duv_cnt++;
            }
        }
    }
    m->u_mean = (double)u_sum / (double)uv_cnt;
    m->v_mean = (double)v_sum / (double)uv_cnt;
    m->wb_err = fabs(m->u_mean - 128.0) + fabs(m->v_mean - 128.0);
    m->dark_u_mean = duv_cnt > 0 ? (double)du_sum / (double)duv_cnt : 128.0;
    m->dark_v_mean = duv_cnt > 0 ? (double)dv_sum / (double)duv_cnt : 128.0;
}

int main(int argc, char **argv)
{
    int skip_frames = 35;
    int fps_frames = 30;
    const char *tag = "BASELINE";
    if (argc >= 2) skip_frames = atoi(argv[1]);
    if (argc >= 3) fps_frames = atoi(argv[2]);
    if (argc >= 4) tag = argv[3];

    struct cam_ctx cams[2] = {
        { .name = "CAM0", .dev = "/dev/video23", .subdev = "/dev/v4l-subdev5",  .fd = -1 },
        { .name = "CAM1", .dev = "/dev/video31", .subdev = "/dev/v4l-subdev10", .fd = -1 },
    };

    for (int i = 0; i < 2; i++) {
        if (cam_open_init(&cams[i], 3840, 2160) < 0) {
            cam_close(&cams[0]);
            cam_close(&cams[1]);
            return 1;
        }
    }

    int target = skip_frames + fps_frames;
    while (cams[0].got < target || cams[1].got < target) {
        struct pollfd pfds[2] = {
            { .fd = cams[0].fd, .events = POLLIN },
            { .fd = cams[1].fd, .events = POLLIN },
        };
        int ret = poll(pfds, 2, 5000);
        if (ret <= 0) {
            fprintf(stderr, "poll timeout/error: %d (%s)\n", ret, strerror(errno));
            break;
        }
        for (int i = 0; i < 2; i++) {
            if (!(pfds[i].revents & POLLIN)) continue;
            struct v4l2_buffer buf;
            struct v4l2_plane planes[MAX_PLANES];
            memset(&buf, 0, sizeof(buf));
            memset(planes, 0, sizeof(planes));
            buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
            buf.memory = V4L2_MEMORY_MMAP;
            buf.length = cams[i].num_planes;
            buf.m.planes = planes;
            if (xioctl(cams[i].fd, VIDIOC_DQBUF, &buf) < 0) continue;

            cams[i].got++;
            uint64_t ts_us = (uint64_t)buf.timestamp.tv_sec * 1000000ULL + buf.timestamp.tv_usec;
            if (cams[i].got > skip_frames && cams[i].measured < fps_frames) {
                if (cams[i].measured == 0) {
                    cams[i].first_ts_us = ts_us;
                    cams[i].first_seq = buf.sequence;
                }
                cams[i].last_ts_us = ts_us;
                cams[i].last_seq = buf.sequence;
                cams[i].measured++;
                if (cams[i].measured == fps_frames) {
                    cams[i].snap_len = planes[0].bytesused;
                    memcpy(cams[i].snap, cams[i].buf_ptr[buf.index], cams[i].snap_len);
                }
            }
            xioctl(cams[i].fd, VIDIOC_QBUF, &buf);
        }
    }

    /* Read live sensor exposure/gain/vblank while still streaming, then stop cleanly */
    int32_t exp_v[2] = {-1,-1}, gain_v[2] = {-1,-1}, vblk_v[2] = {-1,-1};
    for (int i = 0; i < 2; i++) {
        read_subdev_ctrl(cams[i].subdev, V4L2_CID_EXPOSURE, &exp_v[i]);
        read_subdev_ctrl(cams[i].subdev, V4L2_CID_ANALOGUE_GAIN, &gain_v[i]);
        read_subdev_ctrl(cams[i].subdev, V4L2_CID_VBLANK, &vblk_v[i]);
        cam_close(&cams[i]);
    }

    /* Phase 2: Offline pixel analysis (zero impact on HW FPS!) */
    printf("\n=== [%s] Dual-IMX415 Decoupled HW FPS & IQ Metrics ===\n", tag);
    struct iq_metrics m[2];
    for (int i = 0; i < 2; i++) {
        double dur = (cams[i].last_ts_us > cams[i].first_ts_us)
                     ? (cams[i].last_ts_us - cams[i].first_ts_us) / 1e6 : 1.0;
        double hw_fps = (cams[i].measured > 1) ? (cams[i].measured - 1) / dur : 0.0;
        uint32_t drops = (cams[i].last_seq - cams[i].first_seq + 1) - (uint32_t)cams[i].measured;
        analyze_nv12(cams[i].snap, cams[i].w, cams[i].h, cams[i].stride, &m[i]);
        printf("[%s %s] HW_FPS=%.2f (drops=%u) | exp=%d gain=%d (%.1fdB) vblank=%d\n"
               "   Y_mean=%.2f (P5=%d P50=%d P95=%d) | ClipHi=%.2f%% ClipLo=%.2f%%\n"
               "   Noise_FlatStd=%.3f | Sharpness_Lap=%.2f (P95_Edge=%.0f)\n"
               "   Global_UV=(%.2f, %.2f) WB_dev=%.2f | Shadow_UV=(%.2f, %.2f)\n",
               cams[i].name, cams[i].dev, hw_fps, drops,
               exp_v[i], gain_v[i], gain_v[i] * 0.3, vblk_v[i],
               m[i].y_mean, m[i].y_p5, m[i].y_p50, m[i].y_p95,
               m[i].clip_hi_pct, m[i].clip_lo_pct,
               m[i].noise_flat_std, m[i].sharpness_lap, m[i].edge_p95_lap,
               m[i].u_mean, m[i].v_mean, m[i].wb_err,
               m[i].dark_u_mean, m[i].dark_v_mean);
        free(cams[i].snap);
    }
    printf("[Dual-Cam Delta] |dY|=%.2f  |dU|=%.2f  |dV|=%.2f  |TS_skew|=%.2f ms\n",
           fabs(m[0].y_mean - m[1].y_mean), fabs(m[0].u_mean - m[1].u_mean),
           fabs(m[0].v_mean - m[1].v_mean),
           fabs((double)((int64_t)cams[0].last_ts_us - (int64_t)cams[1].last_ts_us)) / 1000.0);
    return 0;
}
