/*
 * dual_v4l2_cap.c - RV1126B 双路 IMX415 (V4L2 MPLANE + MMAP + poll) 并发采帧验证程序
 *
 * 编译（WSL 宿主使用 SDK 交叉工具链）：
 *   CC=.../aarch64-none-linux-gnu-gcc
 *   $CC -O2 -Wall -Wextra -o dual_v4l2_cap dual_v4l2_cap.c
 *
 * 运行（RV1126B 板端）：
 *   ./dual_v4l2_cap /dev/video23 /dev/video31 20 10 /tmp/rv1126b-dual-cap
 *   参数依次为：<cam0节点> <cam1节点> <热身跳过帧数> <统计采样帧数> <输出目录>
 */

#include <errno.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define NUM_CAMERAS 2
#define BUF_COUNT   4
#define MAX_PLANES  VIDEO_MAX_PLANES

struct frame_buf {
	void  *start[MAX_PLANES];
	size_t length[MAX_PLANES];
};

struct cam_ctx {
	int              idx;
	const char      *dev_path;
	int              fd;
	uint32_t         width;
	uint32_t         height;
	uint32_t         pixfmt;
	uint32_t         num_planes;
	uint32_t         sizeimage;
	uint32_t         nbufs;
	struct frame_buf bufs[BUF_COUNT];
	int              streaming;

	/* 统计状态 */
	int              total_frames;
	int              saved;
	double           last_ts_ms;
	double           latest_ts_ms;
	double           sum_delta_ms;
	int              delta_cnt;
};

static int xioctl(int fd, unsigned long req, void *arg)
{
	int r;
	do {
		r = ioctl(fd, req, arg);
	} while (r == -1 && errno == EINTR);
	return r;
}

static double timeval_to_ms(const struct timeval *tv)
{
	return (double)tv->tv_sec * 1000.0 + (double)tv->tv_usec / 1000.0;
}

static void cam_cleanup(struct cam_ctx *cam)
{
	if (cam->streaming) {
		enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
		if (xioctl(cam->fd, VIDIOC_STREAMOFF, &type) < 0)
			perror("VIDIOC_STREAMOFF");
		cam->streaming = 0;
	}

	for (uint32_t i = 0; i < cam->nbufs; i++) {
		for (uint32_t p = 0; p < cam->num_planes; p++) {
			if (cam->bufs[i].start[p] && cam->bufs[i].start[p] != MAP_FAILED) {
				munmap(cam->bufs[i].start[p], cam->bufs[i].length[p]);
				cam->bufs[i].start[p] = NULL;
			}
		}
	}

	if (cam->fd >= 0) {
		close(cam->fd);
		cam->fd = -1;
	}
}

static int cam_init(struct cam_ctx *cam)
{
	struct v4l2_capability cap;
	struct v4l2_format fmt;
	struct v4l2_requestbuffers req;

	cam->fd = open(cam->dev_path, O_RDWR | O_NONBLOCK);
	if (cam->fd < 0) {
		fprintf(stderr, "[CAM%d] open(%s) failed: %s\n",
			cam->idx, cam->dev_path, strerror(errno));
		return -1;
	}

	/* 1. 查询节点能力：RKISP mainpath 必须走 MPLANE 接口 */
	memset(&cap, 0, sizeof(cap));
	if (xioctl(cam->fd, VIDIOC_QUERYCAP, &cap) < 0) {
		perror("VIDIOC_QUERYCAP");
		return -1;
	}
	uint32_t caps = (cap.capabilities & V4L2_CAP_DEVICE_CAPS)
			? cap.device_caps : cap.capabilities;
	if (!(caps & V4L2_CAP_VIDEO_CAPTURE_MPLANE) || !(caps & V4L2_CAP_STREAMING)) {
		fprintf(stderr, "[CAM%d] %s does not support MPLANE + STREAMING (caps=0x%x)\n",
			cam->idx, cam->dev_path, caps);
		return -1;
	}

	/* 2. 读取当前与 3A 协商好的格式（不强行覆盖，避免与 rkaiq_3A_server 冲突） */
	memset(&fmt, 0, sizeof(fmt));
	fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
	if (xioctl(cam->fd, VIDIOC_G_FMT, &fmt) < 0) {
		perror("VIDIOC_G_FMT");
		return -1;
	}

	cam->width      = fmt.fmt.pix_mp.width;
	cam->height     = fmt.fmt.pix_mp.height;
	cam->pixfmt     = fmt.fmt.pix_mp.pixelformat;
	cam->num_planes = fmt.fmt.pix_mp.num_planes;
	cam->sizeimage  = fmt.fmt.pix_mp.plane_fmt[0].sizeimage;

	printf("[CAM%d] %s driver=%s card=%s fmt=%ux%u fourcc=%c%c%c%c planes=%u stride=%u size=%u\n",
	       cam->idx, cam->dev_path, cap.driver, cap.card,
	       cam->width, cam->height,
	       cam->pixfmt & 0xff, (cam->pixfmt >> 8) & 0xff,
	       (cam->pixfmt >> 16) & 0xff, (cam->pixfmt >> 24) & 0xff,
	       cam->num_planes, fmt.fmt.pix_mp.plane_fmt[0].bytesperline, cam->sizeimage);

	/* 3. 向 VB2 申请 MMAP 环形缓冲池 */
	memset(&req, 0, sizeof(req));
	req.count  = BUF_COUNT;
	req.type   = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
	req.memory = V4L2_MEMORY_MMAP;
	if (xioctl(cam->fd, VIDIOC_REQBUFS, &req) < 0) {
		perror("VIDIOC_REQBUFS");
		return -1;
	}
	if (req.count < 2) {
		fprintf(stderr, "[CAM%d] insufficient VB2 buffers: %u\n", cam->idx, req.count);
		return -1;
	}
	cam->nbufs = req.count;

	/* 4. 逐个 QUERYBUF + mmap 零拷贝映射 + QBUF 入队 */
	for (uint32_t i = 0; i < cam->nbufs; i++) {
		struct v4l2_buffer buf;
		struct v4l2_plane planes[MAX_PLANES];

		memset(&buf, 0, sizeof(buf));
		memset(planes, 0, sizeof(planes));
		buf.type     = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
		buf.memory   = V4L2_MEMORY_MMAP;
		buf.index    = i;
		buf.length   = cam->num_planes;
		buf.m.planes = planes;

		if (xioctl(cam->fd, VIDIOC_QUERYBUF, &buf) < 0) {
			perror("VIDIOC_QUERYBUF");
			return -1;
		}
		for (uint32_t p = 0; p < cam->num_planes; p++) {
			cam->bufs[i].length[p] = buf.m.planes[p].length;
			cam->bufs[i].start[p]  = mmap(NULL, buf.m.planes[p].length,
						      PROT_READ | PROT_WRITE, MAP_SHARED,
						      cam->fd, buf.m.planes[p].m.mem_offset);
			if (cam->bufs[i].start[p] == MAP_FAILED) {
				perror("mmap");
				return -1;
			}
		}

		if (xioctl(cam->fd, VIDIOC_QBUF, &buf) < 0) {
			perror("VIDIOC_QBUF");
			return -1;
		}
	}
	return 0;
}

static int cam_start(struct cam_ctx *cam)
{
	enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
	if (xioctl(cam->fd, VIDIOC_STREAMON, &type) < 0) {
		fprintf(stderr, "[CAM%d] VIDIOC_STREAMON failed: %s\n",
			cam->idx, strerror(errno));
		return -1;
	}
	cam->streaming = 1;
	return 0;
}

static int save_frame(const char *out_dir, struct cam_ctx *cam,
		      uint32_t buf_idx, uint32_t bytesused)
{
	char path[256];
	snprintf(path, sizeof(path), "%s/dual_cam%d.nv12", out_dir, cam->idx);
	FILE *fp = fopen(path, "wb");
	if (!fp) {
		perror("fopen");
		return -1;
	}
	size_t written = fwrite(cam->bufs[buf_idx].start[0], 1, bytesused, fp);
	fclose(fp);
	printf("[CAM%d] saved %zu bytes -> %s\n", cam->idx, written, path);
	return (written == bytesused) ? 0 : -1;
}

int main(int argc, char **argv)
{
	const char *dev0    = (argc > 1) ? argv[1] : "/dev/video23";
	const char *dev1    = (argc > 2) ? argv[2] : "/dev/video31";
	int skip_frames     = (argc > 3) ? atoi(argv[3]) : 20;
	int sample_frames   = (argc > 4) ? atoi(argv[4]) : 10;
	const char *out_dir = (argc > 5) ? argv[5] : "/tmp/rv1126b-dual-cap";
	int target_total    = skip_frames + sample_frames;

	mkdir(out_dir, 0755);

	struct cam_ctx cams[NUM_CAMERAS];
	memset(cams, 0, sizeof(cams));
	cams[0].idx = 0; cams[0].dev_path = dev0; cams[0].fd = -1;
	cams[1].idx = 1; cams[1].dev_path = dev1; cams[1].fd = -1;

	for (int i = 0; i < NUM_CAMERAS; i++) {
		if (cam_init(&cams[i]) < 0)
			goto err_out;
	}

	/* 依次开启双路推流 */
	for (int i = 0; i < NUM_CAMERAS; i++) {
		if (cam_start(&cams[i]) < 0)
			goto err_out;
	}

	/* 单线程 poll() 同时监听双路帧完成中断 */
	struct pollfd pfds[NUM_CAMERAS];
	for (int i = 0; i < NUM_CAMERAS; i++) {
		pfds[i].fd     = cams[i].fd;
		pfds[i].events = POLLIN;
	}

	while (cams[0].total_frames < target_total || cams[1].total_frames < target_total) {
		int ready = poll(pfds, NUM_CAMERAS, 3000);
		if (ready < 0) {
			if (errno == EINTR)
				continue;
			perror("poll");
			goto err_out;
		}
		if (ready == 0) {
			fprintf(stderr, "poll timeout (3000 ms) waiting for dual frames!\n");
			goto err_out;
		}

		for (int i = 0; i < NUM_CAMERAS; i++) {
			if (!(pfds[i].revents & POLLIN))
				continue;

			struct v4l2_buffer buf;
			struct v4l2_plane planes[MAX_PLANES];
			memset(&buf, 0, sizeof(buf));
			memset(planes, 0, sizeof(planes));
			buf.type     = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
			buf.memory   = V4L2_MEMORY_MMAP;
			buf.length   = cams[i].num_planes;
			buf.m.planes = planes;

			if (xioctl(cams[i].fd, VIDIOC_DQBUF, &buf) < 0) {
				if (errno == EAGAIN)
					continue;
				perror("VIDIOC_DQBUF");
				goto err_out;
			}

			double ts_ms = timeval_to_ms(&buf.timestamp);
			cams[i].total_frames++;
			cams[i].latest_ts_ms = ts_ms;

			if (cams[i].total_frames > skip_frames && cams[i].total_frames <= target_total) {
				double delta = (cams[i].last_ts_ms > 0.0) ? (ts_ms - cams[i].last_ts_ms) : 0.0;
				if (delta > 0.0) {
					cams[i].sum_delta_ms += delta;
					cams[i].delta_cnt++;
				}
				double phase = (cams[0].latest_ts_ms > 0.0 && cams[1].latest_ts_ms > 0.0)
					       ? (cams[0].latest_ts_ms - cams[1].latest_ts_ms) : 0.0;
				printf("[CAM%d] idx=%u seq=%u bytes=%u ts=%.3f ms delta=%.3f ms (ts0-ts1=%.3f ms)\n",
				       i, buf.index, buf.sequence, buf.m.planes[0].bytesused,
				       ts_ms, delta, phase);

				if (!cams[i].saved) {
					save_frame(out_dir, &cams[i], buf.index, buf.m.planes[0].bytesused);
					cams[i].saved = 1;
				}
			}
			cams[i].last_ts_ms = ts_ms;

			/* 必须立刻 QBUF 归还给 VB2，否则队列耗尽导致掉帧 */
			if (xioctl(cams[i].fd, VIDIOC_QBUF, &buf) < 0) {
				perror("VIDIOC_QBUF requeue");
				goto err_out;
			}
		}
	}

	for (int i = 0; i < NUM_CAMERAS; i++) {
		double avg = cams[i].delta_cnt ? (cams[i].sum_delta_ms / cams[i].delta_cnt) : 0.0;
		double fps = avg > 0.0 ? (1000.0 / avg) : 0.0;
		printf("[SUMMARY CAM%d] frames=%d avg_delta=%.3f ms avg_fps=%.2f\n",
		       i, cams[i].total_frames, avg, fps);
	}

	for (int i = 0; i < NUM_CAMERAS; i++)
		cam_cleanup(&cams[i]);
	return 0;

err_out:
	for (int i = 0; i < NUM_CAMERAS; i++)
		cam_cleanup(&cams[i]);
	return 1;
}
