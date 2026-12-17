# 바이너리 SDK 패키지를 만든다 (Debug + Release 를 한 패키지에, 심볼은 별도 아카이브).
#
#   cmake -DPRESET=windows-msvc [-DOUTPUT_DIR=out/packages] -P tools/package.cmake
#
# 앞서 빌드되어 있어야 한다: cmake --build --preset <PRESET>-debug / -release (스크립트가 다시 빌드하지 않는다)
# 결과 (OUTPUT_DIR):
#   Sonoryta-<ver>-<platform>/            include · lib · lib/cmake/Sonoryta · docs · manifest.json · checksums.sha256 · LICENSE
#   Sonoryta-<ver>-<platform>.zip         (Windows) / .tar.gz (그 밖)
#   Sonoryta-<ver>-<platform>-symbols.zip (MSVC — PDB)
#   Sonoryta-<ver>-<platform>.zip.sha256  아카이브 자체의 체크섬
# Axiontela 는 패키지에 넣지 않는다 — lib/cmake/Sonoryta/axiontela.lock.json 으로 고정 버전 · SHA-256 을 가리킨다.
cmake_minimum_required(VERSION 3.28)

get_filename_component(ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
if(NOT PRESET)
    message(FATAL_ERROR "usage: cmake -DPRESET=<configure preset> -P tools/package.cmake")
endif()
if(NOT OUTPUT_DIR)
    set(OUTPUT_DIR "${ROOT}/out/packages")
endif()
set(BUILD_DIR "${ROOT}/build/${PRESET}")
if(NOT EXISTS "${BUILD_DIR}/CMakeCache.txt")
    message(FATAL_ERROR "not configured: ${BUILD_DIR} (run cmake --preset ${PRESET})")
endif()

# 빌드 캐시에서 패키지 식별 정보를 읽는다
load_cache("${BUILD_DIR}" READ_WITH_PREFIX C_
    CMAKE_PROJECT_VERSION CMAKE_CXX_COMPILER CMAKE_CXX_COMPILER_ID CMAKE_CXX_COMPILER_VERSION SONORYTA_MSVC_STATIC_RUNTIME
    SONORYTA_GIT_COMMIT CMAKE_CXX_STANDARD)
file(STRINGS "${BUILD_DIR}/CMakeFiles/sonoryta-package-info.txt" info_lines)
foreach(line IN LISTS info_lines)
    if(line MATCHES "^([A-Z_]+)=(.*)$")
        set(INFO_${CMAKE_MATCH_1} "${CMAKE_MATCH_2}")
    endif()
endforeach()

set(name "Sonoryta-${INFO_VERSION}-${INFO_PLATFORM}")
set(stage "${OUTPUT_DIR}/${name}")
set(symstage "${OUTPUT_DIR}/${name}-symbols")
file(REMOVE_RECURSE "${stage}" "${symstage}")

foreach(config Debug Release)
    execute_process(COMMAND "${CMAKE_COMMAND}" --install "${BUILD_DIR}" --config ${config} --prefix "${stage}"
        --component Development RESULT_VARIABLE rc)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "install (${config}) failed — build it first: cmake --build --preset ${PRESET}-<config>")
    endif()
    if(INFO_MSVC)
        execute_process(COMMAND "${CMAKE_COMMAND}" --install "${BUILD_DIR}" --config ${config} --prefix "${symstage}"
            --component Symbols RESULT_VARIABLE rc)
    endif()
endforeach()

# 라이브러리 목록 · 체크섬
file(GLOB_RECURSE all_files RELATIVE "${stage}" "${stage}/*")
list(SORT all_files)
set(checksums "")
set(libs_json "")
foreach(f IN LISTS all_files)
    file(SHA256 "${stage}/${f}" h)
    string(APPEND checksums "${h}  ${f}\n")
    if(f MATCHES "^(lib|bin)/[^/]+\\.(lib|a|dll|so[.0-9]*|dylib)$")
        if(libs_json)
            string(APPEND libs_json ",\n    ")
        endif()
        string(APPEND libs_json "{\"file\": \"${f}\", \"sha256\": \"${h}\"}")
    endif()
endforeach()

set(backends_json "")
foreach(b IN LISTS INFO_BACKENDS)
    if(backends_json)
        string(APPEND backends_json ", ")
    endif()
    string(APPEND backends_json "\"${b}\"")
endforeach()
# 고정된 Axiontela 패키지 (이 플랫폼)
file(READ "${ROOT}/axiontela.lock.json" lock)
string(JSON ax_sha ERROR_VARIABLE ax_err GET "${lock}" sdks Axiontela packages ${INFO_PLATFORM} sha256)
if(ax_err)
    set(ax_sha "")
endif()
set(system_json "\"Threads\"")
if(INFO_OS STREQUAL "windows")
    string(APPEND system_json ", \"ole32\", \"avrt\"")
endif()

string(TIMESTAMP now "%Y-%m-%dT%H:%M:%SZ" UTC)
set(runtime "n/a")
if(INFO_MSVC)
    if(C_SONORYTA_MSVC_STATIC_RUNTIME)
        set(runtime "static (/MT, /MTd)")
    else()
        set(runtime "dynamic (/MD, /MDd)")
    endif()
endif()
file(WRITE "${stage}/manifest.json" "{
  \"format\": 1,
  \"name\": \"Sonoryta\",
  \"version\": \"${INFO_VERSION}\",
  \"gitCommit\": \"${INFO_GIT_COMMIT}\",
  \"createdUtc\": \"${now}\",
  \"os\": \"${INFO_OS}\",
  \"architecture\": \"${INFO_ARCH}\",
  \"compiler\": {\"id\": \"${INFO_COMPILER_ID}\", \"version\": \"${INFO_COMPILER_VERSION}\"},
  \"cxxStandard\": 23,
  \"abi\": {\"tag\": \"${INFO_ABI_TAG}\", \"compatibility\": \"same MAJOR.MINOR (0.x)\", \"msvcRuntime\": \"${runtime}\"},
  \"configurations\": [\"Debug\", \"Release\"],
  \"debugPostfix\": \"d\",
  \"libraryType\": \"${INFO_LIBRARY_TYPE}\",
  \"components\": [\"DSP\", \"Core\", \"Audio\"],
  \"codecs\": [\"WAV\"],
  \"backends\": [${backends_json}],
  \"dependencies\": [{\"name\": \"Axiontela\", \"version\": \"${INFO_AXIONTELA_VERSION}\", \"match\": \"exact\", \"packageSha256\": \"${ax_sha}\", \"lockfile\": \"lib/cmake/Sonoryta/axiontela.lock.json\"}],
  \"systemDependencies\": [${system_json}],
  \"libraries\": [
    ${libs_json}
  ],
  \"checksums\": \"checksums.sha256\"
}
")
file(SHA256 "${stage}/manifest.json" mh)
string(APPEND checksums "${mh}  manifest.json\n")
file(WRITE "${stage}/checksums.sha256" "${checksums}")

# 아카이브
if(INFO_OS STREQUAL "windows")
    set(ext zip)
    set(fmt zip)
else()
    set(ext tar.gz)
    set(fmt gnutar)
endif()
function(make_archive dir out)
    get_filename_component(base "${dir}" NAME)
    file(REMOVE "${out}")
    if(fmt STREQUAL "zip")
        execute_process(COMMAND "${CMAKE_COMMAND}" -E tar cf "${out}" --format=zip "${base}"
            WORKING_DIRECTORY "${OUTPUT_DIR}" RESULT_VARIABLE rc)
    else()
        execute_process(COMMAND "${CMAKE_COMMAND}" -E tar czf "${out}" "${base}"
            WORKING_DIRECTORY "${OUTPUT_DIR}" RESULT_VARIABLE rc)
    endif()
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "archive failed: ${out}")
    endif()
    file(SHA256 "${out}" h)
    get_filename_component(fname "${out}" NAME)
    file(WRITE "${out}.sha256" "${h}  ${fname}\n")
    message(STATUS "package: ${out}")
endfunction()
make_archive("${stage}" "${OUTPUT_DIR}/${name}.${ext}")
if(INFO_MSVC AND EXISTS "${symstage}")
    make_archive("${symstage}" "${OUTPUT_DIR}/${name}-symbols.${ext}")
endif()
