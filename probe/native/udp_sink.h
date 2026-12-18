#pragma once

// One UDP datagram per processed frame, single-line ASCII.
//
// The probe is the only thing that knows where the hand is, and until now the
// only way out was a human reading the transcript. A receiver -- Unity, a
// browser, `nc -ul` -- needs a wire, and the wire has to survive the fact that
// the sender runs on Android and the consumer usually does not.
//
// Text, not a packed struct, on purpose: at ~8 Hz and ~120 bytes the bandwidth
// is irrelevant, while a stray endianness or packing assumption in a binary
// layout costs an afternoon. The format is positional and fixed:
//
//   HVPP1 <seq> <t_ns> <flags> <ax> <ay> <az> <ox> <oy> <oz> <gap_mm> <palm_mm>
//         [<x0> <y0> <z0> ... <x20> <y20> <z20>]        (21 landmarks, optional)
//
//   flags   bit0 tracked, bit1 pressed, bit2 released, bit3 pinched
//   a*      aim direction, unit vector, rig frame
//   o*      aim origin (index knuckle), metres, rig frame
//   xN/yN/zN  hand landmark N (MediaPipe numbering), metres, left-camera
//           frame; unmeasured points are 0 0 0. Appended after palm_mm so an
//           older receiver that only reads the first 11 fields still works.
//
// Every field is invariant-culture: no thousands separators, '.' decimal.

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>

namespace hand_pointer {

class UdpSink {
public:
    UdpSink() = default;
    UdpSink(const UdpSink&) = delete;
    UdpSink& operator=(const UdpSink&) = delete;

    ~UdpSink() { close(); }

    /// `host` may be a dotted address or a broadcast address; there is no name
    /// resolution here because the device has no DNS worth waiting for.
    bool open(const std::string& host, int port, std::string* error) {
        close();
        fd_ = ::socket(AF_INET, SOCK_DGRAM, 0);
        if (fd_ < 0) {
            if (error) { *error = std::string("socket: ") + std::strerror(errno); }
            return false;
        }
        int broadcast = 1;
        ::setsockopt(fd_, SOL_SOCKET, SO_BROADCAST, &broadcast,
                     sizeof(broadcast));

        std::memset(&address_, 0, sizeof(address_));
        address_.sin_family = AF_INET;
        address_.sin_port = htons(static_cast<std::uint16_t>(port));
        if (::inet_pton(AF_INET, host.c_str(), &address_.sin_addr) != 1) {
            if (error) { *error = "not an IPv4 address: " + host; }
            close();
            return false;
        }
        return true;
    }

    bool enabled() const { return fd_ >= 0; }

    /// Best-effort: a dropped datagram must never stop the pipeline, so the
    /// return value is informational only and the caller ignores it.
    bool send(const char* data, std::size_t length) {
        if (fd_ < 0) { return false; }
        const ssize_t written = ::sendto(
            fd_, data, length, 0,
            reinterpret_cast<const struct sockaddr*>(&address_), sizeof(address_));
        return written == static_cast<ssize_t>(length);
    }

    void close() {
        if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
        }
    }

private:
    int fd_ = -1;
    struct sockaddr_in address_ {};
};

}  // namespace hand_pointer
