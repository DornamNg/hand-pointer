#include "v4l2_source.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include "cv10_metadata.h"

namespace hand_pointer {
namespace {

constexpr std::uint32_t kPixelFormat = V4L2_PIX_FMT_YUYV;
/// Four is enough, and was re-measured rather than assumed.
///
/// The stream can wedge (uvcvideo gives up resubmitting a bulk URB and then
/// returns the same frame forever), and the obvious guess was that a deeper
/// ring would ride out the jitter. It does not: on a freshly re-enumerated
/// device, 1000-frame runs passed 1/6 with four buffers and 0/6 with twelve.
/// The failure is in the driver's URB handling, not in the queue depth, so the
/// extra 5MB and the extra latency are not worth paying.
constexpr std::uint32_t kBufferCount = 4;
constexpr int kDiscardFrames = 3;

bool fail(std::string* error, const char* operation) {
    if (error != nullptr) {
        *error = std::string(operation) + ": " + std::strerror(errno);
    }
    return false;
}

bool fail_message(std::string* error, const std::string& message) {
    if (error != nullptr) {
        *error = message;
    }
    return false;
}

std::int64_t to_ns(const timeval& time) {
    return static_cast<std::int64_t>(time.tv_sec) * 1'000'000'000LL +
           static_cast<std::int64_t>(time.tv_usec) * 1'000LL;
}

}  // namespace

struct V4L2Source::Impl {
    struct Buffer {
        void* start = MAP_FAILED;
        std::size_t length = 0;
    };

    int fd = -1;
    std::array<Buffer, kBufferCount> buffers{};
    int discarded = 0;
};

V4L2Source::~V4L2Source() {
    close();
}

bool V4L2Source::open(const char* path, std::string* error) {
    close();
    impl_ = new Impl;

    impl_->fd = ::open(path, O_RDWR | O_NONBLOCK);
    if (impl_->fd < 0) {
        fail(error, "open video device");
        close();
        return false;
    }

    v4l2_capability capability{};
    if (ioctl(impl_->fd, VIDIOC_QUERYCAP, &capability) < 0) {
        fail(error, "VIDIOC_QUERYCAP");
        close();
        return false;
    }
    if ((capability.capabilities & V4L2_CAP_VIDEO_CAPTURE) == 0 ||
        (capability.capabilities & V4L2_CAP_STREAMING) == 0) {
        fail_message(error, "video device lacks capture+streaming support");
        close();
        return false;
    }

    v4l2_format format{};
    format.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    format.fmt.pix.width = kCameraWidth;
    format.fmt.pix.height = kCameraHeight + 1;
    format.fmt.pix.pixelformat = kPixelFormat;
    format.fmt.pix.field = V4L2_FIELD_NONE;
    if (ioctl(impl_->fd, VIDIOC_S_FMT, &format) < 0) {
        fail(error, "VIDIOC_S_FMT");
        close();
        return false;
    }
    if (format.fmt.pix.width != kCameraWidth ||
        format.fmt.pix.height != kCameraHeight + 1 ||
        format.fmt.pix.pixelformat != kPixelFormat ||
        format.fmt.pix.sizeimage != kRawStereoFrameBytes) {
        close();
        char message[160] = {};
        std::snprintf(message, sizeof(message),
                      "unexpected camera format %ux%u fourcc=0x%08x size=%u",
                      format.fmt.pix.width, format.fmt.pix.height,
                      format.fmt.pix.pixelformat, format.fmt.pix.sizeimage);
        return fail_message(error, message);
    }

    v4l2_requestbuffers request{};
    request.count = kBufferCount;
    request.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    request.memory = V4L2_MEMORY_MMAP;
    if (ioctl(impl_->fd, VIDIOC_REQBUFS, &request) < 0) {
        fail(error, "VIDIOC_REQBUFS");
        close();
        return false;
    }
    if (request.count < 2 || request.count > kBufferCount) {
        int count = request.count;
        close();
        return fail_message(error, "unexpected mmap buffer count " +
                                       std::to_string(count));
    }

    for (std::uint32_t index = 0; index < request.count; ++index) {
        v4l2_buffer buffer{};
        buffer.index = index;
        buffer.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buffer.memory = V4L2_MEMORY_MMAP;
        if (ioctl(impl_->fd, VIDIOC_QUERYBUF, &buffer) < 0) {
            fail(error, "VIDIOC_QUERYBUF");
            close();
            return false;
        }
        auto& mapped = impl_->buffers[index];
        mapped.length = buffer.length;
        mapped.start =
            mmap(nullptr, buffer.length, PROT_READ | PROT_WRITE, MAP_SHARED,
                 impl_->fd, buffer.m.offset);
        if (mapped.start == MAP_FAILED) {
            fail(error, "mmap");
            close();
            return false;
        }
        if (ioctl(impl_->fd, VIDIOC_QBUF, &buffer) < 0) {
            fail(error, "VIDIOC_QBUF");
            close();
            return false;
        }
    }

    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (ioctl(impl_->fd, VIDIOC_STREAMON, &type) < 0) {
        fail(error, "VIDIOC_STREAMON");
        close();
        return false;
    }
    return true;
}

bool V4L2Source::capture(std::chrono::milliseconds timeout,
                         CapturedFrame* frame,
                         bool* timed_out,
                         std::string* error) {
    if (timed_out != nullptr) {
        *timed_out = false;
    }
    if (error != nullptr) {
        error->clear();
    }
    if (impl_ == nullptr || impl_->fd < 0 || frame == nullptr) {
        return fail_message(error, "video source is not open");
    }

    for (;;) {
        pollfd descriptor{};
        descriptor.fd = impl_->fd;
        descriptor.events = POLLIN;
        const int ready =
            poll(&descriptor, 1, static_cast<int>(timeout.count()));
        if (ready == 0) {
            if (timed_out != nullptr) {
                *timed_out = true;
            }
            if (error != nullptr) {
                error->clear();
            }
            return false;
        }
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            return fail(error, "poll");
        }

        v4l2_buffer buffer{};
        buffer.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buffer.memory = V4L2_MEMORY_MMAP;
        if (ioctl(impl_->fd, VIDIOC_DQBUF, &buffer) < 0) {
            if (errno == EAGAIN) {
                // poll() said readable but dequeuing found nothing. Spinning
                // here burns a whole core on the phone, and the heat it makes
                // slows the frames that follow; a millisecond is far below the
                // 24 ms frame interval so it costs no throughput.
                usleep(1000);
                continue;
            }
            return fail(error, "VIDIOC_DQBUF");
        }

        const auto index = buffer.index;
        const bool requeue_ok =
            index < kBufferCount && impl_->buffers[index].start != MAP_FAILED;
        if (!requeue_ok || buffer.bytesused != kRawStereoFrameBytes) {
            if (requeue_ok &&
                ioctl(impl_->fd, VIDIOC_QBUF, &buffer) < 0) {
                return fail(error, "VIDIOC_QBUF after invalid frame");
            }
            continue;
        }

        const auto* bytes = static_cast<const std::uint8_t*>(
            impl_->buffers[index].start);
        const auto metadata =
            parse_cv10_metadata(bytes + kImagePlaneBytes * 2, kMetadataBytes);
        const bool is_valid = metadata.has_value() &&
                              impl_->discarded >= kDiscardFrames;

        if (is_valid) {
            std::memcpy(frame->payload.data(), bytes, frame->payload.size());
            frame->device_timestamp_ns = metadata->device_timestamp_ns;
            frame->uvc_timestamp_ns = to_ns(buffer.timestamp);
            frame->kernel_sequence = buffer.sequence;
            frame->frame_number = metadata->frame_number;
            frame->exposure_us = metadata->exposure_us;
            frame->a_frame_flag = metadata->a_frame_flag;
            frame->bright = is_bright_frame(*metadata);
        }

        if (ioctl(impl_->fd, VIDIOC_QBUF, &buffer) < 0) {
            return fail(error, "VIDIOC_QBUF");
        }

        if (!metadata.has_value()) {
            continue;
        }
        if (impl_->discarded < kDiscardFrames) {
            ++impl_->discarded;
            continue;
        }
        return true;
    }
}

void V4L2Source::close() {
    if (impl_ == nullptr) {
        return;
    }

    if (impl_->fd >= 0) {
        int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        ioctl(impl_->fd, VIDIOC_STREAMOFF, &type);
    }
    for (auto& buffer : impl_->buffers) {
        if (buffer.start != MAP_FAILED && buffer.length != 0) {
            munmap(buffer.start, buffer.length);
        }
        buffer = {};
    }
    if (impl_->fd >= 0) {
        ::close(impl_->fd);
    }
    delete impl_;
    impl_ = nullptr;
}

}  // namespace hand_pointer
