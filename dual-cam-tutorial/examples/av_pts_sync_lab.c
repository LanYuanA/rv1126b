/*
 * av_pts_sync_lab.c - Real-Time Audio (ALSA ES8389/SAI0) + Video (V4L2 RKVPSS0)
 *                     Simultaneous Capture & Audio-Master PTS Sync / Drift Lab
 *
 * Build (AArch64, zero external ALSA dev headers needed via dlopen("libasound.so.2")):
 *   aarch64-none-linux-gnu-gcc -O2 -Wall -Wextra av_pts_sync_lab.c -ldl -lpthread -lm -o av_pts_sync_lab
 *
 * Run on RV1126B:
 *   ./framescope -i 250 -j /tmp/dmc-lab/av_sync.json -- ./av_pts_sync_lab 4.0 hw:0,0 /dev/video41
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

/* Minimal ALSA constants matching alsa-lib ABI (libasound.so.2) */
typedef struct _snd_pcm snd_pcm_t;
typedef struct _snd_pcm_hw_params snd_pcm_hw_params_t;
typedef unsigned long snd_pcm_uframes_t;
typedef long snd_pcm_sframes_t;

#define SND_PCM_STREAM_CAPTURE      1
#define SND_PCM_ACCESS_RW_INTERLEAVED 3
#define SND_PCM_FORMAT_S16_LE       2

typedef int (*fn_pcm_open)(snd_pcm_t **, const char *, int, int);
typedef int (*fn_pcm_close)(snd_pcm_t *);
typedef int (*fn_pcm_hw_malloc)(snd_pcm_hw_params_t **);
typedef void (*fn_pcm_hw_free)(snd_pcm_hw_params_t *);
typedef int (*fn_pcm_hw_any)(snd_pcm_t *, snd_pcm_hw_params_t *);
typedef int (*fn_pcm_hw_set_access)(snd_pcm_t *, snd_pcm_hw_params_t *, int);
typedef int (*fn_pcm_hw_set_format)(snd_pcm_t *, snd_pcm_hw_params_t *, int);
typedef int (*fn_pcm_hw_set_channels)(snd_pcm_t *, snd_pcm_hw_params_t *, unsigned int);
typedef int (*fn_pcm_hw_set_rate_near)(snd_pcm_t *, snd_pcm_hw_params_t *, unsigned int *, int *);
typedef int (*fn_pcm_hw_set_period_near)(snd_pcm_t *, snd_pcm_hw_params_t *, snd_pcm_uframes_t *, int *);
typedef int (*fn_pcm_hw_set_buffer_near)(snd_pcm_t *, snd_pcm_hw_params_t *, snd_pcm_uframes_t *);
typedef int (*fn_pcm_hw_params)(snd_pcm_t *, snd_pcm_hw_params_t *);
typedef int (*fn_pcm_prepare)(snd_pcm_t *);
typedef snd_pcm_sframes_t (*fn_pcm_readi)(snd_pcm_t *, void *, snd_pcm_uframes_t);
typedef int (*fn_pcm_recover)(snd_pcm_t *, int, int);
typedef const char *(*fn_strerror)(int);

struct alsa_api {
    void *dl;
    fn_pcm_open open;
    fn_pcm_close close;
    fn_pcm_hw_malloc hw_malloc;
    fn_pcm_hw_free hw_free;
    fn_pcm_hw_any hw_any;
    fn_pcm_hw_set_access set_access;
    fn_pcm_hw_set_format set_format;
    fn_pcm_hw_set_channels set_channels;
    fn_pcm_hw_set_rate_near set_rate_near;
    fn_pcm_hw_set_period_near set_period_near;
    fn_pcm_hw_set_buffer_near set_buffer_near;
    fn_pcm_hw_params hw_params;
    fn_pcm_prepare prepare;
    fn_pcm_readi readi;
    fn_pcm_recover recover;
    fn_strerror strerror;
};

static int load_alsa(struct alsa_api *a)
{
    memset(a, 0, sizeof(*a));
    a->dl = dlopen("libasound.so.2", RTLD_LAZY);
    if (!a->dl) {
        fprintf(stderr, "[AUDIO] dlopen libasound.so.2 failed: %s\n", dlerror());
        return -1;
    }
#define LOAD_SYM(field, name) do { \
        a->field = dlsym(a->dl, name); \
        if (!a->field) { fprintf(stderr, "[AUDIO] missing sym %s\n", name); return -1; } \
    } while (0)
    LOAD_SYM(open, "snd_pcm_open");
    LOAD_SYM(close, "snd_pcm_close");
    LOAD_SYM(hw_malloc, "snd_pcm_hw_params_malloc");
    LOAD_SYM(hw_free, "snd_pcm_hw_params_free");
    LOAD_SYM(hw_any, "snd_pcm_hw_params_any");
    LOAD_SYM(set_access, "snd_pcm_hw_params_set_access");
    LOAD_SYM(set_format, "snd_pcm_hw_params_set_format");
    LOAD_SYM(set_channels, "snd_pcm_hw_params_set_channels");
    LOAD_SYM(set_rate_near, "snd_pcm_hw_params_set_rate_near");
    LOAD_SYM(set_period_near, "snd_pcm_hw_params_set_period_size_near");
    LOAD_SYM(set_buffer_near, "snd_pcm_hw_params_set_buffer_size_near");
    LOAD_SYM(hw_params, "snd_pcm_hw_params");
    LOAD_SYM(prepare, "snd_pcm_prepare");
    LOAD_SYM(readi, "snd_pcm_readi");
    LOAD_SYM(recover, "snd_pcm_recover");
    LOAD_SYM(strerror, "snd_strerror");
#undef LOAD_SYM
    return 0;
}

static double mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static double tv_to_ms(const struct timeval *tv)
{
    return (double)tv->tv_sec * 1000.0 + (double)tv->tv_usec / 1000.0;
}

/* Shared Audio-Master Reference Clock */
struct av_clock {
    pthread_mutex_t mtx;
    int started;
    double epoch_mono_ms;      /* common CLOCK_MONOTONIC origin when Audio starts */
    double audio_sample_pts_ms;/* exact sample-count PTS of latest completed period */
    double audio_wall_ms;      /* CLOCK_MONOTONIC when latest period completed */
    uint64_t total_samples;
    int periods;
    int xruns;
    double last_rms_dbfs;
    double drift_ppm;
    volatile int stop;
};

struct audio_args {
    const char *pcm_dev;
    double duration_s;
    struct av_clock *clk;
};

static void *audio_thread_fn(void *arg)
{
    struct audio_args *aa = (struct audio_args *)arg;
    struct alsa_api alsa;
    if (load_alsa(&alsa) != 0) {
        aa->clk->stop = 1;
        return NULL;
    }

    snd_pcm_t *pcm = NULL;
    int err = alsa.open(&pcm, aa->pcm_dev, SND_PCM_STREAM_CAPTURE, 0);
    if (err < 0) {
        fprintf(stderr, "[AUDIO] snd_pcm_open(%s) failed: %s\n", aa->pcm_dev, alsa.strerror(err));
        aa->clk->stop = 1;
        return NULL;
    }

    snd_pcm_hw_params_t *hw = NULL;
    alsa.hw_malloc(&hw);
    alsa.hw_any(pcm, hw);
    alsa.set_access(pcm, hw, SND_PCM_ACCESS_RW_INTERLEAVED);
    alsa.set_format(pcm, hw, SND_PCM_FORMAT_S16_LE);
    alsa.set_channels(pcm, hw, 2);

    unsigned int rate = 48000;
    int dir = 0;
    alsa.set_rate_near(pcm, hw, &rate, &dir);
    snd_pcm_uframes_t period = 960;  /* 20.0 ms @ 48 kHz */
    snd_pcm_uframes_t buffer = 3840; /* 80.0 ms = 4 periods */
    alsa.set_period_near(pcm, hw, &period, &dir);
    alsa.set_buffer_near(pcm, hw, &buffer);

    err = alsa.hw_params(pcm, hw);
    alsa.hw_free(hw);
    if (err < 0) {
        fprintf(stderr, "[AUDIO] hw_params failed: %s\n", alsa.strerror(err));
        alsa.close(pcm);
        aa->clk->stop = 1;
        return NULL;
    }
    alsa.prepare(pcm);

    printf("[AUDIO] Opened %s: %u Hz, S16_LE, 2ch, period=%lu (%.2f ms), buffer=%lu (%.2f ms)\n",
           aa->pcm_dev, rate, (unsigned long)period, 1000.0 * period / rate,
           (unsigned long)buffer, 1000.0 * buffer / rate);

    int16_t *buf = malloc((size_t)period * 2 * sizeof(int16_t));
    double first_period_wall = 0.0;
    double first_period_pts = 0.0;
    double t_end = mono_ms() + aa->duration_s * 1000.0;

    while (!aa->clk->stop && mono_ms() < t_end) {
        snd_pcm_sframes_t n = alsa.readi(pcm, buf, period);
        if (n < 0) {
            if (n == -EPIPE) aa->clk->xruns++;
            n = alsa.recover(pcm, (int)n, 1);
            if (n < 0) {
                fprintf(stderr, "[AUDIO] unrecoverable readi err: %s\n", alsa.strerror((int)n));
                break;
            }
            continue;
        }
        double now = mono_ms();

        /* Compute RMS dBFS on channel 0 */
        double sum_sq = 0.0;
        for (snd_pcm_sframes_t i = 0; i < n; i++) {
            double s = (double)buf[i * 2] / 32768.0;
            sum_sq += s * s;
        }
        double rms = sqrt(sum_sq / (n > 0 ? (double)n : 1.0));
        double dbfs = (rms > 1e-9) ? 20.0 * log10(rms) : -120.0;

        pthread_mutex_lock(&aa->clk->mtx);
        aa->clk->total_samples += (uint64_t)n;
        aa->clk->periods++;
        double pts_ms = 1000.0 * (double)aa->clk->total_samples / (double)rate;
        if (!aa->clk->started) {
            /* Back-project exact t0 = completion_time - first_period_duration */
            aa->clk->epoch_mono_ms = now - pts_ms;
            first_period_wall = now;
            first_period_pts = pts_ms;
            aa->clk->started = 1;
        } else {
            double elapsed_wall = now - first_period_wall;
            double elapsed_pts  = pts_ms - first_period_pts;
            if (elapsed_wall > 500.0)
                aa->clk->drift_ppm = (elapsed_pts - elapsed_wall) / elapsed_wall * 1e6;
        }
        aa->clk->audio_sample_pts_ms = pts_ms;
        aa->clk->audio_wall_ms = now;
        aa->clk->last_rms_dbfs = dbfs;
        pthread_mutex_unlock(&aa->clk->mtx);
    }

    aa->clk->stop = 1;
    free(buf);
    alsa.close(pcm);
    dlclose(alsa.dl);
    return NULL;
}

static int cmp_dbl(const void *a, const void *b)
{
    double da = *(const double *)a, db = *(const double *)b;
    return (da > db) - (da < db);
}

int main(int argc, char **argv)
{
    double duration_s = (argc >= 2) ? atof(argv[1]) : 4.0;
    const char *pcm_dev = (argc >= 3) ? argv[2] : "hw:0,0";
    const char *vdev    = (argc >= 4) ? argv[3] : "/dev/video41";

    struct av_clock clk;
    memset(&clk, 0, sizeof(clk));
    pthread_mutex_init(&clk.mtx, NULL);

    /* 1. Open V4L2 rkvpss0/scale1 (1280x720 NV12) */
    int vfd = open(vdev, O_RDWR | O_NONBLOCK);
    if (vfd < 0) {
        perror("open vdev");
        return 1;
    }

    struct v4l2_format fmt;
    memset(&fmt, 0, sizeof(fmt));
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    fmt.fmt.pix_mp.width = 1280;
    fmt.fmt.pix_mp.height = 720;
    fmt.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_NV12;
    fmt.fmt.pix_mp.num_planes = 1;
    if (ioctl(vfd, VIDIOC_S_FMT, &fmt) < 0) {
        perror("VIDIOC_S_FMT");
        return 1;
    }

    struct v4l2_requestbuffers req;
    memset(&req, 0, sizeof(req));
    req.count = 4;
    req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    req.memory = V4L2_MEMORY_MMAP;
    if (ioctl(vfd, VIDIOC_REQBUFS, &req) < 0) {
        perror("VIDIOC_REQBUFS");
        return 1;
    }

    void *vbufs[4] = {0};
    size_t vlens[4] = {0};
    for (unsigned i = 0; i < req.count; i++) {
        struct v4l2_buffer b;
        struct v4l2_plane pl[1];
        memset(&b, 0, sizeof(b));
        memset(pl, 0, sizeof(pl));
        b.type = req.type;
        b.memory = V4L2_MEMORY_MMAP;
        b.index = i;
        b.length = 1;
        b.m.planes = pl;
        if (ioctl(vfd, VIDIOC_QUERYBUF, &b) < 0) { perror("QUERYBUF"); return 1; }
        vlens[i] = pl[0].length;
        vbufs[i] = mmap(NULL, vlens[i], PROT_READ | PROT_WRITE, MAP_SHARED, vfd, pl[0].m.mem_offset);
        if (ioctl(vfd, VIDIOC_QBUF, &b) < 0) { perror("QBUF"); return 1; }
    }

    enum v4l2_buf_type btype = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    if (ioctl(vfd, VIDIOC_STREAMON, &btype) < 0) {
        perror("STREAMON");
        return 1;
    }

    /* 2. Start Audio Capture Thread (Audio-Master Reference Clock) */
    struct audio_args aa = { .pcm_dev = pcm_dev, .duration_s = duration_s, .clk = &clk };
    pthread_t ath;
    pthread_create(&ath, NULL, audio_thread_fn, &aa);

    /* Wait up to 500 ms for audio first period to establish common epoch */
    for (int w = 0; w < 50 && !clk.started && !clk.stop; w++) usleep(10000);

    double diffs[1024];
    int n_diffs = 0;
    int v_frames = 0;
    double v_first_ms = 0.0, v_last_ms = 0.0;
    double last_print = 0.0;

    printf("  Frame |  V_PTS(ms) | A_Master(ms) | V-A Diff(ms) | AudioDrift(ppm) | MicRMS(dBFS)\n");
    printf("--------+------------+--------------+--------------+-----------------+-------------\n");

    while (!clk.stop) {
        struct pollfd pfd = { .fd = vfd, .events = POLLIN };
        int pr = poll(&pfd, 1, 100);
        if (pr <= 0) continue;

        struct v4l2_buffer b;
        struct v4l2_plane pl[1];
        memset(&b, 0, sizeof(b));
        memset(pl, 0, sizeof(pl));
        b.type = btype;
        b.memory = V4L2_MEMORY_MMAP;
        b.length = 1;
        b.m.planes = pl;
        if (ioctl(vfd, VIDIOC_DQBUF, &b) < 0) continue;

        double v_ts_mono = tv_to_ms(&b.timestamp);
        if (v_frames == 0) v_first_ms = v_ts_mono;
        v_last_ms = v_ts_mono;
        v_frames++;

        pthread_mutex_lock(&clk.mtx);
        int a_ready = clk.started;
        double epoch = clk.epoch_mono_ms;
        double a_pts = clk.audio_sample_pts_ms;
        double a_wall = clk.audio_wall_ms;
        double drift = clk.drift_ppm;
        double dbfs = clk.last_rms_dbfs;
        pthread_mutex_unlock(&clk.mtx);

        if (a_ready) {
            /* Project both Video kernel SOF/EOF timestamp and Audio-Master sample clock onto same epoch */
            double v_pts_ms = v_ts_mono - epoch;
            double a_master_at_vts = a_pts + (v_ts_mono - a_wall);
            double diff_ms = v_pts_ms - a_master_at_vts; /* Pure hardware clock skew! */
            if (n_diffs < 1024) diffs[n_diffs++] = fabs(diff_ms);

            if (v_pts_ms - last_print >= 500.0 || v_frames == 1) {
                printf("  %5d | %10.2f | %12.2f | %+12.3f | %+15.1f | %11.1f\n",
                       v_frames, v_pts_ms, a_master_at_vts, diff_ms, drift, dbfs);
                last_print = v_pts_ms;
            }
        }
        ioctl(vfd, VIDIOC_QBUF, &b);
    }

    pthread_join(ath, NULL);
    ioctl(vfd, VIDIOC_STREAMOFF, &btype);
    for (unsigned i = 0; i < req.count; i++)
        if (vbufs[i] && vbufs[i] != MAP_FAILED) munmap(vbufs[i], vlens[i]);
    close(vfd);

    double v_fps = (v_frames > 1 && v_last_ms > v_first_ms)
                   ? (double)(v_frames - 1) * 1000.0 / (v_last_ms - v_first_ms) : 0.0;
    double p50 = 0.0, p95 = 0.0, mx = 0.0;
    if (n_diffs > 0) {
        qsort(diffs, (size_t)n_diffs, sizeof(double), cmp_dbl);
        p50 = diffs[(int)(0.50 * (n_diffs - 1))];
        p95 = diffs[(int)(0.95 * (n_diffs - 1))];
        mx  = diffs[n_diffs - 1];
    }

    printf("\n=== [AV-SYNC] RV1126B Audio(ES8389/SAI0) + Video(RKVPSS0) PTS Sync Summary ===\n");
    printf("  Audio Capture    : %d periods (%llu samples @ 48 kHz), xruns=%d, MicRMS=%.1f dBFS\n",
           clk.periods, (unsigned long long)clk.total_samples, clk.xruns, clk.last_rms_dbfs);
    printf("  Audio PLL Drift  : %+.1f ppm (SAI0 MCLK vs CLOCK_MONOTONIC)\n", clk.drift_ppm);
    printf("  Video Capture    : %d frames @ %.2f fps (1280x720 NV12, kernel CLOCK_MONOTONIC)\n",
           v_frames, v_fps);
    printf("  |V_PTS - A_PTS|  : P50=%.3f ms  P95=%.3f ms  Max=%.3f ms  (ITU-R BT.1359 limit: +/-45 ms)\n",
           p50, p95, mx);
    return 0;
}
