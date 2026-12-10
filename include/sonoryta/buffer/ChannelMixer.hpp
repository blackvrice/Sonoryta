#pragma once
// 채널 믹스 · 매핑 (Sonoryta::Core). 입력 배치 → 출력 배치의 이득 행렬.
//
// 규칙 (위치가 있는 배치):
//   - 같은 스피커는 1:1.
//   - 모노 → 여럿: 앞 왼쪽 · 오른쪽 (없으면 가운데) 에 1.0 (Sandbox 믹서와 같은 관례 — 가운데 패닝이 단위 이득).
//   - 여럿 → 스테레오 (ITU-R BS.775 식 다운믹스): 가운데 → L·R 각 −3 dB, 뒤 · 옆 → 같은 쪽 −3 dB, LFE 는 버린다.
//   - 여럿 → 모노: 스테레오 다운믹스의 평균.
//   - 위치 없는 (사용자 정의) 배치: 채널 번호대로 1:1, 남는 출력은 0.
// apply 는 실시간 안전 (할당 없음). 생성은 할당한다.

#include <vector>

#include <sonoryta/format/AudioFormat.hpp>

namespace sonoryta {

class ChannelMatrix {
public:
    ChannelMatrix() = default;
    [[nodiscard]] static Result<ChannelMatrix> create(ChannelLayout from, ChannelLayout to);
    // 직접 지정 (gains: outputs × inputs, 행 = 출력)
    [[nodiscard]] static Result<ChannelMatrix> custom(u16 inputs, u16 outputs, std::vector<f32> gains);

    [[nodiscard]] u16 inputs() const noexcept { return m_in; }
    [[nodiscard]] u16 outputs() const noexcept { return m_out; }
    [[nodiscard]] f32 gain(u16 out, u16 in) const noexcept { return m_gains[static_cast<usize>(out) * m_in + in]; }
    [[nodiscard]] bool isIdentity() const noexcept;

    // in: frames × inputs (엇갈림), out: frames × outputs. in 과 out 은 겹치면 안 된다
    void apply(const f32* in, f32* out, u32 frames) const noexcept;

private:
    u16 m_in = 0;
    u16 m_out = 0;
    std::vector<f32> m_gains;
};

} // namespace sonoryta
