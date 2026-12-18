// A deliberately minimal V4L2 client: open, negotiate, stream, and report
// whether the kernel's own frame sequence keeps advancing.
//
// Why this exists: our capture path has a reader thread, a triple-buffer ring
// and a "latest frame" pump, so when the stream wedges there is always the
// question of whether the bug is ours. This program shares none of that code --
// it is one thread doing DQBUF/QBUF in a loop -- and judges liveness on
// `v4l2_buffer.sequence`, which the driver increments, not us. If this wedges
// too, the fault is below us.
#include <errno.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define BUFFER_COUNT 4
#define STALE_LIMIT 60      // consecutive buffers with an unchanged sequence
#define REQUEST_WIDTH 640
#define REQUEST_HEIGHT 481

struct slot {
    void* start;
    size_t length;
};

static int xioctl(int fd, unsigned long request, void* arg) {
    int r;
    do {
        r = ioctl(fd, request, arg);
    } while (r == -1 && errno == EINTR);
    return r;
}

static double now_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

int main(int argc, char** argv) {
    const char* path = argc > 1 ? argv[1] : "/dev/video2";
    const int want = argc > 2 ? atoi(argv[2]) : 900;
    // Milliseconds to hold a buffer before giving it back. This is the whole
    // point of the tool: our pipeline holds buffers while four DetectAsync
    // calls run (~100 ms), and the ring only has BUFFER_COUNT slots at 43 fps,
    // so the queue can run dry. Setting this to the real per-frame cost turns
    // "does holding a buffer wedge the stream?" into a controlled experiment.
    const int hold_ms = argc > 3 ? atoi(argv[3]) : 0;
    // Wait for readiness with poll() instead of hammering DQBUF. This is what
    // V4L2Source does, and it is the one structural difference left between
    // that path (which wedges) and this one (which does not).
    const int use_poll = argc > 4 ? atoi(argv[4]) : 0;

    int fd = open(path, O_RDWR | O_NONBLOCK);
    if (fd < 0) {
        printf("open %s: %s\n", path, strerror(errno));
        return 1;
    }

    struct v4l2_capability cap;
    memset(&cap, 0, sizeof(cap));
    if (xioctl(fd, VIDIOC_QUERYCAP, &cap) < 0) {
        printf("QUERYCAP: %s\n", strerror(errno));
        return 1;
    }
    printf("driver=%s card=%s\n", cap.driver, cap.card);

    struct v4l2_format fmt;
    memset(&fmt, 0, sizeof(fmt));
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    fmt.fmt.pix.width = REQUEST_WIDTH;
    fmt.fmt.pix.height = REQUEST_HEIGHT;
    fmt.fmt.pix.pixelformat = V4L2_PIX_FMT_YUYV;
    fmt.fmt.pix.field = V4L2_FIELD_NONE;
    if (xioctl(fd, VIDIOC_S_FMT, &fmt) < 0) {
        printf("S_FMT: %s\n", strerror(errno));
        return 1;
    }
    printf("negotiated %ux%u  bytes/line=%u  size=%u\n", fmt.fmt.pix.width,
           fmt.fmt.pix.height, fmt.fmt.pix.bytesperline, fmt.fmt.pix.sizeimage);

    struct v4l2_requestbuffers req;
    memset(&req, 0, sizeof(req));
    req.count = BUFFER_COUNT;
    req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    req.memory = V4L2_MEMORY_MMAP;
    if (xioctl(fd, VIDIOC_REQBUFS, &req) < 0) {
        printf("REQBUFS: %s\n", strerror(errno));
        return 1;
    }

    struct slot slots[BUFFER_COUNT];
    for (unsigned i = 0; i < req.count; ++i) {
        struct v4l2_buffer buf;
        memset(&buf, 0, sizeof(buf));
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = i;
        if (xioctl(fd, VIDIOC_QUERYBUF, &buf) < 0) {
            printf("QUERYBUF %u: %s\n", i, strerror(errno));
            return 1;
        }
        slots[i].length = buf.length;
        slots[i].start =
            mmap(NULL, buf.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, buf.m.offset);
        if (slots[i].start == MAP_FAILED) {
            printf("mmap %u: %s\n", i, strerror(errno));
            return 1;
        }
        if (xioctl(fd, VIDIOC_QBUF, &buf) < 0) {
            printf("QBUF %u: %s\n", i, strerror(errno));
            return 1;
        }
    }

    enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (xioctl(fd, VIDIOC_STREAMON, &type) < 0) {
        printf("STREAMON: %s\n", strerror(errno));
        return 1;
    }

    const double started = now_s();
    int got = 0;
    int stale = 0;
    unsigned last_seq = 0;
    unsigned long long last_hash = 0;
    int repeats = 0;
    unsigned long long bytes = 0;
    double last_print = started;

    while (got < want) {
        if (use_poll) {
            struct pollfd descriptor;
            descriptor.fd = fd;
            descriptor.events = POLLIN;
            descriptor.revents = 0;
            const int ready = poll(&descriptor, 1, 200);
            if (ready == 0) {
                printf("POLL TIMEOUT at frame %d (seq=%u)\n", got, last_seq);
                fflush(stdout);
                continue;
            }
            if (ready < 0) {
                if (errno == EINTR) {
                    continue;
                }
                printf("poll: %s\n", strerror(errno));
                return 1;
            }
        }
        struct v4l2_buffer buf;
        memset(&buf, 0, sizeof(buf));
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf.memory = V4L2_MEMORY_MMAP;
        if (xioctl(fd, VIDIOC_DQBUF, &buf) < 0) {
            if (errno == EAGAIN) {
                // Nothing ready yet: that is normal for a 45 fps device and a
                // busy poll, so it is not evidence of anything.
                continue;
            }
            printf("DQBUF: %s (after %d frames)\n", strerror(errno), got);
            return 1;
        }

        if (got > 0 && buf.sequence == last_seq) {
            ++stale;
            if (stale >= STALE_LIMIT) {
                const double t = now_s() - started;
                printf("WEDGED: sequence stuck at %u for %d buffers, %d frames in %.1fs\n",
                       buf.sequence, stale, got, t);
                return 2;
            }
        } else {
            stale = 0;
        }
        last_seq = buf.sequence;
        bytes += buf.bytesused;

        // Hash the payload. `sequence` is incremented by the driver, so it
        // keeps counting even when the module starts resending an old frame;
        // content is the only thing that reveals that. Adjacent frames always
        // differ on this rig (the dark/bright exposure cycle alone guarantees
        // it), so an unchanged hash means the same buffer came back.
        unsigned long long hash = 1469598103934665603ULL;
        const unsigned char* data = (const unsigned char*)slots[buf.index].start;
        const size_t limit = buf.bytesused < slots[buf.index].length
                                 ? buf.bytesused
                                 : slots[buf.index].length;
        for (size_t off = 0; off + 1 < limit; off += 4093) {
            hash = (hash ^ data[off]) * 1099511628211ULL;
        }
        if (hash == last_hash) {
            ++repeats;
            if (repeats >= 3) {
                const double t = now_s() - started;
                printf("REPEATED CONTENT: %d times, seq=%u, %d frames in %.1fs\n",
                       repeats, buf.sequence, got, t);
                return 3;
            }
        } else {
            repeats = 0;
        }
        last_hash = hash;

        ++got;

        if (hold_ms > 0) {
            struct timespec hold;
            hold.tv_sec = hold_ms / 1000;
            hold.tv_nsec = (long)(hold_ms % 1000) * 1000000L;
            nanosleep(&hold, NULL);
        }

        if (xioctl(fd, VIDIOC_QBUF, &buf) < 0) {
            printf("QBUF: %s (after %d frames)\n", strerror(errno), got);
            return 1;
        }

        const double t = now_s();
        if (t - last_print >= 5.0) {
            printf("  %d frames  %.1f fps  %.1f MB/s  seq=%u\n", got, got / (t - started),
                   bytes / (t - started) / 1e6, last_seq);
            fflush(stdout);
            last_print = t;
        }
    }

    const double elapsed = now_s() - started;
    printf("COMPLETE: %d frames in %.2fs  %.1f fps  %.1f MB/s  last seq=%u\n", got,
           elapsed, got / elapsed, bytes / elapsed / 1e6, last_seq);
    return 0;
}
