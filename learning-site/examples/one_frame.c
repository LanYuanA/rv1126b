/* 示例程序仅接受本板已知的 MPLANE / NV12 / 单内存平面布局。
 * 在已确认空闲的输出节点取一帧，打印描述信息，退出即释放队列。
 */
#include <errno.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

struct mapping {
	void *ptr;
	size_t size;
};

static int call(int fd, unsigned long request, void *arg)
{
	int rc;
	do {
		rc = ioctl(fd, request, arg);
	} while (rc < 0 && errno == EINTR);
	return rc;
}

static struct v4l2_buffer descriptor(unsigned int index, struct v4l2_plane *plane)
{
	return (struct v4l2_buffer) {
		.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE,
		.memory = V4L2_MEMORY_MMAP, .index = index,
		.length = 1, .m.planes = plane,
	};
}

int main(int argc, char **argv)
{
	enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
	struct v4l2_format fmt = { .type = type };
	struct v4l2_requestbuffers req = { .type = type,
		.memory = V4L2_MEMORY_MMAP, .count = 3 };
	struct v4l2_plane plane = {0};
	struct v4l2_buffer frame = descriptor(0, &plane);
	struct mapping *maps = NULL;
	unsigned int mapped = 0;
	int fd, streaming = 0, result = 1;

	if (argc != 2) {
		fprintf(stderr, "用法: %s /dev/videoN\n", argv[0]);
		return 2;
	}
	fd = open(argv[1], O_RDWR | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0) {
		perror("open");
		return 1;
	}
	if (call(fd, VIDIOC_G_FMT, &fmt) < 0) {
		perror("G_FMT");
		goto finish;
	}
	if (fmt.fmt.pix_mp.pixelformat != V4L2_PIX_FMT_NV12 ||
	    fmt.fmt.pix_mp.num_planes != 1) {
		fprintf(stderr, "本例需要 NV12 和一个内存平面\n");
		goto finish;
	}
	if (call(fd, VIDIOC_REQBUFS, &req) < 0) {
		perror("REQBUFS");
		goto finish;
	}
	if (!req.count) {
		fprintf(stderr, "驱动未分配缓冲\n");
		goto finish;
	}
	maps = calloc(req.count, sizeof(*maps));
	if (!maps) {
		perror("calloc");
		goto finish;
	}
	for (unsigned int i = 0; i < req.count; i++) {
		struct v4l2_plane p = {0};
		struct v4l2_buffer b = descriptor(i, &p);

		if (call(fd, VIDIOC_QUERYBUF, &b) < 0) {
			perror("QUERYBUF");
			goto finish;
		}
		maps[i].size = p.length;
		maps[i].ptr = mmap(NULL, p.length, PROT_READ | PROT_WRITE,
				   MAP_SHARED, fd, p.m.mem_offset);
		if (maps[i].ptr == MAP_FAILED) {
			perror("mmap");
			goto finish;
		}
		mapped++;
		if (call(fd, VIDIOC_QBUF, &b) < 0) {
			perror("QBUF");
			goto finish;
		}
	}
	if (call(fd, VIDIOC_STREAMON, &type) < 0) {
		perror("STREAMON");
		goto finish;
	}
	streaming = 1;
	struct pollfd pfd = { .fd = fd, .events = POLLIN };
	int ready = poll(&pfd, 1, 3000);
	if (ready <= 0) {
		if (ready < 0)
			perror("poll");
		else
			fprintf(stderr, "3 秒内没有就绪事件\n");
		goto finish;
	}
	if (call(fd, VIDIOC_DQBUF, &frame) < 0) {
		perror("DQBUF");
		goto finish;
	}
	if (frame.index >= mapped || (frame.flags & V4L2_BUF_FLAG_ERROR) ||
	    plane.bytesused > maps[frame.index].size || plane.data_offset >= plane.bytesused) {
		fprintf(stderr, "错误帧或有效范围越界\n");
		goto finish;
	}
	const unsigned char *pixels = maps[frame.index].ptr;
	printf("%ux%u index=%u sequence=%u payload=%u first_Y=%u\n",
	       fmt.fmt.pix_mp.width, fmt.fmt.pix_mp.height, frame.index,
	       frame.sequence, plane.bytesused - plane.data_offset, pixels[plane.data_offset]);
	result = 0;

finish:
	/* 单帧模式结束即停流，未出队的缓冲由 STREAMOFF 归还。 */
	if (streaming && call(fd, VIDIOC_STREAMOFF, &type) < 0) {
		perror("STREAMOFF");
		result = 1;
	}
	for (unsigned int i = 0; i < mapped; i++)
		munmap(maps[i].ptr, maps[i].size);
	free(maps);
	close(fd);
	return result;
}
