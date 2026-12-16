/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <span>
#include <string>
#include <thread>

#include "MnlCodec.h"

namespace mindone::gnss::mnl {

struct TransportConfig {
    std::string rxEndpoint = "mtk_mnl2hal";
    std::string txEndpoint = "mtk_hal2mnl";
    bool useAbstractNamespace = true;
    size_t maxRxDatagramSize = kMaxRxDatagramSize;
    int sendMaxRetries = 20;
    int sendRetryDelayUs = 50000;
    int rxReopenDelayMs = 500;
};

class IMnlTransport {
  public:
    using PacketCallback = std::function<void(std::span<const uint8_t>)>;
    virtual ~IMnlTransport() = default;
    virtual bool start(PacketCallback onPacket) = 0;
    virtual void stop() = 0;
    virtual bool send(std::span<const uint8_t> datagram) = 0;
    virtual bool isRunning() const = 0;
};

class UnixDgramMnlTransport final : public IMnlTransport {
  public:
    explicit UnixDgramMnlTransport(TransportConfig config = {});
    ~UnixDgramMnlTransport() override;

    UnixDgramMnlTransport(const UnixDgramMnlTransport&) = delete;
    UnixDgramMnlTransport& operator=(const UnixDgramMnlTransport&) = delete;

    bool start(PacketCallback onPacket) override;
    void stop() override;
    bool send(std::span<const uint8_t> datagram) override;
    bool isRunning() const override;

    uint64_t droppedOversizedCount() const {
        return droppedOversized_.load(std::memory_order_relaxed);
    }
    uint64_t receivedPacketCount() const {
        return receivedPackets_.load(std::memory_order_relaxed);
    }
    uint64_t sentPacketCount() const { return sentPackets_.load(std::memory_order_relaxed); }

  private:
    bool openRxSocket(int& outFd);
    bool openTxSocket(int& outFd);
    bool openWakeChannel();
    void closeWakeChannel();
    void signalWake();
    void drainWake();
    void rxLoop();

    TransportConfig config_;
    std::mutex lifecycleMutex_;
    std::mutex txMutex_;
    PacketCallback onPacket_;
    std::thread worker_;
    std::atomic<bool> running_{false};
    std::atomic<bool> stopRequested_{false};
    int rxFd_ = -1;
    int txFd_ = -1;
    int wakeReadFd_ = -1;
    int wakeWriteFd_ = -1;
    std::atomic<uint64_t> droppedOversized_{0};
    std::atomic<uint64_t> receivedPackets_{0};
    std::atomic<uint64_t> sentPackets_{0};
};

}
