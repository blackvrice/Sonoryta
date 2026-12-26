cmake_minimum_required(VERSION 3.28)
project(Sonoryta VERSION 0.2.0 DESCRIPTION "Cross-platform real-time audio SDK" LANGUAGES CXX)

# Sonoryta — 독립 C++23 오디오 SDK. docs/ARCHITECTURE.md
#
# 타깃 (실제로 따로 쓸 수 있는 것만):
#   Sonoryta::DSP    표준 라이브러리만 쓰는 신호 처리 (FFT · 필터 · 발진기 · 리샘플러 · 다이내믹스 · 레벨)
#   Sonoryta::Core   형식 · 버퍼 · 표본 변환 · 채널 믹스 · 링 버퍼 · WAV 코덱 · 코덱 레지스트리 (Axiontela Base · IO)
#   Sonoryta::Audio  엔진 · 믹서 · 버스 · 소스 · 공간 음향 · 백엔드 (Null · Offline · WASAPI)
#
# Axiontela 는 필수 의존성 — cmake/AxiontelaDependency.cmake (PACKAGE 기본 · SYSTEM · SOURCE).

set(SONORYTA_IS_TOP_LEVEL ${PROJECT_IS_TOP_LEVEL})
option(SONORYTA_BUILD_TESTS "Build Sonoryta tests" ${SONORYTA_IS_TOP_LEVEL})
option(SONORYTA_BUILD_EXAMPLES "Build Sonoryta examples" ${SONORYTA_IS_TOP_LEVEL})
option(SONORYTA_BUILD_BENCHMARKS "Build Sonoryta benchmarks" ${SONORYTA_IS_TOP_LEVEL})
option(SONORYTA_INSTALL "Generate install rules" ON)
option(SONORYTA_WARNINGS_AS_ERRORS "Treat warnings as errors" OFF)
option(SONORYTA_ENABLE_SANITIZERS "ASan (+UBSan on GCC/Clang)" OFF)
option(SONORYTA_ENABLE_TSAN "ThreadSanitizer (GCC/Clang)" OFF)
option(SONORYTA_WASAPI "Build the WASAPI backend (Windows)" ${WIN32})
if(UNIX AND NOT APPLE)
    set(_sonoryta_linux ON)
else()
    set(_sonoryta_linux OFF)
endif()
option(SONORYTA_ALSA "Build the ALSA backend (Linux)" ${_sonoryta_linux})
option(SONORYTA_PULSEAUDIO "Build the PulseAudio backend (Linux)" ${_sonoryta_linux})
option(SONORYTA_COREAUDIO "Build the CoreAudio backend (macOS)" ${APPLE})
set(SONORYTA_AXIONTELA_MODE "PACKAGE" CACHE STRING "Axiontela dependency mode: PACKAGE | SYSTEM | SOURCE")
set(SONORYTA_AXIONTELA_SOURCE_DIR "${PROJECT_SOURCE_DIR}/../Axiontela" CACHE PATH "Axiontela checkout (SOURCE mode)")

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
include(cmake/SonorytaCompilerSettings.cmake)
include(cmake/AxiontelaDependency.cmake)

find_package(Threads REQUIRED)
axiontela_dependency(
    MODE ${SONORYTA_AXIONTELA_MODE}
    LOCKFILE "${PROJECT_SOURCE_DIR}/axiontela.lock.json"
    SOURCE_DIR "${SONORYTA_AXIONTELA_SOURCE_DIR}"
    COMPONENTS Base Diagnostics IO Math Memory Collections Threading)

# --- 버전 헤더 ---------------------------------------------------------------
set(SONORYTA_GENERATED_INCLUDE_DIR "${PROJECT_BINARY_DIR}/generated/include")
if(NOT DEFINED SONORYTA_GIT_COMMIT)
    find_package(Git QUIET)
    set(SONORYTA_GIT_COMMIT "unknown")
    if(GIT_FOUND AND EXISTS "${PROJECT_SOURCE_DIR}/.git")
        execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse HEAD WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
            OUTPUT_VARIABLE SONORYTA_GIT_COMMIT OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
        if(NOT SONORYTA_GIT_COMMIT)
            set(SONORYTA_GIT_COMMIT "unknown")
        endif()
    endif()
endif()
configure_file(cmake/Version.hpp.in "${SONORYTA_GENERATED_INCLUDE_DIR}/sonoryta/core/Version.hpp" @ONLY)

# --- DSP (표준 라이브러리만) ----------------------------------------------------
add_library(SonorytaDSP
    src/dsp/Biquad.cpp
    src/dsp/Denormal.cpp
    src/dsp/Dynamics.cpp
    src/dsp/Fft.cpp
    src/dsp/Oscillator.cpp
    src/dsp/Resampler.cpp
    src/dsp/Simd.cpp
    src/dsp/Window.cpp)
add_library(Sonoryta::DSP ALIAS SonorytaDSP)
set_target_properties(SonorytaDSP PROPERTIES EXPORT_NAME DSP OUTPUT_NAME SonorytaDSP)
if(NOT MSVC)
    # 스칼라 · SIMD 결과가 비트까지 같아야 한다. FMA 가 기본인 CPU (ARM64) 에서는 컴파일러가 a + b * c 를 FMA 로 묶어
    # 스칼라만 한 번 반올림하므로 끈다
    set_source_files_properties(src/dsp/Simd.cpp PROPERTIES COMPILE_OPTIONS -ffp-contract=off)
endif()

# --- Core (형식 · 버퍼 · 코덱) ----------------------------------------------------
add_library(SonorytaCore
    src/core/Version.cpp
    src/format/AudioFormat.cpp
    src/buffer/AudioBuffer.cpp
    src/buffer/AudioRingBuffer.cpp
    src/buffer/ChannelMixer.cpp
    src/buffer/SampleConvert.cpp
    src/codec/CodecRegistry.cpp
    src/codec/WavDecoder.cpp
    src/codec/WavEncoder.cpp)
add_library(Sonoryta::Core ALIAS SonorytaCore)
set_target_properties(SonorytaCore PROPERTIES EXPORT_NAME Core OUTPUT_NAME SonorytaCore)
target_link_libraries(SonorytaCore PUBLIC Axiontela::Base PRIVATE Axiontela::IO)

# --- Audio (엔진 · 믹서 · 백엔드) -------------------------------------------------
add_library(SonorytaAudio
    src/engine/AudioEngine.cpp
    src/engine/Mixer.cpp
    src/engine/Spatial.cpp
    src/engine/Stats.cpp
    src/engine/StreamScheduler.cpp
    src/backend/Backend.cpp
    src/backend/null/NullBackend.cpp)
if(WIN32 AND SONORYTA_WASAPI)
    target_sources(SonorytaAudio PRIVATE src/backend/wasapi/WasapiBackend.cpp)
    target_compile_definitions(SonorytaAudio PRIVATE SONORYTA_HAS_WASAPI=1)
    target_link_libraries(SonorytaAudio PRIVATE ole32 avrt)
endif()
if(_sonoryta_linux AND SONORYTA_ALSA)
    target_sources(SonorytaAudio PRIVATE src/backend/alsa/AlsaBackend.cpp)
    target_compile_definitions(SonorytaAudio PRIVATE SONORYTA_HAS_ALSA=1)
    target_link_libraries(SonorytaAudio PRIVATE ${CMAKE_DL_LIBS})
endif()
if(_sonoryta_linux AND SONORYTA_PULSEAUDIO)
    target_sources(SonorytaAudio PRIVATE src/backend/pulse/PulseBackend.cpp)
    target_compile_definitions(SonorytaAudio PRIVATE SONORYTA_HAS_PULSEAUDIO=1)
    target_link_libraries(SonorytaAudio PRIVATE ${CMAKE_DL_LIBS})
endif()
if(APPLE AND SONORYTA_COREAUDIO)
    target_sources(SonorytaAudio PRIVATE src/backend/coreaudio/CoreAudioBackend.cpp)
    target_compile_definitions(SonorytaAudio PRIVATE SONORYTA_HAS_COREAUDIO=1)
    target_link_libraries(SonorytaAudio PRIVATE "-framework AudioUnit" "-framework CoreAudio" "-framework AudioToolbox" "-framework CoreFoundation")
endif()
add_library(Sonoryta::Audio ALIAS SonorytaAudio)
set_target_properties(SonorytaAudio PROPERTIES EXPORT_NAME Audio OUTPUT_NAME SonorytaAudio)
target_link_libraries(SonorytaAudio
    PUBLIC SonorytaCore SonorytaDSP Axiontela::Math
    PRIVATE Axiontela::Memory Axiontela::Collections Axiontela::Threading Axiontela::Diagnostics Threads::Threads)

foreach(t IN ITEMS SonorytaDSP SonorytaCore SonorytaAudio)
    if(MSVC)
        # 정적 라이브러리의 디버그 정보: 컴파일 PDB 를 모아 둔다 (심볼 패키지)
        set_target_properties(${t} PROPERTIES
            COMPILE_PDB_NAME ${t}
            COMPILE_PDB_NAME_DEBUG ${t}d
            COMPILE_PDB_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/pdb/$<CONFIG>")
    endif()
    target_include_directories(${t} PUBLIC
        "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>"
        "$<BUILD_INTERFACE:${SONORYTA_GENERATED_INCLUDE_DIR}>"
        "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
    target_include_directories(${t} PRIVATE "${PROJECT_SOURCE_DIR}/src")
    target_compile_features(${t} PUBLIC cxx_std_23)
    target_link_libraries(${t} PRIVATE $<BUILD_INTERFACE:sonoryta_warnings>) # 내보내지 않는다 (빌드 전용)
endforeach()

# Sonoryta::Core 는 Axiontela::Base 를 공개 헤더에서 쓴다 (Result · Error).
# Sonoryta::DSP 는 Axiontela 없이 쓸 수 있다.

if(SONORYTA_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
if(SONORYTA_BUILD_EXAMPLES)
    add_subdirectory(examples)
endif()
if(SONORYTA_BUILD_BENCHMARKS)
    add_subdirectory(benchmarks)
endif()
if(SONORYTA_INSTALL)
    include(cmake/SonorytaInstall.cmake)
endif()
