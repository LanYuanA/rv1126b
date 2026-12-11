/*
 * isp_metrics_ab.c - Dual-IMX415 Quantitative ISP Image Quality & Consistency Analyzer
 *
 * Captures 4K NV12 frames from CAM0 (/dev/video23) and CAM1 (/dev/video31),
 * reads live IMX415 sensor exposure/gain/vblank from v4l-subdev5 & v4l-subdev10,
 * and computes quantitative IQ metrics directly on RV1126B:
 *   - Y luminance mean, P5/P50/P95 percentiles, highlight/shadow clip ratio
 *   - Local noise floor estimate (median absolute horizontal diff in flat patches)
 *   - Edge sharpness score (mean |Laplacian| gradient)
 *   - Chroma neutrality (mean U, mean V, distance to neutral 128)
 *   - Dual-camera consistency delta (|Y0-Y1|, |U0-U1|, |V0-V1|, timestamp skew)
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
    int got;
    uint64_t last_ts_us;
};

struct iq_metrics {
    double y_mean;
    int y_p5, y_p50, y_p95;
    double clip_hi_pct;
    double clip_lo_pct;
    double noise_mad;
    double sharpness;
    double u_mean, v_mean;
    double wb_err;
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
    if (xioctl(c->fd, VIDIOC_REQBUFS, &req) < 0) {
        fprintf(stderr, "[%s] REQBUFS failed: %s\n", c->name, strerror(errno));
        return -1;
    }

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

    enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    if (xioctl(c->fd, VIDIOC_STREAMON, &type) < 0) {
        fprintf(stderr, "[%s] STREAMON failed: %s\n", c->name, strerror(errno));
        return -1;
    }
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

/* Compute quantitative IQ metrics on NV12 frame (subsampled 2x2 for fast real-time stats) */
static void analyze_nv12(const uint8_t *nv12, uint32_t w, uint32_t h, uint32_t stride,
                         struct iq_metrics *m)
{
    uint64_t hist[256] = {0};
    uint64_t y_sum = 0, y_cnt = 0;
    uint64_t hi_cnt = 0, lo_cnt = 0;
    uint64_t lap_sum = 0, lap_cnt = 0;
    uint64_t diff_hist[256] = {0}, diff_cnt = 0;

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

            int d = abs((int)v - (int)row[x + 1]);
            diff_hist[d]++;
            diff_cnt++;
        }
    }

    m->y_mean = (double)y_sum / (double)y_cnt;
    m->clip_hi_pct = 100.0 * (double)hi_cnt / (double)y_cnt;
    m->clip_lo_pct = 100.0 * (double)lo_cnt / (double)y_cnt;
    m->sharpness = (double)lap_sum / (double)lap_cnt;

    /* Percentiles from Y histogram */
    uint64_t acc = 0;
    m->y_p5 = m->y_p50 = m->y_p95 = 0;
    int got5 = 0, got50 = 0, got95 = 0;
    for (int i = 0; i < 256; i++) {
        acc += hist[i];
        if (!got5  && acc * 100 >= y_cnt * 5)  { m->y_p5  = i; got5  = 1; }
        if (!got50 && acc * 100 >= y_cnt * 50) { m->y_p50 = i; got50 = 1; }
        if (!got95 && acc * 100 >= y_cnt * 95) { m->y_p95 = i; got95 = 1; }
    }

    /* Noise floor proxy: 30th percentile of |I(x) - I(x+1)| in low-gradient pixels */
    acc = 0;
    m->noise_mad = 0;
    for (int i = 0; i < 256; i++) {
        acc += diff_hist[i];
        if (acc * 100 >= diff_cnt * 50) {
            m->noise_mad = (double)i;
            break;
        }
    }

    /* UV plane (starts immediately after h * stride bytes in single-plane NV12) */
    const uint8_t *uv = nv12 + (size_t)h * stride;
    uint64_t u_sum = 0, v_sum = 0, uv_cnt = 0;
    for (uint32_t y = 0; y < h / 2; y += 2) {
        const uint8_t *row = uv + (size_t)y * stride;
        for (uint32_t x = 0; x < w; x += 4) {
            u_sum += row[x];
            v_sum += row[x + 1];
            uv_cnt++;
        }
    }
    m->u_mean = (double)u_sum / (double)uv_cnt;
    m->v_mean = (double)v_sum / (double)uv_cnt;
    m->wb_err = fabs(m->u_mean - 128.0) + fabs(m->v_mean - 128.0);
}

int main(int argc, char **argv)
{
    int skip_frames = 25;
    int measure_frames = 10;
    const char *dump_prefix = NULL;
    if (argc >= 2) skip_frames = atoi(argv[1]);
    if (argc >= 3) measure_frames = atoi(argv[2]);
    if (argc >= 4) dump_prefix = argv[3];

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

    printf("Started dual 4K NV12 capture: skip=%d measure=%d\n", skip_frames, measure_frames);

    struct iq_metrics sum_m[2];
    memset(sum_m, 0, sizeof(sum_m));
    int measured[2] = {0, 0};
    int dumped[2] = {0, 0};
    int total_target = skip_frames + measure_frames;

    struct timespec t_start, t_end;
    int timing_started = 0;

    while (cams[0].got < total_target || cams[1].got < total_target) {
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
            cams[i].last_ts_us = (uint64_t)buf.timestamp.tv_sec * 1000000ULL + buf.timestamp.tv_usec;

            if (cams[i].got > skip_frames && measured[i] < measure_frames) {
                if (!timing_started) {
                    clock_gettime(CLOCK_MONOTONIC, &t_start);
                    timing_started = 1;
                }
                struct iq_metrics m;
                analyze_nv12((const uint8_t *)cams[i].buf_ptr[buf.index],
                             cams[i].w, cams[i].h, cams[i].stride, &m);
                sum_m[i].y_mean      += m.y_mean;
                sum_m[i].y_p5        += m.y_p5;
                sum_m[i].y_p50       += m.y_p50;
                sum_m[i].y_p95       += m.y_p95;
                sum_m[i].clip_hi_pct += m.clip_hi_pct;
                sum_m[i].clip_lo_pct += m.clip_lo_pct;
                sum_m[i].noise_mad   += m.noise_mad;
                sum_m[i].sharpness   += m.sharpness;
                sum_m[i].u_mean      += m.u_mean;
                sum_m[i].v_mean      += m.v_mean;
                sum_m[i].wb_err      += m.wb_err;
                measured[i]++;

                if (dump_prefix && !dumped[i]) {
                    char path[256];
                    snprintf(path, sizeof(path), "%s_%s.nv12", dump_prefix, cams[i].name);
                    FILE *fp = fopen(path, "wb");
                    if (fp) {
                        fwrite(cams[i].buf_ptr[buf.index], 1, planes[0].bytesused, fp);
                        fclose(fp);
                        printf("Saved %s (%u bytes)\n", path, planes[0].bytesused);
                    }
                    dumped[i] = 1;
                }
            }
            xioctl(cams[i].fd, VIDIOC_QBUF, &buf);
        }
    }
    clock_gettime(CLOCK_MONOTONIC, &t_end);
    double elapsed_s = (t_end.tv_sec - t_start.tv_sec) + (t_end.tv_nsec - t_start.tv_nsec) / 1e9;

    printf("\n=== Dual-IMX415 Quantitative ISP Metrics (avg over %d frames, elapsed=%.2fs) ===\n",
           measure_frames, elapsed_s);
    double ym[2] = {0}, um[2] = {0}, vm[2] = {0};
    for (int i = 0; i < 2; i++) {
        int n = measured[i] > 0 ? measured[i] : 1;
        int32_t exp_v = -1, gain_v = -1, vblk_v = -1;
        read_subdev_ctrl(cams[i].subdev, V4L2_CID_EXPOSURE, &exp_v);
        read_subdev_ctrl(cams[i].subdev, V4L2_CID_ANALOGUE_GAIN, &gain_v);
        read_subdev_ctrl(cams[i].subdev, V4L2_CID_VBLANK, &vblk_v);

        ym[i] = sum_m[i].y_mean / n;
        um[i] = sum_m[i].u_mean / n;
        vm[i] = sum_m[i].v_mean / n;
        printf("[%s %s %ux%u] FPS=%.2f | exp=%d gain=%d vblank=%d\n"
               "   Y_mean=%.2f (P5=%d P50=%d P95=%d) | ClipHi=%.2f%% ClipLo=%.2f%%\n"
               "   Noise_MAD=%.2f | Sharpness_Lap=%.2f | U=%.2f V=%.2f (WB_dev=%.2f)\n",
               cams[i].name, cams[i].dev, cams[i].w, cams[i].h,
               (double)n / (elapsed_s > 0.001 ? elapsed_s : 1.0),
               exp_v, gain_v, vblk_v,
               ym[i], sum_m[i].y_p5 / n, sum_m[i].y_p50 / n, sum_m[i].y_p95 / n,
               sum_m[i].clip_hi_pct / n, sum_m[i].clip_lo_pct / n,
               sum_m[i].noise_mad / n, sum_m[i].sharpness / n,
               um[i], vm[i], sum_m[i].wb_err / n);
    }
    int64_t ts_diff_us = (int64_t)cams[0].last_ts_us - (int64_t)cams[1].last_ts_us;
    printf("\n[Dual-Cam Consistency Delta]\n"
           "   |dY|=%.2f  |dU|=%.2f  |dV|=%.2f  |TS_skew|=%.2f ms\n",
           fabs(ym[0] - ym[1]), fabs(um[0] - um[1]), fabs(vm[0] - vm[1]),
           fabs((double)ts_diff_us) / 1000.0);

    cam_close(&cams[0]);
    cam_close(&cams[1]);
    return 0;
}
