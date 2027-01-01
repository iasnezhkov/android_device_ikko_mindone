/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "MnlTransport.h"

#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <vector>

#ifdef __linux__
#include <sys/eventfd.h>
#endif

namespace mindone::gnss::mnl {

namespace {

bool setNonBlockAndCloexec(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        return false;
    }
    int fdFlags = fcntl(fd, F_GETFD, 0);
    if (fdFlags < 0 || fcntl(fd, F_SETFD, fdFlags | FD_CLOEXEC) < 0) {
        return false;
    }
    return true;
}

void tuneSocketBuffers(int fd) {
    constexpr int kPreferredBuf = 262144;
    constexpr int kFallbackBuf = 73728;
    int sz = kPreferredBuf;
    if (setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &sz, sizeof(sz)) != 0) {
        sz = kFallbackBuf;
        static_cast<void>(setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &sz, sizeof(sz)));
    }
    sz = kPreferredBuf;
    if (setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &sz, sizeof(sz)) != 0) {
        sz = kFallbackBuf;
        static_cast<void>(setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &sz, sizeof(sz)));
    }
#ifdef SO_NOSIGPIPE
    int one = 1;
    static_cast<void>(setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one)));
#endif
}

bool buildSockaddr(const std::string& endpoint, bool useAbstract, struct sockaddr_un& addr,
                   socklen_t& addrLen) {
    std::memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (endpoint.empty()) {
        return false;
    }
    if (useAbstract) {
        constexpr size_t kMaxAbstractName = sizeof(addr.sun_path) - 2;
        if (endpoint.size() > kMaxAbstractName) {
            return false;
        }
        addr.sun_path[0] = '\0';
        std::memcpy(&addr.sun_path[1], endpoint.data(), endpoint.size());
        addr.sun_path[sizeof(addr.sun_path) - 1] = '\0';
        addrLen = static_cast<socklen_t>(sizeof(addr));
        return true;
    }
    if (endpoint.size() >= sizeof(addr.sun_path)) {
        return false;
    }
    std::memcpy(addr.sun_path, endpoint.data(), endpoint.size());
    addr.sun_path[endpoint.size()] = '\0';
    addrLen = static_cast<socklen_t>(offsetof(struct sockaddr_un, sun_path) + endpoint.size() + 1);
    return true;
}

void closeFd(int& fd) {
    if (fd >= 0) {
        ::close(fd);
        fd = -1;
    }
}

}

UnixDgramMnlTransport::UnixDgramMnlTransport(TransportConfig config)
    : config_(std::move(config)) {}

UnixDgramMnlTransport::~UnixDgramMnlTransport() { stop(); }

bool UnixDgramMnlTransport::openRxSocket(int& outFd) {
    struct sockaddr_un addr {};
    socklen_t addrLen = 0;
    if (!buildSockaddr(config_.rxEndpoint, config_.useAbstractNamespace, addr, addrLen)) {
        return false;
    }
    int fd = ::socket(AF_UNIX, SOCK_DGRAM, 0);
    if (fd < 0) {
        return false;
    }
    if (!setNonBlockAndCloexec(fd)) {
        ::close(fd);
        return false;
    }
#ifdef __linux__
    {
        int one = 1;
        if (::setsockopt(fd, SOL_SOCKET, SO_PASSCRED, &one, sizeof(one)) < 0) {
            ::close(fd);
            return false;
        }
    }
#endif
    tuneSocketBuffers(fd);
    if (!config_.useAbstractNamespace) {
        static_cast<void>(::unlink(config_.rxEndpoint.c_str()));
    }
    if (::bind(fd, reinterpret_cast<struct sockaddr*>(&addr), addrLen) < 0) {
        ::close(fd);
        return false;
    }
    outFd = fd;
    return true;
}

bool UnixDgramMnlTransport::openTxSocket(int& outFd) {
    int fd = ::socket(AF_UNIX, SOCK_DGRAM, 0);
    if (fd < 0) {
        return false;
    }
    if (!setNonBlockAndCloexec(fd)) {
        ::close(fd);
        return false;
    }
#ifdef __linux__
    {
        int one = 1;
        if (::setsockopt(fd, SOL_SOCKET, SO_PASSCRED, &one, sizeof(one)) < 0) {
            ::close(fd);
            return false;
        }
    }
#endif
    tuneSocketBuffers(fd);
    outFd = fd;
    return true;
}

bool UnixDgramMnlTransport::openWakeChannel() {
#ifdef __linux__
    int fd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    wakeReadFd_ = fd;
    wakeWriteFd_ = fd;
    return true;
#else
    int fds[2] = {-1, -1};
    if (::pipe(fds) < 0) {
        return false;
    }
    if (!setNonBlockAndCloexec(fds[0]) || !setNonBlockAndCloexec(fds[1])) {
        ::close(fds[0]);
        ::close(fds[1]);
        return false;
    }
    wakeReadFd_ = fds[0];
    wakeWriteFd_ = fds[1];
    return true;
#endif
}

void UnixDgramMnlTransport::closeWakeChannel() {
#ifdef __linux__
    closeFd(wakeReadFd_);
    wakeWriteFd_ = -1;
#else
    closeFd(wakeReadFd_);
    closeFd(wakeWriteFd_);
#endif
}

void UnixDgramMnlTransport::signalWake() {
    if (wakeWriteFd_ < 0) {
        return;
    }
    uint64_t one = 1;
    ssize_t rc = 0;
    do {
        rc = ::write(wakeWriteFd_, &one, sizeof(one));
    } while (rc < 0 && errno == EINTR);
}

void UnixDgramMnlTransport::drainWake() {
    if (wakeReadFd_ < 0) {
        return;
    }
    uint64_t sink = 0;
    for (;;) {
        ssize_t rc = ::read(wakeReadFd_, &sink, sizeof(sink));
        if (rc < 0 && errno == EINTR) {
            continue;
        }
        if (rc <= 0) {
            break;
        }
    }
}

bool UnixDgramMnlTransport::start(PacketCallback onPacket) {
    std::lock_guard lock(lifecycleMutex_);
    if (running_.load(std::memory_order_acquire)) {
        return false;
    }
    if (!onPacket || config_.maxRxDatagramSize == 0 ||
        config_.maxRxDatagramSize > kMaxRxDatagramSize) {
        return false;
    }
    int rx = -1;
    int tx = -1;
    if (!openRxSocket(rx)) {
        return false;
    }
    if (!openTxSocket(tx)) {
        ::close(rx);
        if (!config_.useAbstractNamespace) {
            static_cast<void>(::unlink(config_.rxEndpoint.c_str()));
        }
        return false;
    }
    if (!openWakeChannel()) {
        ::close(rx);
        ::close(tx);
        if (!config_.useAbstractNamespace) {
            static_cast<void>(::unlink(config_.rxEndpoint.c_str()));
        }
        return false;
    }
    rxFd_ = rx;
    {
        std::lock_guard txLock(txMutex_);
        txFd_ = tx;
    }
    onPacket_ = std::move(onPacket);
    stopRequested_.store(false, std::memory_order_release);
    running_.store(true, std::memory_order_release);
    worker_ = std::thread(&UnixDgramMnlTransport::rxLoop, this);
    return true;
}

void UnixDgramMnlTransport::stop() {
    std::unique_lock lock(lifecycleMutex_);
    if (!running_.load(std::memory_order_acquire) && !worker_.joinable()) {
        return;
    }
    stopRequested_.store(true, std::memory_order_release);
    signalWake();
    std::thread worker = std::move(worker_);
    lock.unlock();
    if (worker.joinable()) {
        worker.join();
    }
    lock.lock();
    running_.store(false, std::memory_order_release);
    closeFd(rxFd_);
    {
        std::lock_guard txLock(txMutex_);
        closeFd(txFd_);
    }
    closeWakeChannel();
    if (!config_.useAbstractNamespace && !config_.rxEndpoint.empty()) {
        static_cast<void>(::unlink(config_.rxEndpoint.c_str()));
    }
    onPacket_ = nullptr;
}

bool UnixDgramMnlTransport::isRunning() const {
    return running_.load(std::memory_order_acquire);
}

bool UnixDgramMnlTransport::send(std::span<const uint8_t> datagram) {
    if (datagram.empty() || datagram.size() > kMaxTxDatagramSize) {
        return false;
    }
    struct sockaddr_un addr {};
    socklen_t addrLen = 0;
    if (!buildSockaddr(config_.txEndpoint, config_.useAbstractNamespace, addr, addrLen)) {
        return false;
    }
    std::lock_guard lock(txMutex_);
    if (txFd_ < 0) {
        if (!running_.load(std::memory_order_acquire) || !openTxSocket(txFd_)) {
            return false;
        }
    }
    int flags = 0;
#ifdef MSG_NOSIGNAL
    flags |= MSG_NOSIGNAL;
#endif
    int maxAttempts = config_.sendMaxRetries > 0 ? config_.sendMaxRetries : 1;
    for (int attempt = 0; attempt < maxAttempts; ++attempt) {
        ssize_t rc = -1;
        do {
            rc = ::sendto(txFd_, datagram.data(), datagram.size(), flags,
                          reinterpret_cast<const struct sockaddr*>(&addr), addrLen);
        } while (rc < 0 && errno == EINTR);
        if (rc == static_cast<ssize_t>(datagram.size())) {
            sentPackets_.fetch_add(1, std::memory_order_relaxed);
            return true;
        }
        int err = errno;
        if (err == EBADF || err == ENOTSOCK || err == EPIPE) {
            closeFd(txFd_);
            if (!openTxSocket(txFd_)) {
                return false;
            }
        } else if (err != EAGAIN && err != EWOULDBLOCK && err != ENOBUFS &&
                   err != ECONNREFUSED && err != ENOENT) {
            return false;
        }
        if (attempt + 1 < maxAttempts && !stopRequested_.load(std::memory_order_acquire) &&
            config_.sendRetryDelayUs > 0) {
            std::this_thread::sleep_for(std::chrono::microseconds(config_.sendRetryDelayUs));
        }
    }
    return false;
}

void UnixDgramMnlTransport::rxLoop() {
    std::vector<uint8_t> buffer(config_.maxRxDatagramSize);
    int consecutiveRecvErrors = 0;
    while (!stopRequested_.load(std::memory_order_acquire)) {
        struct pollfd fds[2];
        fds[0].fd = rxFd_;
        fds[0].events = POLLIN;
        fds[0].revents = 0;
        fds[1].fd = wakeReadFd_;
        fds[1].events = POLLIN;
        fds[1].revents = 0;

        int pollTimeoutMs = (rxFd_ < 0) ? (config_.rxReopenDelayMs > 0 ? config_.rxReopenDelayMs : 500) : -1;
        int ready = ::poll(fds, 2, pollTimeoutMs);
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if ((fds[1].revents & POLLIN) != 0) {
            drainWake();
            if (stopRequested_.load(std::memory_order_acquire)) {
                break;
            }
        }
        if (rxFd_ < 0) {
            if (ready == 0 && !stopRequested_.load(std::memory_order_acquire)) {
                int reopened = -1;
                if (openRxSocket(reopened)) {
                    rxFd_ = reopened;
                    consecutiveRecvErrors = 0;
                }
            }
            continue;
        }
        if ((fds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
            closeFd(rxFd_);
            consecutiveRecvErrors = 0;
            if (stopRequested_.load(std::memory_order_acquire)) {
                break;
            }
            int reopened = -1;
            if (openRxSocket(reopened)) {
                rxFd_ = reopened;
            }
            continue;
        }
        if ((fds[0].revents & POLLIN) == 0) {
            continue;
        }
        while (!stopRequested_.load(std::memory_order_acquire)) {
            struct iovec iov {};
            iov.iov_base = buffer.data();
            iov.iov_len = buffer.size();
            struct msghdr msg {};
            msg.msg_iov = &iov;
            msg.msg_iovlen = 1;
#ifdef __linux__
            alignas(struct cmsghdr) char cbuf[CMSG_SPACE(sizeof(struct ucred))];
            std::memset(cbuf, 0, sizeof(cbuf));
            msg.msg_control = cbuf;
            msg.msg_controllen = sizeof(cbuf);
#endif
            int recvFlags = 0;
#ifdef __linux__
            recvFlags = MSG_TRUNC;
#endif
            ssize_t received = -1;
            do {
                received = ::recvmsg(rxFd_, &msg, recvFlags);
            } while (received < 0 && errno == EINTR);
            if (received < 0) {
                int err = errno;
                if (err == EAGAIN || err == EWOULDBLOCK) {
                    consecutiveRecvErrors = 0;
                    break;
                }
                ++consecutiveRecvErrors;
                if (err == EBADF || err == ENOTSOCK || consecutiveRecvErrors >= 3) {
                    closeFd(rxFd_);
                    consecutiveRecvErrors = 0;
                }
                break;
            }
            consecutiveRecvErrors = 0;
#ifdef __linux__
            bool peerAllowed = false;
            for (struct cmsghdr* cmsg = CMSG_FIRSTHDR(&msg); cmsg != nullptr;
                 cmsg = CMSG_NXTHDR(&msg, cmsg)) {
                if (cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SCM_CREDENTIALS &&
                    cmsg->cmsg_len >= CMSG_LEN(sizeof(struct ucred))) {
                    struct ucred cred {};
                    std::memcpy(&cred, CMSG_DATA(cmsg), sizeof(cred));
#ifdef __ANDROID__
                    constexpr uid_t kAidGps = 1021;
                    peerAllowed = (cred.uid == kAidGps || cred.uid == 0);
#else
                    peerAllowed = (cred.uid == ::geteuid() || cred.uid == 0);
#endif
                    break;
                }
            }
            if (!peerAllowed) {
                continue;
            }
#endif
            bool truncated = (msg.msg_flags & MSG_TRUNC) != 0 ||
                             static_cast<size_t>(received) > buffer.size();
            if (truncated || received == 0) {
                if (truncated) {
                    droppedOversized_.fetch_add(1, std::memory_order_relaxed);
                }
                continue;
            }
            receivedPackets_.fetch_add(1, std::memory_order_relaxed);
            if (onPacket_) {
                onPacket_(std::span<const uint8_t>(buffer.data(), static_cast<size_t>(received)));
            }
        }
    }
}

}
