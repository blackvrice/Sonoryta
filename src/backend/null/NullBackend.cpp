// Null 백엔드 — 장치 없이 실제 시간 속도로 렌더 콜백을 부른다 (서버 · CI · 헤드리스). 출력은 버린다.
// 실제 장치와 같은 스레드 · 주기 · 명령 처리 경로를 거치므로 엔진의 실시간 동작을 장치 없이 시험할 수 있다.
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>

#include <axiontela/threading/Thread.hpp>

#include "backend/Backends.hpp"

namespace sonoryta::detail {
namespace {

class NullBackend final : public AudioBackend {
public:
    ~NullBackend() override { close(); }

    BackendKind kind() const noexcept override { return BackendKind::Null; }
    std::string_view name() const noexcept override { return "Null"; }
    BackendCapabilities capabilities() const noexcept override { return {}; }
    Result<std::vector<DeviceInfo>> outputDevices() override {
        return std::vector<DeviceInfo>{{"null", "Null output", true, 0, 0}};
    }

    Result<StreamFormat> open(const StreamRequest& r, RenderCallback cb, void* user) override {
        close();
        if (cb == nullptr || r.channels == 0 || r.sampleRate == 0) {
            return makeError(ErrorCode::InvalidArgument, "Null backend: bad stream request");
        }
        m_cb = cb;
        m_user = user;
        m_format.sampleRate = r.sampleRate;
        m_format.channels = r.channels;
        m_format.periodFrames = r.bufferFrames == 0 ? 256 : r.bufferFrames;
        m_format.bufferFrames = m_format.periodFrames;
        m_format.deviceName = "Null output";
        m_buffer.assign(static_cast<usize>(m_format.periodFrames) * r.channels, 0.f);
        return m_format;
    }

    Result<void> start() override {
        if (m_cb == nullptr) {
            return makeError(ErrorCode::InvalidArgument, "Null backend: not open");
        }
        if (m_running.exchange(true)) {
            return {};
        }
        m_thread = std::thread([this] { loop(); });
        return {};
    }

    void stop() noexcept override {
        m_running = false;
        if (m_thread.joinable()) {
            m_thread.join();
        }
    }

    void close() noexcept override {
        stop();
        m_cb = nullptr;
    }

private:
    void loop() {
        (void)axiontela::threading::setCurrentThreadName("sonoryta-null");
        using clock = std::chrono::steady_clock;
        const auto period = std::chrono::duration_cast<clock::duration>(
            std::chrono::duration<double>(static_cast<double>(m_format.periodFrames) / m_format.sampleRate));
        auto next = clock::now();
        while (m_running.load(std::memory_order_acquire)) {
            m_cb(m_user, m_buffer.data(), m_format.periodFrames);
            next += period;
            const auto now = clock::now();
            if (next < now - period * 4) {
                next = now; // 너무 밀렸다 (디버거 · 부하) — 따라잡지 않고 다시 맞춘다
            }
            std::this_thread::sleep_until(next);
        }
    }

    RenderCallback m_cb = nullptr;
    void* m_user = nullptr;
    StreamFormat m_format;
    std::vector<f32> m_buffer;
    std::atomic<bool> m_running{false};
    std::thread m_thread;
};

} // namespace

std::unique_ptr<AudioBackend> makeNullBackend() {
    return std::make_unique<NullBackend>();
}

} // namespace sonoryta::detail
