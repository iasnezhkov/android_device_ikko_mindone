// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: BSD-3-Clause

#include <base/bind.h>
#include <base/bind_helpers.h>
#include <base/bits.h>
#include <base/callback.h>
#include <base/callback_forward.h>
#include <base/callback_helpers.h>
#include <base/containers/flat_map.h>
#include <base/files/scoped_file.h>
#include <base/logging.h>
#include <base/memory/ptr_util.h>
#include <base/memory/ref_counted.h>
#include <base/memory/scoped_refptr.h>
#include <base/memory/weak_ptr.h>
#include <base/numerics/safe_conversions.h>
#include <base/numerics/safe_math.h>
#include <base/posix/eintr_wrapper.h>
#include <base/sequence_checker.h>
#include <base/sequenced_task_runner.h>
#include <base/single_thread_task_runner.h>
#include <base/strings/stringprintf.h>
#include <base/synchronization/waitable_event.h>
#include <base/thread_annotations.h>
#include <base/threading/sequenced_task_runner_handle.h>
#include <base/threading/thread.h>
#include <base/threading/thread_checker.h>
#include <base/time/time.h>
#include <android/hardware/graphics/common/1.0/types.h>
#include <v4l2_codec2/common/KeyFrameConfig.h>
#include <v4l2_codec2/common/VideoPixelFormat.h>
#include <v4l2_codec2/components/VideoFramePool.h>
#include <v4l2_codec2/v4l2/MdpReplay.h>

#include <atomic>
#include <cassert>
#include <chrono>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unistd.h>

namespace android {

std::unique_ptr<VideoFrame> VideoFrame::Create(std::shared_ptr<C2GraphicBlock> block) {
    if (!block) return nullptr;
    std::vector<int> fds;
    const C2Handle* const handle = block->handle();
    for (int i = 0; handle && i < handle->numFds; ++i) {
        fds.emplace_back(handle->data[i]);
    }
    return std::unique_ptr<VideoFrame>(new VideoFrame(std::move(block), std::move(fds)));
}

VideoFrame::VideoFrame(std::shared_ptr<C2GraphicBlock> block, std::vector<int> fds)
      : mGraphicBlock(std::move(block)), mFds(std::move(fds)) {}

VideoFrame::~VideoFrame() = default;

const std::vector<int>& VideoFrame::getFDs() const {
    return mFds;
}

}

namespace {

struct RefObj : public base::RefCountedThreadSafe<RefObj> {
    static std::atomic<int> destroyed;
    int seen = 0;
    void onDone(int v) { seen = v; }

private:
    friend class base::RefCountedThreadSafe<RefObj>;
    ~RefObj() { destroyed.fetch_add(1); }
};
std::atomic<int> RefObj::destroyed{0};

struct WeakHost {
    int calls = 0;
    int sum = 0;
    void add(int x, std::unique_ptr<int> y) {
        calls++;
        sum += x + (y ? *y : 0);
    }
    void setPtr(bool* ok, base::WaitableEvent* ev) {
        *ok = true;
        ev->Signal();
    }
    void onOpt(std::optional<int> v) {
        if (v) sum += *v;
    }
    std::unique_ptr<int> makeInt(int k) { return std::make_unique<int>(k); }
    base::WeakPtrFactory<WeakHost> factory{this};
};

void testCompatLayer() {
    assert(base::bits::Align(3, 2) == 4);
    assert(base::bits::Align(size_t{16}, 16) == 16);
    int arr[5] = {};
    assert(base::size(arr) == 5);
    assert(base::checked_cast<int>(42u) == 42);

    base::CheckedNumeric<int> cn = 1000;
    cn *= 2000;
    assert(cn.IsValid() && cn.ValueOrDie() == 2000000);
    cn *= 2000;
    assert(!cn.IsValid());

    assert(base::StringPrintf("#%u %s", 7u, "ok") == "#7 ok");
    assert(base::TimeDelta::FromMicroseconds(2500).InMicroseconds() == 2500);
    assert(base::Time::kMicrosecondsPerSecond == 1000000);

    int pipefds[2];
    assert(pipe(pipefds) == 0);
    {
        base::ScopedFD rfd(pipefds[0]);
        base::ScopedFD wfd(pipefds[1]);
        assert(rfd.is_valid() && wfd.is_valid());
        base::ScopedFD r2 = std::move(rfd);
        assert(!rfd.is_valid() && r2.is_valid());
        char b = 'x';
        assert(HANDLE_EINTR(write(wfd.get(), &b, 1)) == 1);
        char out = 0;
        assert(HANDLE_EINTR(read(r2.get(), &out, 1)) == 1 && out == 'x');
    }

    RefObj::destroyed.store(0);
    {
        base::OnceClosure cb;
        {
            scoped_refptr<RefObj> obj(new RefObj());
            cb = base::BindOnce(&RefObj::onDone, obj.get(), 99);
        }
        assert(RefObj::destroyed.load() == 0);
        std::move(cb).Run();
        assert(RefObj::destroyed.load() == 1);
    }

    {
        WeakHost host;
        auto w1 = host.factory.GetWeakPtr();
        auto c1 = base::BindOnce(&WeakHost::add, w1, 10);
        std::move(c1).Run(std::make_unique<int>(5));
        assert(host.calls == 1 && host.sum == 15);

        auto c2 = base::BindOnce(&WeakHost::add, w1, 20, std::make_unique<int>(3));
        host.factory.InvalidateWeakPtrs();
        assert(!w1);
        std::move(c2).Run();
        assert(host.calls == 1);

        auto w2 = host.factory.GetWeakPtr();
        assert(w2);
        auto c3 = base::BindOnce(&WeakHost::onOpt, w2);
        std::move(c3).Run(std::optional<int>(7));
        assert(host.sum == 22);

        auto rep = base::BindRepeating(&WeakHost::makeInt, base::Unretained(&host));
        assert(*rep.Run(123) == 123);
        auto curried = base::Bind(rep, 456);
        base::OnceCallback<std::unique_ptr<int>()> asOnce = curried;
        assert(*std::move(asOnce).Run() == 456);
    }

    {
        int val = 0;
        base::OnceCallback<void(int)> oc = base::BindOnce([](int* dst, int v) { *dst = v; }, &val);
        base::OnceClosure re = base::BindOnce(std::move(oc), 77);
        std::move(re).Run();
        assert(val == 77);
    }

    {
        base::WaitableEvent ev;
        {
            base::ScopedClosureRunner runner(
                    base::BindOnce(&base::WaitableEvent::Signal, base::Unretained(&ev)));
        }
        ev.Wait();
    }

    {
        base::Thread th("TestThread");
        assert(!th.IsRunning());
        assert(th.Start());
        assert(th.IsRunning());
        scoped_refptr<base::SequencedTaskRunner> runner = th.task_runner();
        assert(!runner->RunsTasksInCurrentSequence());

        WeakHost host;
        bool ok = false;
        base::WaitableEvent ev;
        std::atomic<bool> onSeq{false};
        runner->PostTask(FROM_HERE, base::BindOnce(
                [](scoped_refptr<base::SequencedTaskRunner> r, std::atomic<bool>* out) {
                    out->store(r->RunsTasksInCurrentSequence() &&
                               base::SequencedTaskRunnerHandle::Get() == r);
                },
                runner, &onSeq));
        runner->PostTask(FROM_HERE, base::Bind(&WeakHost::setPtr, host.factory.GetWeakPtr(), &ok, &ev));
        ev.Wait();
        assert(ok && onSeq.load());

        std::atomic<bool> delayedRan{false};
        runner->PostDelayedTask(FROM_HERE,
                                base::BindOnce([](std::atomic<bool>* f) { f->store(true); }, &delayedRan),
                                base::TimeDelta::FromSeconds(30));
        auto t0 = std::chrono::steady_clock::now();
        th.Stop();
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - t0).count();
        assert(!th.IsRunning());
        assert(!delayedRan.load());
        assert(ms < 1000);

        assert(th.Start());
        base::WaitableEvent ev2;
        th.task_runner()->PostTask(FROM_HERE,
                                   base::BindOnce(&base::WaitableEvent::Signal, base::Unretained(&ev2)));
        ev2.Wait();
        th.Stop();
    }

    {
        SEQUENCE_CHECKER(sc);
        DCHECK_CALLED_ON_VALID_SEQUENCE(sc);
        DETACH_FROM_SEQUENCE(sc);
        base::Thread th2("SeqCheck");
        th2.Start();
        base::WaitableEvent ev;
        th2.task_runner()->PostTask(FROM_HERE, base::BindOnce(
                [](base::SequenceChecker* c, base::WaitableEvent* e) {
                    DCHECK_CALLED_ON_VALID_SEQUENCE(*c);
                    e->Signal();
                },
                &sc, &ev));
        ev.Wait();
        th2.Stop();
    }

    {
        base::flat_map<int, int> fm;
        fm.emplace(1, 2);
        assert(fm.find(1)->second == 2);
        auto p = base::WrapUnique(new int(5));
        assert(*p == 5);
    }
}

void testVideoPixelFormat() {
    using android::VideoPixelFormat;
    assert(android::videoPixelFormatToString(VideoPixelFormat::NV12) == "NV12");
    assert(android::videoPixelFormatToString(VideoPixelFormat::RGBA) == "RGBA");
    assert(android::videoPixelFormatToString(VideoPixelFormat::P010) == "P010");
    assert(android::videoPixelFormatToString(VideoPixelFormat::BGRA) == "BGRA");
    assert(android::videoPixelFormatToString(VideoPixelFormat::UNKNOWN) == "UNKNOWN");

    assert(android::fourccToString(0x3231564eu) == "NV12");
    assert(android::fourccToString(0x00010203u).rfind("0x", 0) == 0);

    assert(android::bitDepth(VideoPixelFormat::NV12) == 8);
    assert(android::bitDepth(VideoPixelFormat::P010) == 10);
    assert(android::numPlanes(VideoPixelFormat::NV12) == 2);
    assert(android::numPlanes(VideoPixelFormat::I420) == 3);
    assert(android::isValidPlane(VideoPixelFormat::NV12, 0));
    assert(android::isValidPlane(VideoPixelFormat::NV12, 1));
    assert(!android::isValidPlane(VideoPixelFormat::NV12, 2));

    const android::ui::Size sz(1920, 1080);
    assert(android::planeSize(VideoPixelFormat::NV12, 0, sz) == android::ui::Size(1920, 1080));
    assert(android::planeSize(VideoPixelFormat::NV12, 1, sz) == android::ui::Size(1920, 540));
    assert(android::allocationSize(VideoPixelFormat::NV12, sz) == 1920u * 1080u * 3u / 2u);
}

void testMdpReplayStateMachine() {
    mdpreplay::MdpReplayEngine engine;
    mdpreplay::Config cfg{};
    cfg.width = 1920;
    cfg.height = 1088;
    cfg.srcPlaneSize0 = 1920 * 1088;
    cfg.srcPlaneSize1 = 1920 * 544;
    cfg.dstPlaneCount = 2;
    cfg.dstColor = 0x4c084c;
    cfg.dstStrideY = 1920;
    cfg.dstStrideUV = 1920;

    assert(!engine.ready() && !engine.permanentlyDisabled() && engine.jobCount() == 0);
    assert(!engine.configMatches(cfg));

    char reason[mdpreplay::kReasonBufSize]{};
    engine.BeginRecord(cfg, 10, 20);
    assert(mdpreplay::ActiveRecordingEngine() == &engine);
    assert(!engine.EndRecord(cfg, 10, 20, true, reason, sizeof(reason)));
    assert(mdpreplay::ActiveRecordingEngine() == nullptr);
    assert(std::strlen(reason) > 0);

    engine.BeginRecord(cfg, 10, 20);
    mdpreplay::OpMeta metas[2]{};
    metas[0].op = mdpreplay::kOpWriteFd;
    metas[0].fd = 10;
    metas[1].op = mdpreplay::kOpWriteFd;
    metas[1].fd = 999;
    mdpreplay::MdpSubmit sub{};
    sub.meta_count = 2;
    sub.metas = reinterpret_cast<uint64_t>(metas);
    engine.OnAsyncExec(5, &sub);
    engine.OnAsyncWait();
    assert(engine.jobCount() == 1);
    assert(!engine.EndRecord(cfg, 10, 20, true, reason, sizeof(reason)));
    assert(!engine.ready());

    engine.BeginRecord(cfg, 10, 20);
    for (int i = 0; i <= mdpreplay::kMaxJobs; ++i) {
        mdpreplay::MdpSubmit emptySub{};
        engine.OnAsyncExec(5, &emptySub);
    }
    assert(!engine.EndRecord(cfg, 10, 20, true, reason, sizeof(reason)));
    assert(!engine.ready());

    engine.BeginRecord(cfg, 10, 20);
    engine.OnAsyncExec(5, nullptr);
    assert(!engine.EndRecord(cfg, 10, 20, true, reason, sizeof(reason)));

    {
        engine.BeginRecord(cfg, 10, 20);
        mdpreplay::MdpPmqos pmqos{};
        mdpreplay::MdpSubmit sub{};
        sub.prop_addr = reinterpret_cast<uintptr_t>(&pmqos);
        sub.prop_size = static_cast<uint32_t>(sizeof(pmqos) + 8);
        engine.OnAsyncExec(5, &sub);
        assert(!engine.EndRecord(cfg, 10, 20, true, reason, sizeof(reason)));
    }

    {
        engine.BeginRecord(cfg, 10, 20);
        mdpreplay::HwMeta hw[mdpreplay::kMaxHwMeta]{};
        mdpreplay::MdpSubmit sub{};
        sub.hw_metas_read_v1 = reinterpret_cast<uintptr_t>(hw);
        sub.read_count_v1 = mdpreplay::kMaxHwMeta + 1;
        engine.OnAsyncExec(5, &sub);
        assert(!engine.EndRecord(cfg, 10, 20, true, reason, sizeof(reason)));
    }

    {
        engine.BeginRecord(cfg, 10, 20);
        mdpreplay::MdpSubmit sub{};
        sub.secData.is_secure = true;
        engine.OnAsyncExec(5, &sub);
        assert(!engine.EndRecord(cfg, 10, 20, true, reason, sizeof(reason)));
    }

    {
        engine.BeginRecord(cfg, 10, 20);
        mdpreplay::MdpSubmit sub{};
        sub.readback_ext = 0x1000;
        engine.OnAsyncExec(5, &sub);
        assert(!engine.EndRecord(cfg, 10, 20, true, reason, sizeof(reason)));
    }
}

void testKeyFrameConfig() {
    assert(android::computeKeyFramePeriod(-1, 30.0f) == 0u);
    assert(android::computeKeyFramePeriod(-1000000, 60.0f) == 0u);
    assert(android::computeKeyFramePeriod(std::numeric_limits<int64_t>::max(), 60.0f) == 0u);
    assert(android::computeKeyFramePeriod(0, 30.0f) == 1u);
    assert(android::computeKeyFramePeriod(10000, 30.0f) == 1u);
    assert(android::computeKeyFramePeriod(1000000, 30.0f) == 30u);
    assert(android::computeKeyFramePeriod(1000000, 60.0f) == 60u);
    assert(android::computeKeyFramePeriod(2000000, 30.0f) == 60u);
    assert(android::computeKeyFramePeriod(std::numeric_limits<int64_t>::max() - 1, 60.0f) ==
           std::numeric_limits<uint32_t>::max());
    assert(android::computeKeyFramePeriod(1000000, 0.0f) == 1u);
    assert(android::computeKeyFramePeriod(1000000, -30.0f) == 1u);
    assert(android::computeKeyFramePeriod(1000000, std::numeric_limits<float>::quiet_NaN()) == 1u);
    assert(android::computeKeyFramePeriod(1000000, std::numeric_limits<float>::infinity()) == 1u);

    assert(android::clampV4L2GopSize(0u) == 0);
    assert(android::clampV4L2GopSize(1u) == 1);
    assert(android::clampV4L2GopSize(30u) == 30);
    assert(android::clampV4L2GopSize(65535u) == 65535);
    assert(android::clampV4L2GopSize(65536u) == 65535);
    assert(android::clampV4L2GopSize(std::numeric_limits<uint32_t>::max()) == 65535);

    uint32_t c = 0;
    c = android::nextKeyFrameCounter(c, 0u);
    assert(c == 1u);
    c = android::nextKeyFrameCounter(c, 0u);
    assert(c == 1u);
    c = android::nextKeyFrameCounter(0u, 1u);
    assert(c == 0u);
    c = 0u;
    for (uint32_t i = 0; i < 30u; ++i) {
        c = android::nextKeyFrameCounter(c, 30u);
        assert(c == ((i + 1u) % 30u));
    }
    assert(android::nextKeyFrameCounter(std::numeric_limits<uint32_t>::max() - 1u,
                                        std::numeric_limits<uint32_t>::max()) == 0u);
}

struct MockFetchStep {
    c2_status_t status = C2_OK;
    int fd = -1;
    bool fenceReady = true;
    c2_status_t fenceWaitResult = C2_OK;
    bool returnNullBlock = false;
};

class MockBlockPool final : public C2BlockPool {
public:
    void push(MockFetchStep step) {
        std::lock_guard<std::mutex> lock(mu_);
        steps_.push_back(step);
    }

    void pushFallback(c2_status_t status, int fd) {
        std::lock_guard<std::mutex> lock(mu_);
        fallbackSteps_.push_back(MockFetchStep{status, fd, true, C2_OK, false});
    }

    void setDefaultStatus(c2_status_t status) {
        std::lock_guard<std::mutex> lock(mu_);
        defaultStatus_ = status;
    }

    uint64_t lastUsage() const {
        std::lock_guard<std::mutex> lock(mu_);
        return lastUsage_;
    }

    int fetchCalls() const { return fetchCalls_.load(); }

    c2_status_t fetchGraphicBlock(uint32_t width, uint32_t height, uint32_t format,
                                  C2MemoryUsage usage, std::shared_ptr<C2GraphicBlock>* block,
                                  C2Fence* fence) override {
        (void)width;
        (void)height;
        (void)format;
        fetchCalls_.fetch_add(1);
        MockFetchStep step;
        {
            std::lock_guard<std::mutex> lock(mu_);
            lastUsage_ = usage.expected;
            if (steps_.empty()) {
                return defaultStatus_;
            }
            step = steps_.front();
            steps_.pop_front();
        }
        if (fence) {
            fence->isReady = step.fenceReady;
            c2_status_t waitRes = step.fenceWaitResult;
            fence->waitFn = [waitRes](int64_t) { return waitRes; };
        }
        if (step.status == C2_OK && !step.returnNullBlock) {
            *block = std::make_shared<C2GraphicBlock>(step.fd);
        }
        return step.status;
    }

    c2_status_t fetchGraphicBlock(uint32_t width, uint32_t height, uint32_t format,
                                  C2MemoryUsage usage,
                                  std::shared_ptr<C2GraphicBlock>* block) override {
        (void)width;
        (void)height;
        (void)format;
        MockFetchStep step;
        {
            std::lock_guard<std::mutex> lock(mu_);
            lastUsage_ = usage.expected;
            if (fallbackSteps_.empty()) {
                return C2_BAD_STATE;
            }
            step = fallbackSteps_.front();
            fallbackSteps_.pop_front();
        }
        if (step.status == C2_OK && !step.returnNullBlock) {
            *block = std::make_shared<C2GraphicBlock>(step.fd);
        }
        return step.status;
    }

private:
    mutable std::mutex mu_;
    std::deque<MockFetchStep> steps_;
    std::deque<MockFetchStep> fallbackSteps_;
    c2_status_t defaultStatus_ = C2_TIMED_OUT;
    uint64_t lastUsage_ = 0;
    std::atomic<int> fetchCalls_{0};
};

void testVideoFramePoolSurfaceSwitch() {
    base::Thread clientThread("VideoFramePoolTestClient");
    assert(clientThread.Start());
    auto clientRunner = clientThread.task_runner();

    auto mockPool = std::make_shared<MockBlockPool>();
    for (int id = 100; id < 104; ++id) {
        mockPool->push(MockFetchStep{C2_OK, id, true, C2_OK, false});
    }
    for (int id = 200; id < 212; ++id) {
        mockPool->push(MockFetchStep{C2_OK, id, true, C2_OK, false});
    }
    mockPool->push(MockFetchStep{C2_BLOCKING, -1, false, C2_OK, false});
    mockPool->push(MockFetchStep{C2_OK, 300, true, C2_OK, false});
    mockPool->push(MockFetchStep{C2_BLOCKING, -1, false, C2_TIMED_OUT, false});
    mockPool->push(MockFetchStep{C2_TIMED_OUT, -1, true, C2_OK, false});
    mockPool->push(MockFetchStep{C2_OK, 301, true, C2_OK, false});
    mockPool->push(MockFetchStep{C2_OMITTED, -1, true, C2_OK, false});
    mockPool->pushFallback(C2_OK, 302);
    mockPool->push(MockFetchStep{C2_OK, -1, true, C2_OK, true});
    mockPool->push(MockFetchStep{C2_BAD_STATE, -1, true, C2_OK, false});

    std::unique_ptr<android::VideoFramePool> pool;
    {
        base::WaitableEvent created;
        clientRunner->PostTask(FROM_HERE, base::BindOnce([&]() {
            pool = android::VideoFramePool::Create(
                    mockPool, 4u, android::ui::Size(384, 576),
                    android::HalPixelFormat::YCBCR_420_888, false, clientRunner);
            created.Signal();
        }));
        created.Wait();
    }
    assert(pool != nullptr);

    auto fetchOne = [&](int* outFd, bool* outNonNull) {
        base::WaitableEvent done;
        clientRunner->PostTask(FROM_HERE, base::BindOnce([&]() {
            bool accepted = pool->getVideoFrame(
                    base::BindOnce([&](std::unique_ptr<android::VideoFrame> frame) {
                        *outNonNull = (frame != nullptr);
                        *outFd = (frame && !frame->getFDs().empty()) ? frame->getFDs()[0] : -1;
                        done.Signal();
                    }));
            assert(accepted);
            bool duplicate = pool->getVideoFrame(
                    base::BindOnce([](std::unique_ptr<android::VideoFrame>) { assert(false); }));
            assert(!duplicate);
        }));
        done.Wait();
    };

    int expectedIds[] = {100, 101, 102, 103, 200, 201, 202, 203, 204, 205,
                         206, 207, 208, 209, 210, 211, 300, 301, 302};
    for (int expected : expectedIds) {
        int fd = -1;
        bool nonNull = false;
        fetchOne(&fd, &nonNull);
        assert(nonNull);
        assert(fd == expected);
    }

    const uint64_t expectedUsage =
            static_cast<uint64_t>(android::hardware::graphics::common::V1_0::BufferUsage::VIDEO_DECODER) |
            C2MemoryUsage::CPU_READ | C2MemoryUsage::CPU_WRITE;
    assert(mockPool->lastUsage() == expectedUsage);

    int fd = 0;
    bool nonNull = true;
    fetchOne(&fd, &nonNull);
    assert(!nonNull);

    nonNull = true;
    fetchOne(&fd, &nonNull);
    assert(!nonNull);
    assert(mockPool->fetchCalls() == 24);

    {
        base::WaitableEvent destroyDone;
        clientRunner->PostTask(FROM_HERE, base::BindOnce([&]() {
            mockPool->setDefaultStatus(C2_TIMED_OUT);
            bool started = pool->getVideoFrame(
                    base::BindOnce([](std::unique_ptr<android::VideoFrame>) {}));
            assert(started);
            pool.reset();
            destroyDone.Signal();
        }));
        destroyDone.Wait();
    }

    auto securePool = std::make_shared<MockBlockPool>();
    securePool->push(MockFetchStep{C2_OK, 400, true, C2_OK, false});
    {
        base::WaitableEvent done;
        clientRunner->PostTask(FROM_HERE, base::BindOnce([&]() {
            pool = android::VideoFramePool::Create(
                    securePool, 2u, android::ui::Size(832, 768),
                    android::HalPixelFormat::YCBCR_420_888, true, clientRunner);
            assert(pool != nullptr);
            bool started = pool->getVideoFrame(
                    base::BindOnce([&](std::unique_ptr<android::VideoFrame> frame) {
                        assert(frame != nullptr);
                        assert(!frame->getFDs().empty() && frame->getFDs()[0] == 400);
                        pool.reset();
                        done.Signal();
                    }));
            assert(started);
        }));
        done.Wait();
    }
    const uint64_t expectedSecureUsage =
            static_cast<uint64_t>(android::hardware::graphics::common::V1_0::BufferUsage::VIDEO_DECODER) |
            C2MemoryUsage::READ_PROTECTED;
    assert(securePool->lastUsage() == expectedSecureUsage);

    clientThread.Stop();
}

}

int main() {
    testCompatLayer();
    testVideoPixelFormat();
    testMdpReplayStateMachine();
    testKeyFrameConfig();
    testVideoFramePoolSurfaceSwitch();
    return 0;
}
