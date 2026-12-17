# 설치 · export. 빌드 트리와 설치 트리가 같은 타깃 이름 (Sonoryta::DSP · Core · Audio) 을 쓴다.
# tools/package.cmake 가 이 규칙으로 Debug + Release 를 한 패키지에 담는다.

set(SONORYTA_CMAKE_INSTALL_DIR "${CMAKE_INSTALL_LIBDIR}/cmake/Sonoryta")

install(TARGETS SonorytaDSP
    EXPORT SonorytaDSPTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}" COMPONENT Development
    LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}" COMPONENT Development
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}" COMPONENT Development
    INCLUDES DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

install(TARGETS SonorytaCore SonorytaAudio
    EXPORT SonorytaTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}" COMPONENT Development
    LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}" COMPONENT Development
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}" COMPONENT Development
    INCLUDES DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

install(DIRECTORY "${PROJECT_SOURCE_DIR}/include/sonoryta"
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}" COMPONENT Development
    FILES_MATCHING PATTERN "*.hpp")
install(FILES "${SONORYTA_GENERATED_INCLUDE_DIR}/sonoryta/core/Version.hpp"
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/sonoryta/core" COMPONENT Development)

# 디버그 심볼 (MSVC 정적 라이브러리의 컴파일 PDB · 공유 라이브러리의 링크 PDB) — 별도 컴포넌트 Symbols
if(MSVC)
    install(DIRECTORY "${PROJECT_BINARY_DIR}/pdb/$<CONFIG>/"
        DESTINATION "${CMAKE_INSTALL_LIBDIR}" COMPONENT Symbols
        FILES_MATCHING PATTERN "*.pdb")
    if(BUILD_SHARED_LIBS)
        install(FILES "$<TARGET_PDB_FILE:SonorytaDSP>" "$<TARGET_PDB_FILE:SonorytaCore>" "$<TARGET_PDB_FILE:SonorytaAudio>"
            DESTINATION "${CMAKE_INSTALL_BINDIR}" COMPONENT Symbols OPTIONAL)
    endif()
endif()

install(EXPORT SonorytaDSPTargets
    NAMESPACE Sonoryta::
    DESTINATION "${SONORYTA_CMAKE_INSTALL_DIR}"
    COMPONENT Development)

install(EXPORT SonorytaTargets
    NAMESPACE Sonoryta::
    DESTINATION "${SONORYTA_CMAKE_INSTALL_DIR}"
    COMPONENT Development)

# Axiontela 해석: 패키지에 잠금 파일과 연결 도구를 함께 넣는다 (SonorytaConfig 가 필요할 때만 쓴다)
file(READ "${PROJECT_SOURCE_DIR}/axiontela.lock.json" _sonoryta_lock)
string(JSON SONORYTA_AXIONTELA_VERSION GET "${_sonoryta_lock}" sdks Axiontela version)
if(BUILD_SHARED_LIBS)
    set(SONORYTA_LIBRARY_TYPE shared)
else()
    set(SONORYTA_LIBRARY_TYPE static)
endif()
configure_package_config_file(cmake/SonorytaConfig.cmake.in
    "${PROJECT_BINARY_DIR}/SonorytaConfig.cmake"
    INSTALL_DESTINATION "${SONORYTA_CMAKE_INSTALL_DIR}")
# 0.x: MINOR 가 같아야 호환 (ABI 가 MINOR 마다 바뀔 수 있다)
write_basic_package_version_file("${PROJECT_BINARY_DIR}/SonorytaConfigVersion.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMinorVersion)
install(FILES
    "${PROJECT_BINARY_DIR}/SonorytaConfig.cmake"
    "${PROJECT_BINARY_DIR}/SonorytaConfigVersion.cmake"
    "${PROJECT_SOURCE_DIR}/axiontela.lock.json"
    "${PROJECT_SOURCE_DIR}/cmake/AxiontelaDependency.cmake"
    DESTINATION "${SONORYTA_CMAKE_INSTALL_DIR}"
    COMPONENT Development)

install(FILES LICENSE DESTINATION "." COMPONENT Development)
foreach(_doc README.md CHANGELOG.md)
    if(EXISTS "${PROJECT_SOURCE_DIR}/${_doc}")
        install(FILES "${PROJECT_SOURCE_DIR}/${_doc}" DESTINATION "." COMPONENT Development)
    endif()
endforeach()
foreach(_doc API.md REALTIME-SAFETY.md MIGRATION.md DEPENDENCIES.md)
    if(EXISTS "${PROJECT_SOURCE_DIR}/docs/${_doc}")
        install(FILES "${PROJECT_SOURCE_DIR}/docs/${_doc}" DESTINATION "docs" COMPONENT Development)
    endif()
endforeach()

# tools/package.cmake 가 읽는 패키지 식별 정보 (Axiontela 와 같은 플랫폼 ID 규칙)
_axiontela_dep_platform_id(_sonoryta_platform)
string(REGEX MATCH "^[a-z]+" _sonoryta_os "${_sonoryta_platform}")
string(REGEX REPLACE "^[a-z]+-([a-z0-9_]+)-.*$" "\\1" _sonoryta_arch "${_sonoryta_platform}")
if(MSVC)
    set(_sonoryta_is_msvc 1)
else()
    set(_sonoryta_is_msvc "")
endif()
set(_sonoryta_backends Null Offline)
if(WIN32 AND SONORYTA_WASAPI)
    list(APPEND _sonoryta_backends WASAPI)
endif()
if(UNIX AND NOT APPLE AND SONORYTA_ALSA)
    list(APPEND _sonoryta_backends ALSA)
endif()
if(UNIX AND NOT APPLE AND SONORYTA_PULSEAUDIO)
    list(APPEND _sonoryta_backends PulseAudio)
endif()
if(APPLE AND SONORYTA_COREAUDIO)
    list(APPEND _sonoryta_backends CoreAudio)
endif()
file(WRITE "${PROJECT_BINARY_DIR}/CMakeFiles/sonoryta-package-info.txt"
"VERSION=${PROJECT_VERSION}
PLATFORM=${_sonoryta_platform}
OS=${_sonoryta_os}
ARCH=${_sonoryta_arch}
COMPILER_ID=${CMAKE_CXX_COMPILER_ID}
COMPILER_VERSION=${CMAKE_CXX_COMPILER_VERSION}
ABI_TAG=${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}
GIT_COMMIT=${SONORYTA_GIT_COMMIT}
LIBRARY_TYPE=${SONORYTA_LIBRARY_TYPE}
AXIONTELA_VERSION=${SONORYTA_AXIONTELA_VERSION}
BACKENDS=${_sonoryta_backends}
MSVC=${_sonoryta_is_msvc}
")
