/*
 * rkvpss_multistream.c - RV1126B Single-Sensor Hardware Multi-Stream Capture
 *
 * Simultaneously opens 3 hardware-scaled outputs of rkvpss0 (/dev/media5):
 *   - scale0 (/dev/video40): 3840x2160 NV12 (4K main record stream)
 *   - scale1 (/dev/video41): 1280x720  NV12 (720p preview / RTSP sub-stream)
 *   - scale2 (/dev/video42): 640x360   NV12 (low-res AI inference stream)
 * Measures concurrent FPS, inter-stream hardware timestamp delta, and CPU usage,
 * and saves a raw 720p NV12 sample for hardware MPP encoding validation.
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
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

#define NUM_STREAMS 3
#define NUM_BUFS 4
#define MAX_PLANES 2

struct stream_ctx {
    const char *label;
    const char *dev;
    uint32_t req_w, req_h;
    uint32_t w, h, stride, num_planes;
    int fd;
    void *ptrs[NUM_BUFS];
    size_t lens[NUM_BUFS];
    int count;
    uint64_t first_ts_us;
    uint64_t last_ts_us;
    uint32_t last_seq;
    int saved;
    const char *save_path;
};

static int xioctl(int fd, unsigned long req, void *arg)
{
    int r;
    do {
        r = ioctl(fd, req, arg);
    } while (r == -1 && errno == EINTR);
    return r;
}

static int stream_open(struct stream_ctx *s)
{
    s->fd = open(s->dev, O_RDWR | O_NONBLOCK);
    if (s->fd < 0) {
        fprintf(stderr, "[%s] open %s failed: %s\n", s->label, s->dev, strerror(errno));
        return -1;
    }

    struct v4l2_format fmt;
    memset(&fmt, 0, sizeof(fmt));
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    fmt.fmt.pix_mp.width = s->req_w;
    fmt.fmt.pix_mp.height = s->req_h;
    fmt.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_NV12;
    fmt.fmt.pix_mp.field = V4L2_FIELD_NONE;
    if (xioctl(s->fd, VIDIOC_S_FMT, &fmt) < 0) {
        fprintf(stderr, "[%s] S_FMT %ux%u failed: %s\n", s->label, s->req_w, s->req_h, strerror(errno));
        return -1;
    }
    s->w = fmt.fmt.pix_mp.width;
    s->h = fmt.fmt.pix_mp.height;
    s->stride = fmt.fmt.pix_mp.plane_fmt[0].bytesperline;
    s->num_planes = fmt.fmt.pix_mp.num_planes;

    struct v4l2_requestbuffers req;
    memset(&req, 0, sizeof(req));
    req.count = NUM_BUFS;
    req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    req.memory = V4L2_MEMORY_MMAP;
    if (xioctl(s->fd, VIDIOC_REQBUFS, &req) < 0) {
        fprintf(stderr, "[%s] REQBUFS failed: %s\n", s->label, strerror(errno));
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
        buf.length = s->num_planes;
        buf.m.planes = planes;
        if (xioctl(s->fd, VIDIOC_QUERYBUF, &buf) < 0) return -1;

        s->lens[i] = planes[0].length;
        s->ptrs[i] = mmap(NULL, planes[0].length, PROT_READ | PROT_WRITE,
                          MAP_SHARED, s->fd, planes[0].m.mem_offset);
        if (s->ptrs[i] == MAP_FAILED) return -1;
        if (xioctl(s->fd, VIDIOC_QBUF, &buf) < 0) return -1;
    }

    enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    if (xioctl(s->fd, VIDIOC_STREAMON, &type) < 0) {
        fprintf(stderr, "[%s] STREAMON failed: %s\n", s->label, strerror(errno));
        return -1;
    }
    printf("Opened %-8s (%s): negotiated %ux%u NV12 stride=%u planes=%u buf_len=%zu\n",
           s->label, s->dev, s->w, s->h, s->stride, s->num_planes, s->lens[0]);
    return 0;
}

static void stream_close(struct stream_ctx *s)
{
    if (s->fd >= 0) {
        enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        xioctl(s->fd, VIDIOC_STREAMOFF, &type);
        for (int i = 0; i < NUM_BUFS; i++) {
            if (s->ptrs[i] && s->ptrs[i] != MAP_FAILED)
                munmap(s->ptrs[i], s->lens[i]);
        }
        close(s->fd);
        s->fd = -1;
    }
}

int main(int argc, char **argv)
{
    int target_frames = 60;
    if (argc >= 2) target_frames = atoi(argv[1]);

    struct stream_ctx st[NUM_STREAMS] = {
        { .label = "scale0", .dev = "/dev/video40", .req_w = 3840, .req_h = 2160, .fd = -1, .save_path = NULL },
        { .label = "scale1", .dev = "/dev/video41", .req_w = 1280, .req_h = 720,  .fd = -1, .save_path = "/tmp/rv1126b-lab4/scale1_720p.nv12" },
        { .label = "scale2", .dev = "/dev/video42", .req_w = 640,  .req_h = 360,  .fd = -1, .save_path = NULL },
    };

    for (int i = 0; i < NUM_STREAMS; i++) {
        if (stream_open(&st[i]) < 0) {
            for (int j = 0; j < NUM_STREAMS; j++) stream_close(&st[j]);
            return 1;
        }
    }

    struct timespec t0, t1;
    struct rusage ru0, ru1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    getrusage(RUSAGE_SELF, &ru0);

    while (st[0].count < target_frames || st[1].count < target_frames || st[2].count < target_frames) {
        struct pollfd pfds[NUM_STREAMS];
        for (int i = 0; i < NUM_STREAMS; i++) {
            pfds[i].fd = st[i].fd;
            pfds[i].events = POLLIN;
        }
        int r = poll(pfds, NUM_STREAMS, 5000);
        if (r <= 0) {
            fprintf(stderr, "poll timeout/error: %d (%s)\n", r, strerror(errno));
            break;
        }
        for (int i = 0; i < NUM_STREAMS; i++) {
            if (!(pfds[i].revents & POLLIN)) continue;
            struct v4l2_buffer buf;
            struct v4l2_plane planes[MAX_PLANES];
            memset(&buf, 0, sizeof(buf));
            memset(planes, 0, sizeof(planes));
            buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
            buf.memory = V4L2_MEMORY_MMAP;
            buf.length = st[i].num_planes;
            buf.m.planes = planes;
            if (xioctl(st[i].fd, VIDIOC_DQBUF, &buf) < 0) continue;

            uint64_t ts_us = (uint64_t)buf.timestamp.tv_sec * 1000000ULL + buf.timestamp.tv_usec;
            if (st[i].count == 0) st[i].first_ts_us = ts_us;
            st[i].last_ts_us = ts_us;
            st[i].last_seq = buf.sequence;
            st[i].count++;

            if (st[i].save_path && !st[i].saved && st[i].count >= 25) {
                FILE *fp = fopen(st[i].save_path, "wb");
                if (fp) {
                    fwrite(st[i].ptrs[buf.index], 1, planes[0].bytesused, fp);
                    fclose(fp);
                    printf("Saved %s (%u bytes, seq=%u)\n", st[i].save_path, planes[0].bytesused, buf.sequence);
                }
                st[i].saved = 1;
            }
            xioctl(st[i].fd, VIDIOC_QBUF, &buf);
        }
    }

    clock_gettime(CLOCK_MONOTONIC, &t1);
    getrusage(RUSAGE_SELF, &ru1);

    double wall_s = (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9;
    double cpu_ms = ((ru1.ru_utime.tv_sec - ru0.ru_utime.tv_sec) + (ru1.ru_stime.tv_sec - ru0.ru_stime.tv_sec)) * 1000.0 +
                    ((ru1.ru_utime.tv_usec - ru0.ru_utime.tv_usec) + (ru1.ru_stime.tv_usec - ru0.ru_stime.tv_usec)) / 1000.0;

    printf("\n=== RKVPSS 3-Stream Concurrent Result (wall=%.2fs, process CPU=%.2fms = %.2f%% of 1 core) ===\n",
           wall_s, cpu_ms, (cpu_ms / 10.0) / (wall_s > 0.001 ? wall_s : 1.0));
    for (int i = 0; i < NUM_STREAMS; i++) {
        double dur = (st[i].last_ts_us > st[i].first_ts_us) ? (st[i].last_ts_us - st[i].first_ts_us) / 1e6 : wall_s;
        double fps = (st[i].count > 1 && dur > 0.001) ? (st[i].count - 1) / dur : 0.0;
        printf("  %-6s (%s) %4ux%-4u : frames=%d last_seq=%u hw_fps=%.2f\n",
               st[i].label, st[i].dev, st[i].w, st[i].h, st[i].count, st[i].last_seq, fps);
    }
    printf("  Inter-stream last-frame skew: |scale0-scale1|=%.3f ms, |scale0-scale2|=%.3f ms\n",
           fabs((double)((int64_t)st[0].last_ts_us - (int64_t)st[1].last_ts_us)) / 1000.0,
           fabs((double)((int64_t)st[0].last_ts_us - (int64_t)st[2].last_ts_us)) / 1000.0);

    for (int i = 0; i < NUM_STREAMS; i++) stream_close(&st[i]);
    return 0;
}
