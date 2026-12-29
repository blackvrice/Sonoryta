add_library(sonoryta_doctest_main STATIC main.cpp)
target_include_directories(sonoryta_doctest_main SYSTEM PUBLIC third_party)
target_compile_definitions(sonoryta_doctest_main PUBLIC DOCTEST_CONFIG_USE_STD_HEADERS)
target_compile_features(sonoryta_doctest_main PUBLIC cxx_std_23)

# DSP 시험은 Sonoryta::DSP 만 링크한다 — Axiontela 없이 쓸 수 있음을 빌드가 확인한다
add_executable(sonoryta_dsp_tests
    unit/test_dsp_fft.cpp
    unit/test_dsp_filter.cpp
    unit/test_dsp_misc.cpp
    unit/test_v0_3.cpp)
target_link_libraries(sonoryta_dsp_tests PRIVATE Sonoryta::DSP sonoryta_doctest_main sonoryta_warnings)
add_test(NAME sonoryta_dsp_tests COMMAND sonoryta_dsp_tests)

add_executable(sonoryta_core_tests
    unit/test_format.cpp
    unit/test_buffer.cpp
    unit/test_wav.cpp)
target_link_libraries(sonoryta_core_tests PRIVATE Sonoryta::Core Sonoryta::DSP sonoryta_doctest_main sonoryta_warnings)
add_test(NAME sonoryta_core_tests COMMAND sonoryta_core_tests)

# 엔진 시험 — 할당 감시 (전역 operator new 를 바꾼다) 때문에 따로 실행 파일
add_executable(sonoryta_engine_tests
    unit/AllocationCounter.cpp
    unit/test_engine.cpp
    unit/test_spatial.cpp
    unit/test_streaming.cpp
    realtime/test_realtime.cpp)
target_include_directories(sonoryta_engine_tests PRIVATE unit)
target_link_libraries(sonoryta_engine_tests PRIVATE Sonoryta::Audio sonoryta_doctest_main sonoryta_warnings)
add_test(NAME sonoryta_engine_tests COMMAND sonoryta_engine_tests)

# 실제 장치 시험 — 장치가 없는 CI 에서는 빠진다 (ctest -L device)
if(WIN32 AND SONORYTA_WASAPI)
    add_executable(sonoryta_device_tests device/test_wasapi.cpp)
    target_link_libraries(sonoryta_device_tests PRIVATE Sonoryta::Audio sonoryta_doctest_main sonoryta_warnings)
    add_test(NAME sonoryta_device_tests COMMAND sonoryta_device_tests)
    set_tests_properties(sonoryta_device_tests PROPERTIES LABELS device)
endif()

# 코덱 퍼징 (결정적 무작위 변형 — 리브퍼저 없이도 돈다)
add_executable(sonoryta_wav_fuzz fuzz/wav_fuzz.cpp)
target_link_libraries(sonoryta_wav_fuzz PRIVATE Sonoryta::Core sonoryta_warnings)
add_test(NAME sonoryta_wav_fuzz COMMAND sonoryta_wav_fuzz 20000)
set_tests_properties(sonoryta_wav_fuzz PROPERTIES LABELS fuzz)
