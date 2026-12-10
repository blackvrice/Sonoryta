# SonorytaDependency.cmake — 소비자 프로젝트가 Sonoryta 를 연결하는 도구 (소비자 저장소에 이 파일 하나를 복사해 둔다).
#
#   include(cmake/SonorytaDependency.cmake)
#   sonoryta_dependency(
#       MODE     PACKAGE                       # PACKAGE (기본 권장) | SYSTEM | SOURCE
#       LOCKFILE ${CMAKE_SOURCE_DIR}/sonoryta.lock.json
#       SOURCE_DIR ../Sonoryta                  # SOURCE 모드에서만
#       COMPONENTS DSP Core Audio)             # 선택 — 패키지에 있는지 확인한다
#   target_link_libraries(app PRIVATE Sonoryta::Audio)
#
# Sonoryta 패키지는 필수 의존성 Axiontela 를 스스로 해석한다 (패키지 안의 axiontela.lock.json — 버전 · SHA-256 고정).
# 소비자가 Axiontela 를 이미 연결했다면 (axiontela_dependency) 그 버전이 Sonoryta 의 잠금 버전과 같아야 한다.
#
# 세 모드 모두 같은 타깃 이름 (Sonoryta::DSP · Core · Audio) 을 만든다.
#
#   PACKAGE  잠금 파일에 적힌 버전 · 플랫폼 패키지를 받아 (또는 캐시에서) SHA-256 을 확인하고 find_package 한다.
#            최신 버전을 자동으로 받지 않는다 — 잠금 파일의 정확한 버전만. 버전 변경 = 잠금 파일 수정, 이전 버전 복구 =
#            잠금 파일을 되돌린다 (이전 버전은 캐시에 남아 있으면 다시 받지 않는다).
#   SYSTEM   이미 설치된 SDK (CMAKE_PREFIX_PATH · Sonoryta_DIR) 를 find_package. 잠금 파일이 있으면 버전을 맞춰 본다.
#   SOURCE   로컬 Sonoryta 저장소를 add_subdirectory (SDK 개발 · 디버깅용).
#
# 캐시: SONORYTA_CACHE_DIR (캐시 변수 또는 환경 변수). 기본 Windows %LOCALAPPDATA%/sonoryta/cache,
#       그 밖 $XDG_CACHE_HOME/sonoryta · ~/.cache/sonoryta. 구조: <cache>/<sdk>/<version>/<platform>/
#
# 잠금 파일 (sonoryta.lock.json, format 1):
#   {
#     "format": 1,
#     "sdks": {
#       "Sonoryta": {
#         "version": "0.1.0",
#         "packages": {
#           "windows-x64-msvc": { "url": "https://github.com/<owner>/Sonoryta/releases/download/v0.1.0/Sonoryta-0.1.0-windows-x64-msvc.zip",
#                                 "sha256": "<archive sha256>" }
#         }
#       }
#     }
#   }
#   url 은 https:// 또는 file:// (로컬 미러 · 오프라인).

cmake_minimum_required(VERSION 3.28)

function(_sonoryta_dep_platform_id out)
    if(WIN32)
        set(os windows)
    elseif(APPLE)
        set(os macos)
    else()
        set(os linux)
    endif()
    set(proc "${CMAKE_SYSTEM_PROCESSOR}")
    if(APPLE AND CMAKE_OSX_ARCHITECTURES)
        set(proc "${CMAKE_OSX_ARCHITECTURES}")
    endif()
    string(TOLOWER "${proc}" proc)
    if(proc MATCHES "^(amd64|x86_64|x64)$")
        set(arch x64)
    elseif(proc MATCHES "^(arm64|aarch64)$")
        set(arch arm64)
    else()
        set(arch "${proc}")
    endif()
    if(MSVC AND NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
        set(compiler msvc)
    elseif(CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang")
        set(compiler appleclang)
    else()
        string(TOLOWER "${CMAKE_CXX_COMPILER_ID}" compiler)
    endif()
    set(${out} "${os}-${arch}-${compiler}" PARENT_SCOPE)
endfunction()

function(_sonoryta_dep_cache_dir out)
    if(SONORYTA_CACHE_DIR)
        set(dir "${SONORYTA_CACHE_DIR}")
    elseif(DEFINED ENV{SONORYTA_CACHE_DIR})
        set(dir "$ENV{SONORYTA_CACHE_DIR}")
    elseif(WIN32 AND DEFINED ENV{LOCALAPPDATA})
        set(dir "$ENV{LOCALAPPDATA}/sonoryta/cache")
    elseif(DEFINED ENV{XDG_CACHE_HOME})
        set(dir "$ENV{XDG_CACHE_HOME}/sonoryta")
    else()
        set(dir "$ENV{HOME}/.cache/sonoryta")
    endif()
    file(TO_CMAKE_PATH "${dir}" dir)
    set(${out} "${dir}" PARENT_SCOPE)
endfunction()

# 잠금 파일에서 version · url · sha256 을 읽는다
function(_sonoryta_dep_read_lock lockfile platform out_version out_url out_sha)
    file(READ "${lockfile}" json)
    string(JSON format ERROR_VARIABLE err GET "${json}" format)
    if(err OR NOT format EQUAL 1)
        message(FATAL_ERROR "Sonoryta: unsupported lock file format in ${lockfile}")
    endif()
    string(JSON version GET "${json}" sdks Sonoryta version)
    string(JSON url ERROR_VARIABLE err GET "${json}" sdks Sonoryta packages ${platform} url)
    if(err)
        set(url "")
    endif()
    string(JSON sha ERROR_VARIABLE err GET "${json}" sdks Sonoryta packages ${platform} sha256)
    if(err)
        set(sha "")
    endif()
    set(${out_version} "${version}" PARENT_SCOPE)
    set(${out_url} "${url}" PARENT_SCOPE)
    set(${out_sha} "${sha}" PARENT_SCOPE)
endfunction()

function(sonoryta_dependency)
    cmake_parse_arguments(ARG "" "MODE;LOCKFILE;SOURCE_DIR" "COMPONENTS" ${ARGN})
    if(NOT ARG_MODE)
        set(ARG_MODE PACKAGE)
    endif()
    string(TOUPPER "${ARG_MODE}" ARG_MODE)
    if(TARGET Sonoryta::Core)
        return() # 이미 연결됨 (같은 프로세스에 두 벌이 섞이지 않게 한 번만)
    endif()

    if(ARG_MODE STREQUAL "SOURCE")
        if(NOT ARG_SOURCE_DIR OR NOT EXISTS "${ARG_SOURCE_DIR}/CMakeLists.txt")
            message(FATAL_ERROR "Sonoryta SOURCE mode: SOURCE_DIR '${ARG_SOURCE_DIR}' is not a Sonoryta checkout")
        endif()
        set(SONORYTA_BUILD_TESTS OFF CACHE BOOL "" FORCE)
        set(SONORYTA_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
        set(SONORYTA_BUILD_BENCHMARKS OFF CACHE BOOL "" FORCE)
        add_subdirectory("${ARG_SOURCE_DIR}" "${CMAKE_BINARY_DIR}/_deps/sonoryta-build")
        message(STATUS "Sonoryta: SOURCE mode (${ARG_SOURCE_DIR})")
        return()
    endif()

    set(version "")
    if(ARG_LOCKFILE AND EXISTS "${ARG_LOCKFILE}")
        _sonoryta_dep_platform_id(platform)
        _sonoryta_dep_read_lock("${ARG_LOCKFILE}" "${platform}" version url sha)
    elseif(ARG_MODE STREQUAL "PACKAGE")
        message(FATAL_ERROR "Sonoryta PACKAGE mode needs LOCKFILE (pinned version + checksum)")
    endif()

    if(ARG_MODE STREQUAL "PACKAGE")
        if(NOT url OR NOT sha)
            message(FATAL_ERROR "Sonoryta: ${ARG_LOCKFILE} has no package for platform '${platform}'")
        endif()
        _sonoryta_dep_cache_dir(cache)
        set(dir "${cache}/Sonoryta/${version}/${platform}")
        get_filename_component(archive_name "${url}" NAME)
        set(archive "${dir}/${archive_name}")
        set(root "${dir}/Sonoryta-${version}-${platform}")
        set(stamp "${dir}/.verified-${sha}")

        if(NOT EXISTS "${stamp}")
            file(MAKE_DIRECTORY "${dir}")
            if(NOT EXISTS "${archive}")
                message(STATUS "Sonoryta: downloading ${url}")
                file(DOWNLOAD "${url}" "${archive}.part" EXPECTED_HASH SHA256=${sha} STATUS st TLS_VERIFY ON)
                list(GET st 0 code)
                if(NOT code EQUAL 0)
                    file(REMOVE "${archive}.part")
                    message(FATAL_ERROR "Sonoryta: download failed: ${st}")
                endif()
                file(RENAME "${archive}.part" "${archive}")
            endif()
            file(SHA256 "${archive}" actual)
            if(NOT actual STREQUAL sha)
                file(REMOVE "${archive}")
                message(FATAL_ERROR "Sonoryta: checksum mismatch for ${archive} (expected ${sha}, got ${actual})")
            endif()
            file(REMOVE_RECURSE "${root}")
            file(ARCHIVE_EXTRACT INPUT "${archive}" DESTINATION "${dir}")
            if(NOT EXISTS "${root}/lib/cmake/Sonoryta/SonorytaConfig.cmake")
                message(FATAL_ERROR "Sonoryta: ${archive} is not a Sonoryta package for ${platform}")
            endif()
            file(TOUCH "${stamp}")
        endif()
        set(Sonoryta_DIR "${root}/lib/cmake/Sonoryta" CACHE PATH "Sonoryta package (PACKAGE mode)" FORCE)
    endif()

    if(version)
        find_package(Sonoryta ${version} EXACT CONFIG REQUIRED COMPONENTS ${ARG_COMPONENTS})
    else()
        find_package(Sonoryta CONFIG REQUIRED COMPONENTS ${ARG_COMPONENTS})
    endif()
    message(STATUS "Sonoryta: ${ARG_MODE} mode, version ${Sonoryta_VERSION} (${Sonoryta_DIR})")
endfunction()
