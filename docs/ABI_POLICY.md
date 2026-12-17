# ABI 및 바이너리 패키징 정책 (ABI_POLICY)

## 1. 버전 및 ABI 호환성

- **SemVer**를 따른다.
- `0.x` 기간 동안 `MAJOR.MINOR`가 같으면 호환(`SameMinorVersion`), `MINOR`가 올라가면 API/ABI가 변경될 수 있다.
  - v0.1.x ABI 태그: `0.1` (Axiontela `0.1.0` 기준)
  - v0.2.x ABI 태그: `0.2` (Axiontela `0.3.0` 기준)
- `1.0.0` 이후에는 `SameMajorVersion` 정책과 C ABI 계층(`v0.10.0`)으로 ABI 안정성을 보장한다.

## 2. 배포 모드

| 모드 | 설명 |
|---|---|
| `PACKAGE` (기본 권장) | `sonoryta.lock.json` / `axiontela.lock.json`에 고정된 버전과 SHA-256으로 바이너리 아카이브를 검증 후 사용 |
| `SYSTEM` | 이미 설치된 SDK(`CMAKE_PREFIX_PATH`, `Sonoryta_DIR`)를 `find_package`로 소비 |
| `SOURCE` | 로컬 저장소를 `add_subdirectory`로 포함 (SDK 개발/디버깅용) |

## 3. 모듈 소비 계약

- **`Sonoryta::DSP` 단독 소비**: `find_package(Sonoryta 0.2 CONFIG REQUIRED COMPONENTS DSP)`는 `SonorytaDSPTargets.cmake`만 로드하며 Axiontela를 찾거나 다운로드하지 않는다.
- **`Sonoryta::Core` / `Sonoryta::Audio` 소비**: 고정된 Axiontela 버전을 자동으로 해석한다 (이미 존재하는 타깃 → `find_package` → 내장 `axiontela.lock.json`).

## 4. 패키지 구성 및 보안 규칙

- 정적 라이브러리(`/MD` + `/MDd`, Debug 접미사 `d`)가 기본이며, `BUILD_SHARED_LIBS=ON` 공유 라이브러리도 지원한다.
- `manifest.json`에 버전, ABI 태그, Git 커밋, OS/아키텍처, 컴파일러, 런타임, Axiontela 버전, 활성 코덱/백엔드, 시스템 의존성, 라이브러리별 SHA-256을 기록한다.
- `checksums.sha256`으로 패키지 내 모든 파일의 무결성을 검증하며, 소스(`.cpp`/`.c`)와 테스트가 패키지에 유출되지 않음을 자동 검사한다.
- 공개 Lock File에는 개발자 PC의 절대 경로를 포함하지 않으며, 실제 생성되지 않은 바이너리의 URL이나 해시를 임의로 기록하지 않는다.
