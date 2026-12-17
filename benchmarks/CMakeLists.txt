# 성능 측정 — Release (또는 RelWithDebInfo) 로 빌드해 실행한다. 결과는 docs/BENCHMARKS.md 에 측정값 그대로.
#   build.cmd --build --preset windows-msvc-release --target sonoryta_bench_mixer sonoryta_bench_dsp
add_executable(sonoryta_bench_mixer bench_mixer.cpp BenchCommon.hpp)
target_link_libraries(sonoryta_bench_mixer PRIVATE Sonoryta::Audio sonoryta_warnings)
add_executable(sonoryta_bench_dsp bench_dsp.cpp BenchCommon.hpp)
target_link_libraries(sonoryta_bench_dsp PRIVATE Sonoryta::DSP sonoryta_warnings)
add_executable(sonoryta_bench_streaming bench_streaming.cpp BenchCommon.hpp)
target_link_libraries(sonoryta_bench_streaming PRIVATE Sonoryta::Audio sonoryta_warnings)
