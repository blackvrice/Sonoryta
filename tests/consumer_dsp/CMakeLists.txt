# DSP 단독 소비자 검증 — Axiontela 를 찾거나 다운로드하지 않고 Sonoryta::DSP 만 소비한다.
cmake_minimum_required(VERSION 3.28)
project(SonorytaDspOnlyConsumer LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
if(MSVC)
    add_compile_options(/utf-8)
endif()

# Axiontela 자동 해석을 명시적으로 차단해도 DSP 단독 소비는 성공해야 한다
set(SONORYTA_RESOLVE_AXIONTELA OFF)
find_package(Sonoryta 0.2 CONFIG REQUIRED COMPONENTS DSP)
if(TARGET Axiontela::Base)
    message(FATAL_ERROR "DSP-only consumer unexpectedly loaded Axiontela::Base")
endif()

add_executable(consumer_dsp_standalone ../consumer/dsp_only.cpp)
target_link_libraries(consumer_dsp_standalone PRIVATE Sonoryta::DSP)

enable_testing()
add_test(NAME consumer_dsp_standalone COMMAND consumer_dsp_standalone)
