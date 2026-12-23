#pragma once

// Live preview stream for `hand-pointer-probe capture`.
//
// The camera is exclusive, so the old workflow could either preview (short
// bursts, live_view.py) or record (one long capture with no feedback) -- never
// both. Recording was therefore blind: the hand had to be placed by guess and
// a bad framing only showed up after pulling the file back.
//
// This stream closes that gap: while `capture` is writing the full-rate hvrds
// to disk it also sends a 2x-downscaled copy of every bright frame over a TCP
// socket (reached from the host through `adb forward`). Sending is
// non-blocking and best-effort; the capture loop never waits on the host.
//
// Wire format, all integers little-endian, one fixed-size record per frame:
//   "HVPV"  version(1)=1  flags(1)=0  width(2)=640  height(2)=240
//   exposure_us(2)  frame_number(4)
//   pixels: width*height bytes, row-major; each row = left eye 320 then
//           right eye 320, 2x2 box-averaged from the row-interleaved source
// If a frame cannot be delivered completely the client is disconnected and
// the host reconnects; resync never depends on scanning for magic bytes.

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <string>

namespace hand_pointer {

class PreviewStream {
public:
    static constexpr int kWidth = 640;
    static constexpr int kHeight = 240;
    static constexpr int kEyeWidth = 320;
    static constexpr std::uint16_t kVersion = 1;
    static constexpr std::size_t kHeaderBytes = 16;
    static constexpr std::size_t kPixels =
        static_cast<std::size_t>(kWidth) * kHeight;
    static constexpr std::size_t kFrameBytes = kHeaderBytes + kPixels;

    PreviewStream() = default;
    ~PreviewStream() { close(); }
    PreviewStream(const PreviewStream&) = delete;
    PreviewStream& operator=(const PreviewStream&) = delete;

    /// Binds a non-blocking listener on loopback. Returns false with a message
    /// on failure; the caller may choose to keep capturing without preview.
    bool listen(int port, std::string* error) {
        close();
        listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
        if (listen_fd_ < 0) {
            if (error) *error = std::string("socket: ") + std::strerror(errno);
            return false;
        }
        const int one = 1;
        ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = htons(static_cast<std::uint16_t>(port));
        if (::bind(listen_fd_, reinterpret_cast<sockaddr*>(&address),
                   sizeof(address)) != 0) {
            if (error) *error = std::string("bind: ") + std::strerror(errno);
            close();
            return false;
        }
        if (::listen(listen_fd_, 1) != 0) {
            if (error) *error = std::string("listen: ") + std::strerror(errno);
            close();
            return false;
        }
        const int flags = ::fcntl(listen_fd_, F_GETFL, 0);
        ::fcntl(listen_fd_, F_SETFL, flags | O_NONBLOCK);
        return true;
    }

    bool active() const { return listen_fd_ >= 0; }

    /// Bytes of frames that could not be sent yet (diagnostics only).
    std::uint64_t dropped() const { return dropped_; }

    /// Encodes and sends one frame. `payload` is the raw 615680-byte stereo
    /// payload (480 rows x 1280 bytes: 640 left + 640 right per row).
    /// Never blocks: if the client is slow or absent the frame is skipped.
    void publish(const std::uint8_t* payload, std::size_t payload_bytes,
                 std::uint16_t exposure_us, std::uint32_t frame_number) {
        if (listen_fd_ < 0 || payload == nullptr ||
            payload_bytes < kInputRowBytes * kInputRows) {
            return;
        }
        if (client_fd_ < 0 && !accept_client()) {
            ++dropped_;
            return;
        }
        // Finish whatever is left of the previous record first; overwriting
        // frame_ mid-record would corrupt the byte stream the host reads.
        if (sent_ > 0 && !pump()) {
            ++dropped_;
            return;
        }
        if (client_fd_ < 0) {
            ++dropped_;
            return;
        }
        encode(payload, exposure_us, frame_number);
        sent_ = 0;
        pump();
    }

    void close() {
        drop_client();
        if (listen_fd_ >= 0) {
            ::close(listen_fd_);
            listen_fd_ = -1;
        }
    }

private:
#ifdef MSG_NOSIGNAL
    static constexpr int kSendFlags = MSG_NOSIGNAL;
#else
    static constexpr int kSendFlags = 0;  // non-Android hosts: ignore SIGPIPE
#endif
    static constexpr int kInputWidth = 1280;  // 640 left + 640 right per row
    static constexpr int kInputRows = 480;
    static constexpr std::size_t kInputRowBytes =
        static_cast<std::size_t>(kInputWidth);

    static void put16(std::uint8_t* out, std::uint16_t value) {
        out[0] = static_cast<std::uint8_t>(value & 0xFF);
        out[1] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
    }
    static void put32(std::uint8_t* out, std::uint32_t value) {
        for (int i = 0; i < 4; ++i) {
            out[i] = static_cast<std::uint8_t>((value >> (i * 8)) & 0xFF);
        }
    }

    bool accept_client() {
        const int fd = ::accept(listen_fd_, nullptr, nullptr);
        if (fd < 0) return false;
        const int one = 1;
        ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        const int buffer = 1 << 20;
        ::setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &buffer, sizeof(buffer));
        const int flags = ::fcntl(fd, F_GETFL, 0);
        ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
        client_fd_ = fd;
        sent_ = 0;
        return true;
    }

    void drop_client() {
        if (client_fd_ >= 0) {
            ::close(client_fd_);
            client_fd_ = -1;
        }
        sent_ = 0;
    }

    /// Sends frame_ from sent_ onwards. Returns true when the whole record
    /// is out, false when the socket is full or was dropped.
    bool pump() {
        while (sent_ < kFrameBytes) {
            const ssize_t written = ::send(
                client_fd_, frame_ + sent_, kFrameBytes - sent_, kSendFlags);
            if (written > 0) {
                sent_ += static_cast<std::size_t>(written);
                continue;
            }
            if (written < 0 && errno == EINTR) continue;
            if (written < 0 &&
                (errno == EAGAIN || errno == EWOULDBLOCK)) {
                return false;
            }
            drop_client();
            return false;
        }
        sent_ = 0;
        return true;
    }

    void encode(const std::uint8_t* payload, std::uint16_t exposure_us,
                std::uint32_t frame_number) {
        frame_[0] = 'H';
        frame_[1] = 'V';
        frame_[2] = 'P';
        frame_[3] = 'V';
        frame_[4] = static_cast<std::uint8_t>(kVersion);
        frame_[5] = 0;
        put16(frame_ + 6, static_cast<std::uint16_t>(kWidth));
        put16(frame_ + 8, static_cast<std::uint16_t>(kHeight));
        put16(frame_ + 10, exposure_us);
        put32(frame_ + 12, frame_number);

        std::uint8_t* out = frame_ + kHeaderBytes;
        for (int y = 0; y < kHeight; ++y) {
            const std::uint8_t* row0 = payload + (2 * y) * kInputWidth;
            const std::uint8_t* row1 = row0 + kInputWidth;
            std::uint8_t* dst = out + y * kWidth;
            for (int x = 0; x < kEyeWidth; ++x) {
                const int lx = 2 * x;
                dst[x] = static_cast<std::uint8_t>(
                    (row0[lx] + row0[lx + 1] + row1[lx] + row1[lx + 1] + 2) >> 2);
                const int rx = 640 + lx;
                dst[kEyeWidth + x] = static_cast<std::uint8_t>(
                    (row0[rx] + row0[rx + 1] + row1[rx] + row1[rx + 1] + 2) >> 2);
            }
        }
    }

    int listen_fd_ = -1;
    int client_fd_ = -1;
    std::size_t sent_ = 0;
    std::uint64_t dropped_ = 0;
    std::uint8_t frame_[kFrameBytes] = {};
};

}  // namespace hand_pointer
