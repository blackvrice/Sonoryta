# 패키지 소비자 시험 — 설치된 (또는 압축을 푼) Sonoryta 패키지만으로 빌드한다. 소스 트리를 보지 않는다.
#   cmake -S tests/consumer -B build/consumer -DCMAKE_PREFIX_PATH=<package dir>
cmake_minimum_required(VERSION 3.28)
project(SonorytaConsumer LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
if(MSVC)
    add_compile_options(/utf-8)
endif()

find_package(Sonoryta 0.2 CONFIG REQUIRED COMPONENTS DSP Core Audio)
message(STATUS "Sonoryta ${Sonoryta_VERSION} (${Sonoryta_LIBRARY_TYPE}, commit ${Sonoryta_GIT_COMMIT}) — Axiontela ${Axiontela_VERSION}")

add_executable(consumer main.cpp)
target_link_libraries(consumer PRIVATE Sonoryta::Audio)

# Core 만 쓰는 소비자
add_executable(consumer_core core_only.cpp)
target_link_libraries(consumer_core PRIVATE Sonoryta::Core)

# DSP 만 쓰는 소비자 — Axiontela 헤더 없이 컴파일되어야 한다
add_executable(consumer_dsp dsp_only.cpp)
target_link_libraries(consumer_dsp PRIVATE Sonoryta::DSP)

enable_testing()
add_test(NAME consumer COMMAND consumer)
add_test(NAME consumer_core COMMAND consumer_core)
add_test(NAME consumer_dsp COMMAND consumer_dsp)
