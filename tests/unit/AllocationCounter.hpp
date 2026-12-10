#pragma once
// 시험용 할당 감시 — 전역 operator new/delete 를 바꿔 "감시 중인 스레드" 의 할당 · 해제를 센다.
// 오디오 콜백 (render) 안에서 할당이 0 회임을 확인하는 데 쓴다 (docs/REALTIME-SAFETY.md).
#include <cstdint>
#include <thread>

namespace alloccount {

// 이 스레드의 감시를 켜고 끈다 (스코프)
struct Scope {
    Scope();
    ~Scope();
    [[nodiscard]] std::uint64_t allocations() const;
    [[nodiscard]] std::uint64_t deallocations() const;
};

// 특정 스레드가 아닌 모든 스레드의 할당을 센다 (백엔드 스레드 감시용)
void watchOtherThreads(std::thread::id except);
void stopWatchingOtherThreads();
[[nodiscard]] std::uint64_t otherThreadAllocations();

} // namespace alloccount
