// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: BSD-3-Clause

#include <cstddef>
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
#include <v4l2_codec2/common/DmaBufHandleSelect.h>
#include <v4l2_codec2/common/EncodeInputLayout.h>
#include <v4l2_codec2/common/KeyFrameConfig.h>
#include <v4l2_codec2/common/MtkColorDesc.h>
#include <v4l2_codec2/common/P010Convert.h>
#include <v4l2_codec2/common/VideoPixelFormat.h>
#include <v4l2_codec2/common/VideoTypes.h>
#include <v4l2_codec2/v4l2/DecoderPolicy.h>
#include <v4l2_codec2/components/VideoFramePool.h>
#include <v4l2_codec2/v4l2/MdpDirectBlit.h>
#include <v4l2_codec2/v4l2/MdpImageValidation.h>
#include <v4l2_codec2/v4l2/MdpReplay.h>

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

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
    int fenceWaitCalls() const { return fenceWaitCalls_.load(); }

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
            fence->waitFn = [this, waitRes](int64_t) {
                fenceWaitCalls_.fetch_add(1);
                return waitRes;
            };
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
    std::atomic<int> fenceWaitCalls_{0};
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
    mockPool->push(MockFetchStep{C2_OK, 303, false, C2_OK, false});
    mockPool->push(MockFetchStep{C2_OK, 304, false, C2_TIMED_OUT, false});
    mockPool->push(MockFetchStep{C2_OK, 305, true, C2_OK, false});
    mockPool->push(MockFetchStep{C2_OK, 306, false, C2_BAD_STATE, false});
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
                         206, 207, 208, 209, 210, 211, 300, 301, 302, 303, 305};
    for (int expected : expectedIds) {
        int fd = -1;
        bool nonNull = false;
        fetchOne(&fd, &nonNull);
        assert(nonNull);
        assert(fd == expected);
    }

    const uint64_t expectedUsage =
            static_cast<uint64_t>(android::HalBufferUsage::VIDEO_DECODER) |
            C2MemoryUsage::CPU_READ | C2MemoryUsage::CPU_WRITE;
    assert(mockPool->lastUsage() == expectedUsage);

    int fd = 0;
    bool nonNull = true;
    fetchOne(&fd, &nonNull);
    assert(!nonNull);

    nonNull = true;
    fetchOne(&fd, &nonNull);
    assert(!nonNull);

    nonNull = true;
    fetchOne(&fd, &nonNull);
    assert(!nonNull);
    assert(mockPool->fetchCalls() == 28);
    assert(mockPool->fenceWaitCalls() == 5);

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
            static_cast<uint64_t>(android::HalBufferUsage::VIDEO_DECODER) |
            C2MemoryUsage::READ_PROTECTED;
    assert(securePool->lastUsage() == expectedSecureUsage);

    clientThread.Stop();
}

mdpdirect::BlitParams makeValidBlitParams(int32_t codedW, int32_t codedH, int32_t cropX,
                                          int32_t cropY, int32_t cropW, int32_t cropH,
                                          mdpdirect::OutputFormat fmt) {
    mdpdirect::BlitParams p{};
    p.codedWidth = codedW;
    p.codedHeight = codedH;
    p.cropX = cropX;
    p.cropY = cropY;
    p.cropWidth = cropW;
    p.cropHeight = cropH;
    p.srcFd = 11;
    p.srcStrideY = static_cast<uint32_t>(codedW);
    p.srcStrideUV = static_cast<uint32_t>(codedW);
    const size_t srcYBytes = static_cast<size_t>(codedW) * static_cast<size_t>(codedH);
    const size_t srcUvBytes = static_cast<size_t>(codedW) * static_cast<size_t>(codedH / 2);
    p.srcOffsetY = 0;
    p.srcOffsetUV = srcYBytes;
    p.srcDmaBufSize = srcYBytes + srcUvBytes;

    const uint32_t visW = (cropW == 0 && cropH == 0) ? static_cast<uint32_t>(codedW)
                                                     : static_cast<uint32_t>(cropW);
    const uint32_t visH = (cropW == 0 && cropH == 0) ? static_cast<uint32_t>(codedH)
                                                     : static_cast<uint32_t>(cropH);
    const uint32_t chromaW = (visW + 1u) / 2u;
    const uint32_t chromaH = (visH + 1u) / 2u;
    const bool threePlane = mdpdirect::IsThreePlaneFormat(fmt);

    p.dstFd = 22;
    p.dstFormat = fmt;
    p.dstStrideY = visW;
    p.dstStrideUV = threePlane ? chromaW : (chromaW * 2u);
    const size_t dstYBytes = static_cast<size_t>(p.dstStrideY) * visH;
    const size_t dstCBytes = static_cast<size_t>(p.dstStrideUV) * chromaH;
    p.dstOffsetY = 0;
    if (!threePlane) {
        p.dstOffsetC = dstYBytes;
        p.dstOffsetV = 0;
        p.dstDmaBufSize = dstYBytes + dstCBytes;
    } else if (fmt == mdpdirect::OutputFormat::kI420) {
        p.dstOffsetC = dstYBytes;
        p.dstOffsetV = dstYBytes + dstCBytes;
        p.dstDmaBufSize = dstYBytes + dstCBytes * 2u;
    } else {
        p.dstOffsetV = dstYBytes;
        p.dstOffsetC = dstYBytes + dstCBytes;
        p.dstDmaBufSize = dstYBytes + dstCBytes * 2u;
    }
    return p;
}

void assertWriteOp(const mdpreplay::OpMeta& op, uint16_t engine, uint16_t offset, uint32_t value,
                   uint32_t mask) {
    assert(op.op == mdpreplay::kOpWrite);
    assert(op.engine == engine);
    assert(op.offset == offset);
    assert(op.value == value);
    assert(op.mask == mask);
}

void assertWriteFdOp(const mdpreplay::OpMeta& op, uint16_t engine, uint16_t offset, int fd,
                     uint32_t fdOffset) {
    assert(op.op == mdpreplay::kOpWriteFd);
    assert(op.engine == engine);
    assert(op.offset == offset);
    assert(op.fd == static_cast<uint32_t>(fd));
    assert(op.fd_offset == fdOffset);
}

void assertEventOp(const mdpreplay::OpMeta& op, uint8_t opCode, uint16_t eventId) {
    assert(op.op == opCode);
    assert(op.engine == 0);
    assert(op.event == eventId);
    assert(op.value == 0);
    assert(op.mask == 0);
}

void testMdpDirectBlitFormatsAndExactOps() {
    assert(mdpdirect::ComputeWrotCtrl(mdpdirect::OutputFormat::kNV12) == 0x0000500cu);
    assert(mdpdirect::ComputeWrotCtrl(mdpdirect::OutputFormat::kNV21) == 0x0000510cu);
    assert(mdpdirect::ComputeWrotCtrl(mdpdirect::OutputFormat::kI420) == 0x00005008u);
    assert(mdpdirect::ComputeWrotCtrl(mdpdirect::OutputFormat::kYV12) == 0x00005108u);

    assert(mdpdirect::ComputeWrotMainBufHeight(0) == 0u);
    assert(mdpdirect::ComputeWrotMainBufHeight(641) == 0u);
    assert(mdpdirect::ComputeWrotMainBufHeight(1) == 4u);
    assert(mdpdirect::ComputeWrotMainBufHeight(4) == 4u);
    assert(mdpdirect::ComputeWrotMainBufHeight(16) == 16u);
    assert(mdpdirect::ComputeWrotMainBufHeight(214) == 64u);
    assert(mdpdirect::ComputeWrotMainBufHeight(320) == 64u);
    assert(mdpdirect::ComputeWrotMainBufHeight(440) == 64u);
    assert(mdpdirect::ComputeWrotMainBufHeight(639) == 48u);
    assert(mdpdirect::ComputeWrotMainBufHeight(640) == 48u);

    const mdpdirect::OutputFormat formats[] = {
            mdpdirect::OutputFormat::kNV12,
            mdpdirect::OutputFormat::kNV21,
            mdpdirect::OutputFormat::kI420,
            mdpdirect::OutputFormat::kYV12,
    };

    for (mdpdirect::OutputFormat fmt : formats) {
        const mdpdirect::BlitParams params =
                makeValidBlitParams(1280, 736, 0, 0, 1280, 720, fmt);
        mdpdirect::BlitPlan plan;
        assert(mdpdirect::BuildBlitPlan(params, &plan));
        assert(plan.tiles.size() == 2u);
        assert(plan.ops.size() == mdpdirect::kFrameOpCount + 2u * mdpdirect::kTileOpCount);

        assert(plan.submit.meta_count == plan.ops.size());
        assert(plan.submit.metas == reinterpret_cast<uintptr_t>(plan.ops.data()));
        assert(plan.submit.priority == 10u);
        assert(plan.submit.engine_flag == 0x4100ULL);
        assert(plan.submit.prop_addr == reinterpret_cast<uintptr_t>(&plan.pmqos));
        assert(plan.submit.prop_size == sizeof(mdpreplay::MdpPmqos));
        assert(plan.pmqos.qos2_mdp_count == 2u);
        assert(plan.pmqos.qos2_mdp_port[0] == 8u);
        assert(plan.pmqos.qos2_mdp_port[1] == 14u);
        assert(plan.pmqos.mdp_total_pixel == 1280u * 736u);
        assert(plan.pmqos.qos2_mdp_bandwidth[0] == 1280u * 736u * 3u / 2u);
        assert(plan.pmqos.qos2_mdp_bandwidth[1] == 1280u * 720u * 3u / 2u);
        assert(plan.pmqos.mdp_total_datasize ==
               plan.pmqos.qos2_mdp_bandwidth[0] + plan.pmqos.qos2_mdp_bandwidth[1]);
        assert(plan.submit.read_count_v1 == 0u && plan.submit.hw_metas_read_v1 == 0u);
        assert(plan.submit.readback_ext == 0u);
        assert(!plan.submit.secData.is_secure && plan.submit.secData.addrMetadataCount == 0u);

        assertWriteOp(plan.ops[0], mdpdirect::kEngineMdpRdma0, mdpdirect::kRdmaDummyReg, 0u, 0x7u);
        assertWriteOp(plan.ops[1], mdpdirect::kEngineMdpRdma0, mdpdirect::kRdmaGmcifCon,
                      0x00010371u, 0x00030071u);
        assertWriteOp(plan.ops[2], mdpdirect::kEngineMdpRdma0, mdpdirect::kRdmaSrcCon,
                      0x0002860cu, 0x038cfe0fu);
        assertWriteOp(plan.ops[3], mdpdirect::kEngineMdpRdma0, mdpdirect::kRdmaCompCon,
                      0x060b0800u, 0xb0000000u);
        assertWriteOp(plan.ops[4], mdpdirect::kEngineMdpRdma0, mdpdirect::kRdmaCon,
                      0x00000030u, 0xffffffffu);
        assertWriteFdOp(plan.ops[5], mdpdirect::kEngineMdpRdma0, mdpdirect::kRdmaSrcBase0, 11, 0u);
        assertWriteFdOp(plan.ops[6], mdpdirect::kEngineMdpRdma0, mdpdirect::kRdmaSrcBase1, 11,
                        1280u * 736u);
        assertWriteOp(plan.ops[7], mdpdirect::kEngineMdpRdma0, mdpdirect::kRdmaSrcBase2, 0u,
                      0xffffffffu);
        assertWriteOp(plan.ops[8], mdpdirect::kEngineMdpRdma0, mdpdirect::kRdmaMfBkgdSizeInByte,
                      1280u * 32u, 0x001fffffu);
        assertWriteOp(plan.ops[9], mdpdirect::kEngineMdpRdma0, mdpdirect::kRdmaSfBkgdSizeInByte,
                      1280u * 16u, 0x001fffffu);
        assertWriteOp(plan.ops[10], mdpdirect::kEngineMdpRdma0, mdpdirect::kRdmaTransform0, 0u,
                      0x0f810000u);
        assertWriteOp(plan.ops[11], mdpdirect::kEngineMdpRdma0, mdpdirect::kRdmaDmabufCon0,
                      0x03000020u, 0x07ff007fu);
        assertWriteOp(plan.ops[12], mdpdirect::kEngineMdpRdma0, mdpdirect::kRdmaDmabufCon1,
                      0x01000010u, 0x077f003fu);
        assertWriteOp(plan.ops[13], mdpdirect::kEngineMdpRdma0, mdpdirect::kRdmaDmabufCon2, 0u,
                      0x073f003fu);
        assertWriteOp(plan.ops[14], mdpdirect::kEngineMdpRdma0, mdpdirect::kRdmaDmabufCon3, 0u,
                      0x073f003fu);

        assertWriteFdOp(plan.ops[15], mdpdirect::kEngineMdpWrot0, mdpdirect::kWrotBaseAddr, 22, 0u);
        assertWriteFdOp(plan.ops[16], mdpdirect::kEngineMdpWrot0, mdpdirect::kWrotBaseAddrC, 22,
                        static_cast<uint32_t>(params.dstOffsetC));
        if (mdpdirect::IsThreePlaneFormat(fmt)) {
            assertWriteFdOp(plan.ops[17], mdpdirect::kEngineMdpWrot0, mdpdirect::kWrotBaseAddrV,
                            22, static_cast<uint32_t>(params.dstOffsetV));
            if (fmt == mdpdirect::OutputFormat::kYV12) {
                assert(plan.ops[16].fd_offset > plan.ops[17].fd_offset);
            } else {
                assert(plan.ops[16].fd_offset < plan.ops[17].fd_offset);
            }
        } else {
            assertWriteOp(plan.ops[17], mdpdirect::kEngineMdpWrot0, mdpdirect::kWrotBaseAddrV, 0u,
                          0xffffffffu);
        }
        assertWriteOp(plan.ops[18], mdpdirect::kEngineMdpWrot0, mdpdirect::kWrotCtrl,
                      mdpdirect::ComputeWrotCtrl(fmt), 0xf131510fu);
        assertWriteOp(plan.ops[19], mdpdirect::kEngineMdpWrot0, mdpdirect::kWrotDummyRegDc, 0u,
                      0xffffffffu);
        assertWriteOp(plan.ops[20], mdpdirect::kEngineMdpWrot0, mdpdirect::kWrotDummyRegE0, 0u,
                      0xffffffffu);
        assertWriteOp(plan.ops[21], mdpdirect::kEngineMdpWrot0, mdpdirect::kWrotDummyReg48, 0u,
                      0x7u);
        assertWriteOp(plan.ops[22], mdpdirect::kEngineMdpWrot0, mdpdirect::kWrotDmaPreultra,
                      0x000d80c4u, 0xffffffffu);
        assertWriteOp(plan.ops[23], mdpdirect::kEngineMdpWrot0, mdpdirect::kWrotStride,
                      params.dstStrideY, 0xffffffffu);
        assertWriteOp(plan.ops[24], mdpdirect::kEngineMdpWrot0, mdpdirect::kWrotStrideC,
                      params.dstStrideUV, 0xffffffffu);
        assertWriteOp(plan.ops[25], mdpdirect::kEngineMdpWrot0, mdpdirect::kWrotStrideV,
                      params.dstStrideUV, 0xffffffffu);
        assertWriteOp(plan.ops[26], mdpdirect::kEngineMdpWrot0, mdpdirect::kWrotDitherCon, 0u,
                      0xffffffffu);
        assertWriteOp(plan.ops[27], mdpdirect::kEngineMdpWrot0, mdpdirect::kWrotMatCtrl,
                      0x000000f1u, 0xffffffffu);
        assertWriteOp(plan.ops[28], mdpdirect::kEngineMdpWrot0, mdpdirect::kWrotDither,
                      0xff000000u, 0xffffffffu);
        assertWriteOp(plan.ops[29], mdpdirect::kEngineMdpWrot0, mdpdirect::kWrotEol,
                      0x80000000u, 0x80000000u);
        assertWriteOp(plan.ops[30], mdpdirect::kEngineMdpWrot0, mdpdirect::kWrotFifoTest,
                      0x00000100u, 0xffffffffu);
        assertWriteOp(plan.ops[31], mdpdirect::kEngineMdpWrot0, mdpdirect::kWrotMainBufSize, 0u,
                      0x00000077u);
        assertWriteOp(plan.ops[32], mdpdirect::kEngineMdpWrot0, mdpdirect::kWrotRotEn,
                      0x00900000u, 0x00900000u);

        const uint32_t expectedChromaStep = mdpdirect::IsThreePlaneFormat(fmt) ? 320u : 640u;
        for (size_t t = 0; t < 2u; ++t) {
            const size_t base = mdpdirect::kFrameOpCount + t * mdpdirect::kTileOpCount;
            const uint32_t outX = static_cast<uint32_t>(t * 640u);
            const uint32_t outCOff = static_cast<uint32_t>(t * expectedChromaStep);
            assertWriteOp(plan.ops[base + 0], mdpdirect::kEngineMmsysMutex,
                          mdpdirect::kMutex3Mod0, 0x00000081u, 0xffffffffu);
            assertWriteOp(plan.ops[base + 1], mdpdirect::kEngineMmsysMutex,
                          mdpdirect::kMutex3Mod1, 0u, 0xffffffffu);
            assertWriteOp(plan.ops[base + 2], mdpdirect::kEngineMmsysMutex,
                          mdpdirect::kMutex3Sof, 0u, 0x7u);
            assertWriteOp(plan.ops[base + 3], mdpdirect::kEngineMmsysConfig,
                          mdpdirect::kMmsysRdma0MoutEn, 0x2u, 0xffffffffu);
            assertWriteOp(plan.ops[base + 4], mdpdirect::kEngineMmsysConfig,
                          mdpdirect::kMmsysWrot0SelIn, 0u, 0xffffffffu);
            assertWriteOp(plan.ops[base + 5], mdpdirect::kEngineMdpWrot0,
                          mdpdirect::kWrotOfstAddr, outX, 0xffffffffu);
            assertWriteOp(plan.ops[base + 6], mdpdirect::kEngineMdpWrot0,
                          mdpdirect::kWrotOfstAddrC, outCOff, 0xffffffffu);
            assertWriteOp(plan.ops[base + 7], mdpdirect::kEngineMdpWrot0,
                          mdpdirect::kWrotOfstAddrV, outCOff, 0xffffffffu);
            assertWriteOp(plan.ops[base + 8], mdpdirect::kEngineMdpWrot0, mdpdirect::kWrotInSize,
                          (720u << 16) | 640u, 0xffffffffu);
            assertWriteOp(plan.ops[base + 9], mdpdirect::kEngineMdpWrot0, mdpdirect::kWrotTarSize,
                          (720u << 16) | 640u, 0xffffffffu);
            assertWriteOp(plan.ops[base + 10], mdpdirect::kEngineMdpWrot0,
                          mdpdirect::kWrotCropOfst, 0u, 0xffffffffu);
            assertWriteOp(plan.ops[base + 11], mdpdirect::kEngineMdpWrot0,
                          mdpdirect::kWrotMainBufSize, (640u << 16) | (48u << 8), 0xffff7f00u);
            assertWriteOp(plan.ops[base + 12], mdpdirect::kEngineMdpWrot0, mdpdirect::kWrotIntEn,
                          1u, 0xffffffffu);
            assertWriteOp(plan.ops[base + 13], mdpdirect::kEngineMdpWrot0, mdpdirect::kWrotRotEn,
                          1u, 1u);
            assertWriteOp(plan.ops[base + 14], mdpdirect::kEngineMdpRdma0, mdpdirect::kRdmaEn,
                          1u, 1u);
            assertWriteOp(plan.ops[base + 15], mdpdirect::kEngineMdpRdma0,
                          mdpdirect::kRdmaSrcOffset0, outX * 32u, 0xffffffffu);
            assertWriteOp(plan.ops[base + 16], mdpdirect::kEngineMdpRdma0,
                          mdpdirect::kRdmaSrcOffset1, outX * 16u, 0xffffffffu);
            assertWriteOp(plan.ops[base + 17], mdpdirect::kEngineMdpRdma0,
                          mdpdirect::kRdmaSrcOffset2, outX * 16u, 0xffffffffu);
            assertWriteOp(plan.ops[base + 18], mdpdirect::kEngineMdpRdma0,
                          mdpdirect::kRdmaMfSrcSize, (736u << 16) | 640u, 0xffffffffu);
            assertWriteOp(plan.ops[base + 19], mdpdirect::kEngineMdpRdma0,
                          mdpdirect::kRdmaMfClipSize, (720u << 16) | 640u, 0xffffffffu);
            assertWriteOp(plan.ops[base + 20], mdpdirect::kEngineMdpRdma0,
                          mdpdirect::kRdmaMfOffset1, 0u, 0xffffffffu);
            assertEventOp(plan.ops[base + 21], mdpreplay::kOpClear, mdpdirect::kEventRdma0Sof);
            assertEventOp(plan.ops[base + 22], mdpreplay::kOpClear, mdpdirect::kEventWrot0Sof);
            assertWriteOp(plan.ops[base + 23], mdpdirect::kEngineMmsysMutex,
                          mdpdirect::kMutex3En, 1u, 0xffffffffu);
            assertEventOp(plan.ops[base + 24], mdpreplay::kOpWait, mdpdirect::kEventRdma0Sof);
            assertEventOp(plan.ops[base + 25], mdpreplay::kOpWait, mdpdirect::kEventWrot0Sof);
            assertEventOp(plan.ops[base + 26], mdpreplay::kOpWait, mdpdirect::kEventRdma0Eof);
            assertEventOp(plan.ops[base + 27], mdpreplay::kOpWait,
                          mdpdirect::kEventWrot0WriteEof);
            assertWriteOp(plan.ops[base + 28], mdpdirect::kEngineMdpWrot0, mdpdirect::kWrotRotEn,
                          0u, 1u);
            assertWriteOp(plan.ops[base + 29], mdpdirect::kEngineMmsysConfig,
                          mdpdirect::kMmsysRdma0MoutEn, 0u, 0xffffffffu);
            assertWriteOp(plan.ops[base + 30], mdpdirect::kEngineMmsysConfig,
                          mdpdirect::kMmsysWrot0SelIn, 0u, 0xffffffffu);
        }

        mdpdirect::BlitPlan plan2;
        assert(mdpdirect::BuildBlitPlan(params, &plan2));
        assert(plan.ops.size() == plan2.ops.size());
        assert(std::memcmp(plan.ops.data(), plan2.ops.data(),
                           plan.ops.size() * sizeof(mdpreplay::OpMeta)) == 0);
        assert(plan.submit.meta_count == plan2.submit.meta_count);
        assert(plan.submit.engine_flag == plan2.submit.engine_flag);
        assert(plan.submit.priority == plan2.submit.priority);
    }
}

void testMdpDirectBlitResolutionsAndCropping() {
    struct ResolutionCase {
        int32_t codedW;
        int32_t codedH;
        int32_t cropW;
        int32_t cropH;
        size_t expectedTiles;
        uint32_t lastTileW;
        uint32_t lastRdmaW;
        uint32_t lastMainBlkH;
    };

    const ResolutionCase cases[] = {
            {320, 256, 320, 240, 1u, 320u, 320u, 64u},
            {864, 480, 854, 480, 2u, 214u, 224u, 64u},
            {1088, 1248, 1080, 1240, 2u, 440u, 448u, 64u},
            {1280, 736, 1280, 720, 2u, 640u, 640u, 48u},
            {1920, 1088, 1920, 1080, 3u, 640u, 640u, 48u},
            {1920, 1088, 0, 0, 3u, 640u, 640u, 48u},
    };

    for (const ResolutionCase& c : cases) {
        const mdpdirect::BlitParams params = makeValidBlitParams(
                c.codedW, c.codedH, 0, 0, c.cropW, c.cropH, mdpdirect::OutputFormat::kNV12);
        mdpdirect::BlitPlan plan;
        assert(mdpdirect::BuildBlitPlan(params, &plan));
        assert(plan.tiles.size() == c.expectedTiles);
        assert(plan.ops.size() ==
               mdpdirect::kFrameOpCount + c.expectedTiles * mdpdirect::kTileOpCount);

        uint32_t sumWidth = 0;
        for (size_t i = 0; i < plan.tiles.size(); ++i) {
            const mdpdirect::TileRect& tile = plan.tiles[i];
            assert(tile.rdmaInWidth <= mdpdirect::kMaxTileWidth);
            assert((tile.rdmaInWidth % mdpdirect::kBlockWidth) == 0);
            assert((tile.rdmaInHeight % mdpdirect::kBlockHeight) == 0);
            assert(tile.outX == sumWidth);
            sumWidth += tile.width;
        }
        const uint32_t expectedVisW = c.cropW == 0 ? static_cast<uint32_t>(c.codedW)
                                                   : static_cast<uint32_t>(c.cropW);
        assert(sumWidth == expectedVisW);
        const mdpdirect::TileRect& last = plan.tiles.back();
        assert(last.width == c.lastTileW);
        assert(last.rdmaInWidth == c.lastRdmaW);
        const size_t lastBase =
                mdpdirect::kFrameOpCount + (c.expectedTiles - 1u) * mdpdirect::kTileOpCount;
        assertWriteOp(plan.ops[lastBase + 11], mdpdirect::kEngineMdpWrot0,
                      mdpdirect::kWrotMainBufSize, (c.lastTileW << 16) | (c.lastMainBlkH << 8),
                      0xffff7f00u);
    }

    {
        const mdpdirect::BlitParams params = makeValidBlitParams(
                1280, 736, 16, 32, 638, 358, mdpdirect::OutputFormat::kI420);
        mdpdirect::BlitPlan plan;
        assert(mdpdirect::BuildBlitPlan(params, &plan));
        assert(plan.tiles.size() == 1u);
        const mdpdirect::TileRect& t = plan.tiles[0];
        assert(t.rdmaInLeft == 16u && t.rdmaInTop == 32u);
        assert(t.rdmaInWidth == 640u && t.rdmaInHeight == 384u);
        assert(t.clipOffX == 0u && t.clipOffY == 0u);
        assert(t.width == 638u && t.height == 358u);
        const size_t base = mdpdirect::kFrameOpCount;
        assertWriteOp(plan.ops[base + 15], mdpdirect::kEngineMdpRdma0, mdpdirect::kRdmaSrcOffset0,
                      1280u * 32u + 16u * 32u, 0xffffffffu);
        assertWriteOp(plan.ops[base + 16], mdpdirect::kEngineMdpRdma0, mdpdirect::kRdmaSrcOffset1,
                      1280u * 16u + 16u * 16u, 0xffffffffu);
        assertWriteOp(plan.ops[base + 18], mdpdirect::kEngineMdpRdma0, mdpdirect::kRdmaMfSrcSize,
                      (384u << 16) | 640u, 0xffffffffu);
        assertWriteOp(plan.ops[base + 19], mdpdirect::kEngineMdpRdma0, mdpdirect::kRdmaMfClipSize,
                      (358u << 16) | 638u, 0xffffffffu);
        assertWriteOp(plan.ops[base + 20], mdpdirect::kEngineMdpRdma0, mdpdirect::kRdmaMfOffset1,
                      0u, 0xffffffffu);
    }

    {
        const mdpdirect::BlitParams params = makeValidBlitParams(
                800, 256, 6, 10, 700, 200, mdpdirect::OutputFormat::kNV21);
        mdpdirect::BlitPlan plan;
        assert(mdpdirect::BuildBlitPlan(params, &plan));
        assert(plan.tiles.size() == 2u);
        assert(plan.tiles[0].rdmaInLeft == 0u && plan.tiles[0].rdmaInWidth == 640u);
        assert(plan.tiles[0].clipOffX == 6u && plan.tiles[0].clipOffY == 10u);
        assert(plan.tiles[0].outX == 0u && plan.tiles[0].width == 634u);
        assert(plan.tiles[1].rdmaInLeft == 640u && plan.tiles[1].rdmaInWidth == 80u);
        assert(plan.tiles[1].clipOffX == 0u && plan.tiles[1].clipOffY == 10u);
        assert(plan.tiles[1].outX == 634u && plan.tiles[1].width == 66u);
        const size_t base0 = mdpdirect::kFrameOpCount;
        assertWriteOp(plan.ops[base0 + 20], mdpdirect::kEngineMdpRdma0, mdpdirect::kRdmaMfOffset1,
                      (10u << 16) | 6u, 0xffffffffu);
    }

    {
        const mdpdirect::BlitParams params = makeValidBlitParams(
                800, 256, 6, 8, 700, 198, mdpdirect::OutputFormat::kYV12);
        mdpdirect::BlitPlan plan;
        assert(mdpdirect::BuildBlitPlan(params, &plan));
        assert(plan.tiles.size() == 2u);
        assert(plan.tiles[0].outX == 0u && plan.tiles[0].width == 634u);
        assert((plan.tiles[1].outX % 2u) == 0u);
        assert(plan.tiles[1].outX == 634u && plan.tiles[1].width == 66u);
        assert(plan.tiles[1].rdmaInLeft == 640u && plan.tiles[1].rdmaInWidth == 80u);
        assert(plan.tiles[1].clipOffX == 0u && plan.tiles[1].clipOffY == 8u);
        const size_t base1 = mdpdirect::kFrameOpCount + mdpdirect::kTileOpCount;
        assertWriteOp(plan.ops[base1 + 6], mdpdirect::kEngineMdpWrot0, mdpdirect::kWrotOfstAddrC,
                      317u, 0xffffffffu);
        assertWriteOp(plan.ops[base1 + 20], mdpdirect::kEngineMdpRdma0, mdpdirect::kRdmaMfOffset1,
                      (8u << 16) | 0u, 0xffffffffu);
    }
}

void testMdpDirectBlitValidationRejectsBadInputs() {
    const mdpdirect::BlitParams good = makeValidBlitParams(
            1280, 736, 0, 0, 1280, 720, mdpdirect::OutputFormat::kNV12);
    mdpdirect::BlitPlan plan;
    assert(mdpdirect::ValidateParams(good));
    assert(!mdpdirect::BuildBlitPlan(good, nullptr));

    auto expectInvalid = [&](auto mutator) {
        mdpdirect::BlitParams p = good;
        mutator(p);
        assert(!mdpdirect::ValidateParams(p));
        assert(!mdpdirect::BuildBlitPlan(p, &plan));
    };

    expectInvalid([](auto& p) { p.dstFormat = static_cast<mdpdirect::OutputFormat>(0xdeadbeefu); });
    expectInvalid([](auto& p) { p.srcFd = -1; });
    expectInvalid([](auto& p) { p.dstFd = -1; });
    expectInvalid([](auto& p) { p.codedWidth = 0; });
    expectInvalid([](auto& p) { p.codedHeight = 0; });
    expectInvalid([](auto& p) { p.codedWidth = -16; });
    expectInvalid([](auto& p) { p.codedHeight = -32; });
    expectInvalid([](auto& p) { p.codedWidth = 1278; });
    expectInvalid([](auto& p) { p.codedHeight = 720; });
    expectInvalid([](auto& p) { p.codedWidth = 16016; });
    expectInvalid([](auto& p) { p.codedHeight = 16032; });
    expectInvalid([](auto& p) { p.cropX = -1; });
    expectInvalid([](auto& p) { p.cropY = -1; });
    expectInvalid([](auto& p) { p.cropWidth = 0; });
    expectInvalid([](auto& p) { p.cropHeight = 0; });
    expectInvalid([](auto& p) {
        p.cropX = 16;
        p.cropWidth = 0;
        p.cropHeight = 0;
    });
    expectInvalid([](auto& p) { p.cropX = 16; });
    expectInvalid([](auto& p) { p.cropY = 32; });
    expectInvalid([](auto& p) { p.cropWidth = std::numeric_limits<int32_t>::max(); });
    expectInvalid([](auto& p) { p.srcStrideY = 1264; });
    expectInvalid([](auto& p) { p.srcStrideY = 1288; });
    expectInvalid([](auto& p) { p.srcStrideY = mdpdirect::kMaxRdmaYStride + 16u; });
    expectInvalid([](auto& p) { p.srcStrideUV = 1264; });
    expectInvalid([](auto& p) { p.srcStrideUV = 1288; });
    expectInvalid([](auto& p) { p.srcStrideUV = mdpdirect::kMaxRdmaUVStride + 16u; });
    expectInvalid([](auto& p) { p.srcDmaBufSize = 0; });
    expectInvalid([](auto& p) { p.srcDmaBufSize -= 1u; });
    expectInvalid([](auto& p) { p.srcOffsetUV = 16u; });
    expectInvalid([](auto& p) {
        p.srcOffsetY = static_cast<size_t>(UINT32_MAX) + 1u;
        p.srcDmaBufSize = static_cast<size_t>(1ULL << 34);
    });
    expectInvalid([](auto& p) {
        p.srcOffsetUV = static_cast<size_t>(UINT32_MAX) + 1u;
        p.srcDmaBufSize = static_cast<size_t>(1ULL << 34);
    });
    expectInvalid([](auto& p) {
        p.srcOffsetUV = static_cast<size_t>(UINT32_MAX) - 16u;
        p.srcDmaBufSize = static_cast<size_t>(1ULL << 34);
    });
    expectInvalid([](auto& p) {
        p.dstOffsetY = static_cast<size_t>(UINT32_MAX) + 1u;
        p.dstDmaBufSize = static_cast<size_t>(1ULL << 34);
    });
    expectInvalid([](auto& p) {
        p.dstOffsetC = static_cast<size_t>(UINT32_MAX) + 1u;
        p.dstDmaBufSize = static_cast<size_t>(1ULL << 34);
    });
    expectInvalid([](auto& p) {
        p.dstOffsetC = static_cast<size_t>(UINT32_MAX) - 16u;
        p.dstDmaBufSize = static_cast<size_t>(1ULL << 34);
    });
    expectInvalid([](auto& p) { p.dstStrideY = 1279; });
    expectInvalid([](auto& p) { p.dstStrideUV = 1278; });
    expectInvalid([](auto& p) {
        p.dstStrideY = static_cast<uint32_t>(std::numeric_limits<int32_t>::max()) + 1u;
    });
    expectInvalid([](auto& p) {
        p.dstStrideY = 0x1000000u;
        p.dstDmaBufSize = static_cast<size_t>(1ULL << 36);
    });
    expectInvalid([](auto& p) { p.dstDmaBufSize = 0; });
    expectInvalid([](auto& p) { p.dstDmaBufSize -= 1u; });
    expectInvalid([](auto& p) { p.dstOffsetC = 64u; });
    expectInvalid([](auto& p) { p.dstOffsetV = 1280u * 720u; });

    assert(!mdpdirect::ValidateParams(
            makeValidBlitParams(1280, 736, 1, 0, 640, 360, mdpdirect::OutputFormat::kNV12)));
    assert(!mdpdirect::ValidateParams(
            makeValidBlitParams(1280, 736, 0, 1, 640, 360, mdpdirect::OutputFormat::kNV12)));
    assert(!mdpdirect::ValidateParams(
            makeValidBlitParams(1280, 736, 16, 32, 639, 360, mdpdirect::OutputFormat::kI420)));
    assert(!mdpdirect::ValidateParams(
            makeValidBlitParams(1280, 736, 16, 32, 640, 359, mdpdirect::OutputFormat::kI420)));

    const mdpdirect::BlitParams goodI420 = makeValidBlitParams(
            1280, 736, 0, 0, 1280, 720, mdpdirect::OutputFormat::kI420);
    assert(mdpdirect::ValidateParams(goodI420));
    {
        mdpdirect::BlitParams bad = goodI420;
        bad.dstStrideUV = 639;
        assert(!mdpdirect::ValidateParams(bad));
    }
    {
        mdpdirect::BlitParams bad = goodI420;
        bad.dstOffsetV = bad.dstOffsetC + 100u;
        assert(!mdpdirect::ValidateParams(bad));
    }
    {
        mdpdirect::BlitParams bad = goodI420;
        bad.dstDmaBufSize -= 1u;
        assert(!mdpdirect::ValidateParams(bad));
    }
    {
        mdpdirect::BlitParams bad = goodI420;
        bad.dstOffsetV = static_cast<size_t>(UINT32_MAX) + 1u;
        bad.dstDmaBufSize = static_cast<size_t>(1ULL << 34);
        assert(!mdpdirect::ValidateParams(bad));
    }
}

void testMdpDirectBlitIovaCacheTracker() {
    mdpdirect::IovaCacheTracker tracker;
    assert(tracker.capacity() == mdpdirect::kMaxIovaCacheEntries);
    assert(tracker.size() == 0u);

    std::vector<std::pair<dev_t, ino_t>> unmappedInodes;
    std::vector<int> unmappedFds;
    auto unmapCb = [&](int fd) {
        struct stat st {};
        assert(fstat(fd, &st) == 0);
        unmappedInodes.emplace_back(st.st_dev, st.st_ino);
        unmappedFds.push_back(fd);
    };

    assert(!tracker.Track(-1, unmapCb));
    assert(unmappedFds.empty());

    std::vector<int> pipes;
    std::vector<std::pair<dev_t, ino_t>> inodes;
    const size_t totalPipes = mdpdirect::kMaxIovaCacheEntries + 4u;
    for (size_t i = 0; i < totalPipes; ++i) {
        int fds[2] = {-1, -1};
        assert(pipe(fds) == 0);
        close(fds[1]);
        struct stat st {};
        assert(fstat(fds[0], &st) == 0);
        pipes.push_back(fds[0]);
        inodes.emplace_back(st.st_dev, st.st_ino);
    }

    for (size_t i = 0; i < mdpdirect::kMaxIovaCacheEntries; ++i) {
        assert(tracker.Track(pipes[i], unmapCb));
    }
    assert(tracker.size() == mdpdirect::kMaxIovaCacheEntries);
    assert(unmappedInodes.empty());

    const int dupZero = dup(pipes[0]);
    assert(dupZero >= 0);
    assert(tracker.Track(dupZero, unmapCb));
    close(dupZero);
    assert(tracker.size() == mdpdirect::kMaxIovaCacheEntries);
    assert(unmappedInodes.empty());

    close(pipes[1]);
    pipes[1] = -1;

    assert(tracker.Track(pipes[mdpdirect::kMaxIovaCacheEntries], unmapCb));
    assert(tracker.size() == mdpdirect::kMaxIovaCacheEntries);
    assert(unmappedInodes.size() == 1u);
    assert(unmappedInodes[0] == inodes[1]);
    assert(fcntl(unmappedFds[0], F_GETFD) == -1 && errno == EBADF);

    for (size_t i = mdpdirect::kMaxIovaCacheEntries + 1u; i < totalPipes; ++i) {
        assert(tracker.Track(pipes[i], unmapCb));
    }
    assert(tracker.size() == mdpdirect::kMaxIovaCacheEntries);
    assert(unmappedInodes.size() == 4u);
    assert(unmappedInodes[1] == inodes[2]);
    assert(unmappedInodes[2] == inodes[3]);
    assert(unmappedInodes[3] == inodes[4]);

    tracker.Clear(unmapCb);
    assert(tracker.size() == 0u);
    assert(unmappedInodes.size() == totalPipes);
    for (int closedFd : unmappedFds) {
        assert(fcntl(closedFd, F_GETFD) == -1 && errno == EBADF);
    }

    for (int fd : pipes) {
        if (fd >= 0) {
            close(fd);
        }
    }
}

void testSingleBackingDmaBufSelection() {
    auto makeStat = [](dev_t dev, ino_t ino, off_t sz) {
        struct stat st = {};
        st.st_dev = dev;
        st.st_ino = ino;
        st.st_size = sz;
        return st;
    };

    {
        const int fds[] = {10, 11};
        android::DmaBufSelection sel;
        bool ok = android::selectSingleBackingDmaBufFd(
                fds, 2, &sel,
                [](int fd) { return fd == 11; },
                [&](int fd, struct stat* st) {
                    if (fd != 11) return false;
                    *st = makeStat(7, 1001, 3133440);
                    return true;
                });
        assert(ok && sel.fd == 11 && sel.info.st_ino == 1001 && sel.info.st_size == 3133440);
    }

    {
        const int fds[] = {20, 21, 22};
        android::DmaBufSelection sel;
        bool ok = android::selectSingleBackingDmaBufFd(
                fds, 3, &sel,
                [](int fd) { return fd == 20 || fd == 21; },
                [&](int fd, struct stat* st) {
                    if (fd == 20 || fd == 21) {
                        *st = makeStat(9, 2002, 3133440);
                        return true;
                    }
                    return false;
                });
        assert(ok && sel.fd == 20 && sel.info.st_ino == 2002);
    }

    {
        const int fds[] = {30, 31};
        android::DmaBufSelection sel;
        bool ok = android::selectSingleBackingDmaBufFd(
                fds, 2, &sel,
                [](int fd) { return fd == 30; },
                [&](int fd, struct stat* st) {
                    if (fd == 30) {
                        *st = makeStat(9, 3003, 1474560);
                        return true;
                    }
                    return false;
                });
        assert(ok && sel.fd == 30 && sel.info.st_ino == 3003);
    }

    {
        const int fds[] = {40};
        android::DmaBufSelection sel;
        bool ok = android::selectSingleBackingDmaBufFd(
                fds, 1, &sel,
                [](int fd) { return fd == 40; },
                [&](int fd, struct stat* st) {
                    if (fd == 40) {
                        *st = makeStat(9, 4004, 1474560);
                        return true;
                    }
                    return false;
                });
        assert(ok && sel.fd == 40 && sel.info.st_ino == 4004);
    }

    {
        struct PackedCrosHandleMirror {
            int32_t fds[5];
            uint32_t strides[4];
            uint32_t offsets[4];
            uint32_t sizes[4];
            uint32_t id;
            uint32_t width;
            uint32_t height;
            uint32_t format;
            uint32_t tiling;
            uint64_t format_modifier;
            uint64_t use_flags;
            uint32_t magic;
            uint32_t pixel_stride;
            int32_t droid_format;
            int64_t usage;
            uint32_t num_planes;
            uint64_t reserved_region_size;
            uint64_t total_size;
        } __attribute__((packed));
        static_assert(sizeof(PackedCrosHandleMirror) == android::kCrosGrallocHandleWords * sizeof(int32_t));
        static_assert(offsetof(PackedCrosHandleMirror, magic) == android::kCrosGrallocMagicWord * sizeof(int32_t));
        static_assert(offsetof(PackedCrosHandleMirror, num_planes) ==
                      android::kCrosGrallocNumPlanesWord * sizeof(int32_t));
        static_assert(offsetof(PackedCrosHandleMirror, reserved_region_size) ==
                      android::kCrosGrallocReservedSizeLoWord * sizeof(int32_t));
        static_assert(offsetof(PackedCrosHandleMirror, total_size) ==
                      android::kCrosGrallocTotalSizeLoWord * sizeof(int32_t));

        PackedCrosHandleMirror raw = {};
        raw.fds[0] = 80;
        raw.fds[1] = 81;
        raw.fds[2] = 82;
        raw.fds[3] = -1;
        raw.fds[4] = -1;
        raw.magic = android::kCrosGrallocMagic;
        raw.num_planes = 2;
        raw.reserved_region_size = 4096;
        raw.total_size = 3133440 + 4096;

        int wrappedData[android::kCrosGrallocHandleWords + 11] = {};
        std::memcpy(wrappedData, &raw, sizeof(raw));

        assert(android::effectivePlaneFdCount(wrappedData, 3, 33) == 2);
        assert(android::effectivePlaneFdCount(wrappedData, 3, 44) == 2);

        android::DmaBufSelection sel;
        bool ok = android::selectSingleBackingDmaBufFd(
                wrappedData, 3, 44, &sel,
                [](int fd) { return fd == 80 || fd == 81 || fd == 82; },
                [&](int fd, struct stat* st) {
                    if (fd == 80 || fd == 81) {
                        *st = makeStat(9, 8001, 3133440);
                        return true;
                    }
                    if (fd == 82) {
                        *st = makeStat(9, 8002, 4096);
                        return true;
                    }
                    return false;
                });
        assert(ok && sel.fd == 80 && sel.info.st_ino == 8001 && sel.info.st_size == 3133440);

        bool splitPlanesOk = android::selectSingleBackingDmaBufFd(
                wrappedData, 3, 44, &sel,
                [](int fd) { return fd == 80 || fd == 81 || fd == 82; },
                [&](int fd, struct stat* st) {
                    if (fd == 80) {
                        *st = makeStat(9, 8101, 2088960);
                        return true;
                    }
                    if (fd == 81) {
                        *st = makeStat(9, 8102, 1044480);
                        return true;
                    }
                    if (fd == 82) {
                        *st = makeStat(9, 8103, 4096);
                        return true;
                    }
                    return false;
                });
        assert(!splitPlanesOk);

        raw.fds[0] = 90;
        raw.fds[1] = 91;
        raw.fds[2] = -1;
        raw.num_planes = 1;
        raw.total_size = 4147200 + 4096;
        std::memcpy(wrappedData, &raw, sizeof(raw));
        assert(android::effectivePlaneFdCount(wrappedData, 2, 34) == 1);
        ok = android::selectSingleBackingDmaBufFd(
                wrappedData, 2, 45, &sel,
                [](int fd) { return fd == 90 || fd == 91; },
                [&](int fd, struct stat* st) {
                    *st = makeStat(9, fd == 90 ? 9001 : 9002, fd == 90 ? 4147200 : 4096);
                    return true;
                });
        assert(ok && sel.fd == 90 && sel.info.st_ino == 9001 && sel.info.st_size == 4147200);

        raw.magic = 0x12345678u;
        std::memcpy(wrappedData, &raw, sizeof(raw));
        assert(android::effectivePlaneFdCount(wrappedData, 2, 45) == 2);
    }

    {
        const int fds[] = {50, 51};
        android::DmaBufSelection sel;
        bool ok = android::selectSingleBackingDmaBufFd(
                fds, 2, &sel,
                [](int fd) { return fd == 50 || fd == 51; },
                [&](int fd, struct stat* st) {
                    *st = makeStat(9, fd == 50 ? 5001 : 5002, 1048576);
                    return true;
                });
        assert(!ok);
    }

    {
        const int fds[] = {60, 61};
        android::DmaBufSelection sel;
        bool ok = android::selectSingleBackingDmaBufFd(
                fds, 2, &sel,
                [](int) { return false; },
                [&](int, struct stat* st) {
                    *st = makeStat(9, 6001, 4096);
                    return true;
                });
        assert(!ok);
    }

    {
        const int fds[] = {70};
        android::DmaBufSelection sel;
        bool ok = android::selectSingleBackingDmaBufFd(
                fds, 1, &sel,
                [](int fd) { return fd == 70; },
                [&](int, struct stat* st) {
                    *st = makeStat(9, 7001, 0);
                    return true;
                });
        assert(!ok);
    }

    {
        android::DmaBufSelection sel;
        assert(!android::selectSingleBackingDmaBufFd(nullptr, 1, &sel));
        const int fds[] = {80};
        assert(!android::selectSingleBackingDmaBufFd(fds, 0, &sel));
        assert(!android::selectSingleBackingDmaBufFd(fds, 1, nullptr));
    }
}

void testMdpDirectBlitMinigbmLayouts() {
    struct MinigbmCase {
        int32_t codedW;
        int32_t codedH;
        int32_t visW;
        int32_t visH;
    };
    const MinigbmCase cases[] = {
            {1920, 1088, 1920, 1080},
            {1280, 736, 1280, 720},
            {864, 480, 854, 480},
            {640, 384, 640, 360},
    };
    for (const MinigbmCase& c : cases) {
        const uint32_t alignedStride = (static_cast<uint32_t>(c.visW) + 63u) & ~63u;
        const uint32_t alignedHeight = (static_cast<uint32_t>(c.visH) + 15u) & ~15u;
        const size_t dstYBytes = static_cast<size_t>(alignedStride) * alignedHeight;
        const size_t dstUvBytes = static_cast<size_t>(alignedStride) * (alignedHeight / 2u);
        const size_t dstTotal = (dstYBytes + dstUvBytes + 4095u) & ~size_t{4095u};

        mdpdirect::BlitParams p = makeValidBlitParams(
                c.codedW, c.codedH, 0, 0, c.visW, c.visH, mdpdirect::OutputFormat::kNV12);
        p.dstStrideY = alignedStride;
        p.dstStrideUV = alignedStride;
        p.dstOffsetY = 0;
        p.dstOffsetC = dstYBytes;
        p.dstOffsetV = 0;
        p.dstDmaBufSize = dstTotal;

        mdpdirect::BlitPlan plan;
        assert(mdpdirect::ValidateParams(p));
        assert(mdpdirect::BuildBlitPlan(p, &plan));
        assertWriteFdOp(plan.ops[16], mdpdirect::kEngineMdpWrot0, mdpdirect::kWrotBaseAddrC,
                        p.dstFd, static_cast<uint32_t>(dstYBytes));
        assertWriteOp(plan.ops[23], mdpdirect::kEngineMdpWrot0, mdpdirect::kWrotStride,
                      alignedStride, 0xffffffffu);
        assertWriteOp(plan.ops[24], mdpdirect::kEngineMdpWrot0, mdpdirect::kWrotStrideC,
                      alignedStride, 0xffffffffu);
    }
}

void testLinearP010Conversion() {
    const int w = 5;
    const int h = 3;
    const size_t srcStrideY = 16;
    const size_t srcStrideUV = 16;
    const size_t uvOffset = srcStrideY * static_cast<size_t>(h);
    const size_t chromaRows = (static_cast<size_t>(h) + 1u) / 2u;
    std::vector<uint8_t> srcBuf(uvOffset + srcStrideUV * chromaRows, 0u);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const uint16_t val10 = static_cast<uint16_t>((y * 100 + x * 17 + 5) & 0x3ff);
            const uint16_t p010 = static_cast<uint16_t>(val10 << 6);
            srcBuf[static_cast<size_t>(y) * srcStrideY + static_cast<size_t>(x) * 2u] =
                    static_cast<uint8_t>(p010 & 0xffu);
            srcBuf[static_cast<size_t>(y) * srcStrideY + static_cast<size_t>(x) * 2u + 1u] =
                    static_cast<uint8_t>(p010 >> 8);
        }
    }
    const size_t chromaPairs = (static_cast<size_t>(w) + 1u) / 2u;
    for (size_t y = 0; y < chromaRows; ++y) {
        for (size_t p = 0; p < chromaPairs; ++p) {
            const uint16_t u10 = static_cast<uint16_t>((200 + y * 50 + p * 31) & 0x3ff);
            const uint16_t v10 = static_cast<uint16_t>((600 + y * 40 + p * 23) & 0x3ff);
            const uint16_t up = static_cast<uint16_t>(u10 << 6);
            const uint16_t vp = static_cast<uint16_t>(v10 << 6);
            const size_t off = uvOffset + y * srcStrideUV + p * 4u;
            srcBuf[off + 0u] = static_cast<uint8_t>(up & 0xffu);
            srcBuf[off + 1u] = static_cast<uint8_t>(up >> 8);
            srcBuf[off + 2u] = static_cast<uint8_t>(vp & 0xffu);
            srcBuf[off + 3u] = static_cast<uint8_t>(vp >> 8);
        }
    }

    android::LinearP010Image src{};
    src.y = srcBuf.data();
    src.uv = srcBuf.data() + uvOffset;
    src.strideY = srcStrideY;
    src.strideUV = srcStrideUV;
    src.bufferSize = srcBuf.size();

    std::vector<uint8_t> dstP010Y(12u * h, 0xaa);
    std::vector<uint8_t> dstP010UV(16u * chromaRows, 0x55);
    android::P010WritableImage p010Dst{};
    p010Dst.y = dstP010Y.data();
    p010Dst.uv = dstP010UV.data();
    p010Dst.strideY = 12u;
    p010Dst.strideUV = 16u;
    assert(android::copyLinearP010ToP010(src, p010Dst, w, h));
    for (int y = 0; y < h; ++y) {
        assert(std::memcmp(dstP010Y.data() + static_cast<size_t>(y) * 12u,
                           src.y + static_cast<size_t>(y) * srcStrideY,
                           static_cast<size_t>(w) * 2u) == 0);
    }
    for (size_t y = 0; y < chromaRows; ++y) {
        assert(std::memcmp(dstP010UV.data() + y * 16u,
                           src.uv + y * srcStrideUV, chromaPairs * 4u) == 0);
    }

    std::vector<uint8_t> nv12Y(8u * h, 0u);
    std::vector<uint8_t> nv12UV(8u * chromaRows, 0u);
    android::NV12WritableImage nv12Dst{};
    nv12Dst.y = nv12Y.data();
    nv12Dst.uv = nv12UV.data();
    nv12Dst.strideY = 8u;
    nv12Dst.strideUV = 8u;
    assert(android::convertLinearP010ToNV12(src, nv12Dst, w, h, false));
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const uint8_t expected =
                    srcBuf[static_cast<size_t>(y) * srcStrideY + static_cast<size_t>(x) * 2u + 1u];
            assert(nv12Y[static_cast<size_t>(y) * 8u + static_cast<size_t>(x)] == expected);
        }
    }
    for (size_t y = 0; y < chromaRows; ++y) {
        for (size_t p = 0; p < chromaPairs; ++p) {
            const size_t off = uvOffset + y * srcStrideUV + p * 4u;
            assert(nv12UV[y * 8u + p * 2u] == srcBuf[off + 1u]);
            assert(nv12UV[y * 8u + p * 2u + 1u] == srcBuf[off + 3u]);
        }
    }

    assert(android::convertLinearP010ToNV12(src, nv12Dst, w, h, true));
    for (size_t y = 0; y < chromaRows; ++y) {
        for (size_t p = 0; p < chromaPairs; ++p) {
            const size_t off = uvOffset + y * srcStrideUV + p * 4u;
            assert(nv12UV[y * 8u + p * 2u] == srcBuf[off + 3u]);
            assert(nv12UV[y * 8u + p * 2u + 1u] == srcBuf[off + 1u]);
        }
    }

    std::vector<uint8_t> i420Y(8u * h, 0u);
    std::vector<uint8_t> i420U(4u * chromaRows, 0u);
    std::vector<uint8_t> i420V(4u * chromaRows, 0u);
    assert(android::convertLinearP010ToI420(src, i420Y.data(), 8u, i420U.data(), 4u,
                                            i420V.data(), 4u, w, h));
    for (size_t y = 0; y < chromaRows; ++y) {
        for (size_t p = 0; p < chromaPairs; ++p) {
            const size_t off = uvOffset + y * srcStrideUV + p * 4u;
            assert(i420U[y * 4u + p] == srcBuf[off + 1u]);
            assert(i420V[y * 4u + p] == srcBuf[off + 3u]);
        }
    }

    android::LinearP010Image truncated = src;
    truncated.bufferSize = uvOffset + srcStrideUV;
    assert(!android::copyLinearP010ToP010(truncated, p010Dst, w, h));
    assert(!android::convertLinearP010ToNV12(truncated, nv12Dst, w, h, false));

    android::LinearP010Image overlapping = src;
    overlapping.uv = src.y + srcStrideY;
    assert(!android::copyLinearP010ToP010(overlapping, p010Dst, w, h));

    android::P010WritableImage shortDst = p010Dst;
    shortDst.strideY = static_cast<size_t>(w) * 2u - 1u;
    assert(!android::copyLinearP010ToP010(src, shortDst, w, h));
}

void testDecoderPolicyAndTrackers() {
    assert(android::classifyDecoderEvent(android::kV4l2EventSourceChange,
                                         android::kV4l2EventSrcChResolution) ==
           android::DecoderEventAction::kResolutionChange);
    assert(android::classifyDecoderEvent(android::kV4l2EventSourceChange, 0u) ==
           android::DecoderEventAction::kNone);
    assert(android::classifyDecoderEvent(android::kV4l2EventMtkVdecError, 0u) ==
           android::DecoderEventAction::kFatalError);
    assert(android::classifyDecoderEvent(99u, 0u) == android::DecoderEventAction::kNone);

    android::MdpFallbackTracker mdp;
    assert(!mdp.isDisabled());
    assert(!mdp.recordPrimaryFailure());
    assert(!mdp.isDisabled());
    assert(!mdp.recordPrimaryFailure());
    mdp.recordSuccess();
    assert(!mdp.recordPrimaryFailure());
    assert(!mdp.recordPrimaryFailure());
    assert(mdp.recordPrimaryFailure());
    assert(mdp.isDisabled());
    assert(!mdp.recordPrimaryFailure());
    mdp.resetForResolutionChange();
    assert(!mdp.isDisabled());

    android::MdpFallbackTracker recov;
    assert(recov.shouldTryPrimary());
    for (uint32_t i = 0; i + 1u < android::MdpFallbackTracker::kMaxConsecutiveFailures; ++i) {
        assert(!recov.recordPrimaryFailure());
    }
    assert(recov.recordPrimaryFailure());
    assert(recov.isDisabled());
    assert(!recov.shouldTryPrimary());

    for (uint32_t i = 0; i + 1u < android::MdpFallbackTracker::kMdpRetryIntervalFrames; ++i) {
        recov.recordCpuFallbackFrame();
        assert(!recov.shouldTryPrimary());
        assert(recov.isDisabled());
    }
    recov.recordCpuFallbackFrame();
    assert(recov.shouldTryPrimary());
    assert(recov.isDisabled());

    assert(!recov.recordPrimaryFailure());
    assert(recov.isDisabled());
    assert(!recov.shouldTryPrimary());

    for (uint32_t i = 0; i < android::MdpFallbackTracker::kMdpRetryIntervalFrames; ++i) {
        recov.recordCpuFallbackFrame();
    }
    assert(recov.shouldTryPrimary());
    recov.recordSuccess();
    assert(!recov.isDisabled());
    assert(recov.shouldTryPrimary());
    assert(recov.consecutiveFailures == 0u);
    assert(recov.framesSinceDisabled == 0u);

    for (uint32_t i = 0; i + 1u < android::MdpFallbackTracker::kMaxConsecutiveFailures; ++i) {
        assert(!recov.recordPrimaryFailure());
    }
    assert(recov.recordPrimaryFailure());
    assert(recov.isDisabled());
    for (uint32_t i = 0; i < android::MdpFallbackTracker::kMdpRetryIntervalFrames; ++i) {
        recov.recordCpuFallbackFrame();
    }
    assert(recov.shouldTryPrimary());
    recov.resetForResolutionChange();
    assert(!recov.isDisabled());
    assert(recov.framesSinceDisabled == 0u);

    android::MdpFallbackTracker healthy;
    for (uint32_t i = 0; i < android::MdpFallbackTracker::kMdpRetryIntervalFrames * 2u; ++i) {
        healthy.recordCpuFallbackFrame();
    }
    assert(!healthy.isDisabled());
    assert(healthy.shouldTryPrimary());
    assert(healthy.framesSinceDisabled == 0u);

    assert(android::kEncoderDefaultMinQp == 10);
    assert(android::kEncoderDefaultMaxQp == 51);

    android::CaptureErrorTracker errs;
    for (uint32_t i = 0; i + 1u < android::CaptureErrorTracker::kMaxConsecutiveErrors; ++i) {
        assert(!errs.recordError());
    }
    errs.recordGoodFrame();
    for (uint32_t i = 0; i + 1u < android::CaptureErrorTracker::kMaxConsecutiveErrors; ++i) {
        assert(!errs.recordError());
    }
    assert(errs.recordError());
    errs.reset();
    assert(!errs.recordError());
}

enum class MdpProbeOutcome {
    kSuccess,
    kPrimaryFailed,
    kFenceBusy,
    kNoGraphicBlock,
};

struct MdpSimulationResult {
    uint32_t probes = 0u;
    uint32_t maxConsecutiveErrors = 0u;
    bool fatalError = false;
    uint32_t framesRun = 0u;
};

MdpSimulationResult simulateMdpDetileFrames(android::MdpFallbackTracker* mdp,
                                            bool haveMdpConverter, MdpProbeOutcome outcome,
                                            uint32_t frames) {
    MdpSimulationResult result;
    android::CaptureErrorTracker errors;

    for (uint32_t i = 0u; i < frames; ++i) {
        ++result.framesRun;

        const bool tryPrimary = haveMdpConverter && mdp->shouldTryPrimary();
        if (tryPrimary) {
            mdp->recordPrimaryAttempt();
            ++result.probes;
        }

        const bool fenceBusy = tryPrimary && outcome == MdpProbeOutcome::kFenceBusy;
        const bool primaryFailed = tryPrimary && outcome == MdpProbeOutcome::kPrimaryFailed;
        bool detiled = tryPrimary && outcome == MdpProbeOutcome::kSuccess;

        if (detiled) {
            mdp->recordSuccess();
        } else if (!fenceBusy) {
            if (primaryFailed) {
                mdp->recordPrimaryFailure();
            } else if (!tryPrimary) {
                mdp->recordCpuFallbackFrame();
            }
            detiled = true;
        }

        if (fenceBusy) {
            if (errors.recordError()) {
                result.fatalError = true;
            }
            result.maxConsecutiveErrors =
                    std::max(result.maxConsecutiveErrors, errors.consecutiveErrors);
            if (result.fatalError) {
                return result;
            }
        } else {
            assert(detiled);
            errors.recordGoodFrame();
        }
    }

    return result;
}

void testMdpRetryProbeBackoff() {
    const uint32_t interval = android::MdpFallbackTracker::kMdpRetryIntervalFrames;
    const uint32_t probeCycle = interval + 1u;
    const uint32_t simulatedFrames = probeCycle * 3u + 7u;

    const MdpProbeOutcome unresolvedOutcomes[] = {
            MdpProbeOutcome::kFenceBusy,
            MdpProbeOutcome::kNoGraphicBlock,
    };

    for (MdpProbeOutcome outcome : unresolvedOutcomes) {
        android::MdpFallbackTracker mdp;
        for (uint32_t i = 0u; i + 1u < android::MdpFallbackTracker::kMaxConsecutiveFailures; ++i) {
            assert(!mdp.recordPrimaryFailure());
        }
        assert(mdp.recordPrimaryFailure());
        assert(mdp.isDisabled());
        assert(!mdp.shouldTryPrimary());
        assert(mdp.framesSinceDisabled == 0u);

        const MdpSimulationResult result =
                simulateMdpDetileFrames(&mdp, true, outcome, simulatedFrames);

        assert(!result.fatalError);
        assert(result.framesRun == simulatedFrames);
        assert(result.probes == 3u);
        assert(mdp.isDisabled());
        assert(mdp.framesSinceDisabled < interval);
        assert(!mdp.shouldTryPrimary());
        assert(result.maxConsecutiveErrors <= 1u);
        assert(result.maxConsecutiveErrors < android::CaptureErrorTracker::kMaxConsecutiveErrors);
    }

    {
        android::MdpFallbackTracker mdp;
        for (uint32_t i = 0u; i + 1u < android::MdpFallbackTracker::kMaxConsecutiveFailures; ++i) {
            assert(!mdp.recordPrimaryFailure());
        }
        assert(mdp.recordPrimaryFailure());
        assert(mdp.isDisabled());

        for (uint32_t i = 0u; i < interval; ++i) {
            mdp.recordCpuFallbackFrame();
        }
        assert(mdp.shouldTryPrimary());

        mdp.recordPrimaryAttempt();
        assert(mdp.isDisabled());
        assert(mdp.framesSinceDisabled == 0u);
        assert(!mdp.shouldTryPrimary());

        for (uint32_t i = 0u; i + 1u < interval; ++i) {
            mdp.recordCpuFallbackFrame();
            assert(!mdp.shouldTryPrimary());
        }
        mdp.recordCpuFallbackFrame();
        assert(mdp.shouldTryPrimary());
        assert(mdp.isDisabled());
    }

    {
        android::MdpFallbackTracker mdp;
        for (uint32_t i = 0u; i + 1u < android::MdpFallbackTracker::kMaxConsecutiveFailures; ++i) {
            assert(!mdp.recordPrimaryFailure());
        }
        assert(mdp.recordPrimaryFailure());
        assert(mdp.isDisabled());

        const MdpSimulationResult recovered = simulateMdpDetileFrames(
                &mdp, true, MdpProbeOutcome::kSuccess, simulatedFrames);
        assert(!recovered.fatalError);
        assert(recovered.probes == simulatedFrames - interval);
        assert(!mdp.isDisabled());
        assert(mdp.consecutiveFailures == 0u);
        assert(mdp.framesSinceDisabled == 0u);
    }

    {
        android::MdpFallbackTracker mdp;
        const MdpSimulationResult noConverter = simulateMdpDetileFrames(
                &mdp, false, MdpProbeOutcome::kNoGraphicBlock, simulatedFrames);
        assert(noConverter.probes == 0u);
        assert(!noConverter.fatalError);
        assert(!mdp.isDisabled());
        assert(mdp.framesSinceDisabled == 0u);
    }
}

void testEncodeInputLayoutClamping() {
    const size_t tight1240x1080Size = 1280u * 1080u * 3u / 2u;
    android::EncodePlaneSubmit p0{};
    assert(android::computeEncodePlaneSubmit(0u, 1280u * 1088u, 1280u * 1088u, 1280u * 1080u,
                                             tight1240x1080Size, &p0));
    assert(p0.dataOffset == 0u);
    assert(p0.length == 1280u * 1088u);
    assert(p0.bytesUsed == 1280u * 1088u);

    android::EncodePlaneSubmit p1{};
    assert(android::computeEncodePlaneSubmit(1280u * 1080u, 1280u * 544u, 1280u * 544u,
                                             1280u * 540u, tight1240x1080Size, &p1));
    assert(p1.dataOffset == 1280u * 1080u);
    assert(p1.length == tight1240x1080Size);
    assert(p1.bytesUsed == tight1240x1080Size);

    android::EncodePlaneSubmit bad{};
    assert(!android::computeEncodePlaneSubmit(1280u * 1080u, 1280u * 544u, 1280u * 544u,
                                              1280u * 540u, tight1240x1080Size - 1u, &bad));
    assert(!android::computeEncodePlaneSubmit(0u, 1280u * 1088u * 3u / 2u,
                                              1280u * 1088u * 3u / 2u, tight1240x1080Size,
                                              tight1240x1080Size, &bad));
}

void testDvfsColorDescCacheFlagsAndPoolSizing() {
    static_assert(sizeof(android::MtkColorDesc) == 68u);
    static_assert(offsetof(android::MtkColorDesc, isHdr) == 60u);
    static_assert(offsetof(android::MtkColorDesc, fullRange) == 64u);

    auto dvfsDefault = android::computeDecoderDvfsControls(0.0f, 0);
    assert(dvfsDefault.operatingRate == 0 && dvfsDefault.realTimePriority == 0);
    auto dvfs60 = android::computeDecoderDvfsControls(59.94f, 0);
    assert(dvfs60.operatingRate == 60 && dvfs60.realTimePriority == 0);
    auto dvfsBg = android::computeDecoderDvfsControls(120.0f, -1);
    assert(dvfsBg.operatingRate == 120 && dvfsBg.realTimePriority == -1);
    auto dvfsClamp = android::computeDecoderDvfsControls(32767.0f, 5);
    assert(dvfsClamp.operatingRate == 4096 && dvfsClamp.realTimePriority == 0);
    auto dvfsNan = android::computeDecoderDvfsControls(std::nanf(""), -3);
    assert(dvfsNan.operatingRate == 0 && dvfsNan.realTimePriority == -1);

    assert(android::computeEncoderOperatingRate(30u, 0.0f) == 30u);
    assert(android::computeEncoderOperatingRate(30u, 120.0f) == 120u);
    assert(android::computeEncoderOperatingRate(60u, 24.0f) == 60u);
    assert(android::computeEncoderOperatingRate(30u, 9999.0f) == 2048u);
    assert(android::shouldEnableEncoderHighQuality(30u));
    assert(android::shouldEnableEncoderHighQuality(60u));
    assert(!android::shouldEnableEncoderHighQuality(61u));

    assert(android::computeDecoderOutputBufferCount(2u, 25u, false) == 9u);
    assert(android::computeDecoderOutputBufferCount(1u, 25u, false) == 8u);
    assert(android::computeDecoderOutputBufferCount(16u, 25u, false) == 23u);
    assert(android::computeDecoderOutputBufferCount(2u, 25u, true) == 5u);
    assert(android::computeDecoderOutputBufferCount(0u, 25u, true) == 8u);
    assert(android::computeDecoderOutputBufferCount(0u, 25u, false) == 25u);

    const uint32_t capFlags = android::computeCaptureQueueDmaBufFlags(false);
    assert((capFlags & android::kV4l2BufFlagNoCacheClean) != 0u);
    assert((capFlags & android::kV4l2BufFlagNoCacheInvalidate) != 0u);
    assert(android::computeCaptureQueueDmaBufFlags(true) == 0u);
    assert(android::computeEncodeInputDmaBufFlags(false) == android::kV4l2BufFlagNoCacheClean);
    assert(android::computeEncodeInputDmaBufFlags(true) == 0u);

    android::MtkColorDesc empty{};
    assert(!android::hasValidIsoColorDesc(empty));
    android::MtkColorDesc unspec{};
    unspec.colorPrimaries = 2u;
    unspec.transformCharacter = 2u;
    unspec.matrixCoeffs = 2u;
    assert(!android::hasValidIsoColorDesc(unspec));

    android::MtkColorDesc fullRangeOnly{};
    fullRangeOnly.colorPrimaries = 2u;
    fullRangeOnly.transformCharacter = 2u;
    fullRangeOnly.matrixCoeffs = 2u;
    fullRangeOnly.fullRange = 1u;
    assert(android::hasValidIsoColorDesc(fullRangeOnly));

    android::MtkColorDesc defaults{};
    defaults.colorPrimaries = 1u;
    defaults.transformCharacter = 1u;
    defaults.matrixCoeffs = 1u;
    defaults.fullRange = 0u;

    android::MtkColorDesc partial{};
    partial.colorPrimaries = 9u;
    partial.transformCharacter = 16u;
    partial.matrixCoeffs = 2u;
    partial.fullRange = 1u;
    assert(android::hasValidIsoColorDesc(partial));
    android::mergeMtkColorDescDefaults(defaults, &partial);
    assert(partial.colorPrimaries == 9u);
    assert(partial.transformCharacter == 16u);
    assert(partial.matrixCoeffs == 1u);
    assert(partial.fullRange == 1u);
}

void testMdpZeroCopyValidation() {
    const int width = 768;
    const int height = 1024;
    const size_t yBytes = static_cast<size_t>(width) * height;
    const size_t uvBytes = static_cast<size_t>(width) * (height / 2);

    android::TiledMM21Image src{};
    src.strideY = width;
    src.strideUV = width;
    src.dmaBufFd = 42;
    src.dmaBufSize = yBytes + uvBytes;

    android::NV12WritableImage dst{};
    dst.dmaBufFd = 43;
    dst.strideY = width;
    dst.strideUV = width;
    dst.strideV = width;
    dst.offsetY = 0;
    dst.offsetUV = yBytes;
    dst.offsetV = yBytes + 1;
    dst.sizeY = yBytes;
    dst.sizeUV = uvBytes;
    dst.sizeV = uvBytes - 1;
    dst.dmaBufSize = yBytes + uvBytes;
    dst.chromaStep = 2;

    android::ValidatedMdpMM21Layout layout{};
    assert(android::validateMdpMM21ToNV12Args(src, dst, width, height, false, &layout));
    assert(layout.yBytes == yBytes && layout.uvBytes == uvBytes);
    assert(layout.dstFormat == mdpdirect::OutputFormat::kNV12);
    assert(layout.dstOffsetC == yBytes);

    assert(android::validateMdpMM21ToNV12Args(src, dst, width, height, true, &layout));

    android::TiledMM21Image halfNull = src;
    uint8_t dummy[16] = {};
    halfNull.y = dummy;
    assert(!android::validateMdpMM21ToNV12Args(halfNull, dst, width, height, false, &layout));
    assert(!android::validateMdpMM21ToNV12Args(halfNull, dst, width, height, true, &layout));

    std::vector<uint8_t> mapped(yBytes + uvBytes, 0);
    android::TiledMM21Image mappedSrc = src;
    mappedSrc.y = mapped.data();
    mappedSrc.uv = mapped.data() + yBytes;
    assert(android::validateMdpMM21ToNV12Args(mappedSrc, dst, width, height, false, &layout));

    mappedSrc.uv = mapped.data() + yBytes - 16;
    assert(!android::validateMdpMM21ToNV12Args(mappedSrc, dst, width, height, false, &layout));

    android::TiledMM21Image paddedSrc = src;
    paddedSrc.strideY = width + 16;
    paddedSrc.strideUV = width + 16;
    paddedSrc.dmaBufSize = static_cast<size_t>(width + 16) * height * 3 / 2;
    assert(!android::validateMdpMM21ToNV12Args(paddedSrc, dst, width, height, false, &layout));
    assert(android::validateMdpMM21ToNV12Args(paddedSrc, dst, width, height, true, &layout));
}

}

int main() {
    testCompatLayer();
    testVideoPixelFormat();
    testMdpReplayStateMachine();
    testKeyFrameConfig();
    testVideoFramePoolSurfaceSwitch();
    testMdpDirectBlitFormatsAndExactOps();
    testMdpDirectBlitResolutionsAndCropping();
    testMdpDirectBlitValidationRejectsBadInputs();
    testMdpDirectBlitIovaCacheTracker();
    testSingleBackingDmaBufSelection();
    testMdpDirectBlitMinigbmLayouts();
    testLinearP010Conversion();
    testDecoderPolicyAndTrackers();
    testMdpRetryProbeBackoff();
    testEncodeInputLayoutClamping();
    testDvfsColorDescCacheFlagsAndPoolSizing();
    testMdpZeroCopyValidation();
    return 0;
}
