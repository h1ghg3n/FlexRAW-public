# FlexRAW 변경 내역

## 0.5.1

2026-12-21에 `v0.5.1` tag와 Windows x64 Desktop, Linux x64 Desktop·Worker package 및 SHA-256 checksum을
[GitHub Release](https://github.com/h1ghg3n/FlexRAW-public/releases/tag/v0.5.1)에 게시했습니다.
공개하지 않은 0.5.0 변경도 이 버전에 포함합니다.

### 주요 변경

- Linear/Radial Local Mask와 Local EV를 Desktop과 MCP에서 기본으로 켰습니다. `--disable-local-masks`로 끌 수 있습니다.
- Bayer RAW의 demosaic을 방향별 색 차이 방식으로 바꾸고, X-Trans는 LibRaw 1-pass를 사용하도록 변경했습니다.
- 노이즈 감소·명료도·샤프닝을 줄 단위로 이어 처리하고 sRGB 변환에 lookup을 사용해 Develop의 반복 계산과 buffer 사용을 줄였습니다.
- 남은 memory가 적거나 CPU thread 수가 적을 때 Local Export가 계속 대기하던 문제를 수정했습니다. 자원 상태를 읽지 못해도
  최소 한 장씩 시작합니다.
- 원본 pixel 수에 따른 memory 예상량과 제한된 RSS 보정을 적용했습니다. 이미 사용한 RAM을 가용량에서 중복 차감하지 않도록
  보완하며, 실제 worker가 반환하기 전에는 취소된 작업의 memory claim과 실행 상한을 해제하지 않습니다.
- CPU Auto와 동시 Local Export Auto를 PC의 논리 thread 수로 계산하도록 바꿨습니다. 기존 25:75 공유 배분과 Manual 값은
  유지하며, 실제 동시 장수에는 memory 판단을 추가로 적용합니다.
- Performance 설정의 Auto·memory·재시작 적용 안내와 좁은 Drawer에서의 Preset 표시를 보완했습니다.
- Linux x64 Release build에서 개발 환경의 build 경로가 남지 않도록 보완했습니다.

### Upgrade할 때 알아 둘 점

- Demosaic이 바뀌어 같은 RAW와 보정값도 0.4.0과 출력 pixel이 달라질 수 있습니다. 기존 결과를 유지해야 하면 보관해 주세요.
- Preview cache 형식 변경으로 기존 cache는 처음 열 때 다시 만듭니다.
- CPU 공유 상한과 동시 Export의 Manual 값은 유지합니다. Auto를 사용 중이면 다음 실행부터 계산된 새 상한이 적용되어
  기존 CPU 1개·4장보다 부하와 memory 사용량이 늘 수 있습니다. 별도 Worker 통합이나 새 작업별 비율 설정은 포함하지 않습니다.
- 배포 package에는 license, source 제공 안내와 artifact manifest가 포함됩니다.

## 0.4.0

### 제품 기능

- 자르기와 90도 단위 회전 편집을 추가하고, 프리뷰와 내보내기가 같은 기하 변환과 정확한 sampling을 사용하도록 맞췄습니다.
- 창 크기 변경 중에도 자르기 세션과 상세 프리뷰가 이어지도록 보완했습니다.
- 편집값을 Runtime이 자동 저장하도록 바꿨습니다.
- 카탈로그 단위 프리셋 저장과 적용을 추가했습니다.
- 프리뷰에 클리핑 근접 상태와 최종 클리핑 위치 overlay, 원본 픽셀 1:1 보기를 추가했습니다.
- 가장자리 Drawer 작업 공간, 우측 Adjustments drawer와 방해 요소를 숨기는 보기 모드를 추가했습니다.
- `Performance` 설정에서 프리뷰 CPU와 Local 내보내기 상한을 지정하고 실제 적용 상태를 확인할 수 있습니다. 두 경로는 같은 CPU 상한을 공유하며, 변경값은 재시작 후 적용됩니다.
- 선형/원형 로컬 마스크와 Local EV를 프리뷰, 저장된 편집값과 Local 내보내기에 연결했습니다. 일반 실행에서는 비활성이며 `--local-mask-review-profile <절대 경로>`로 실행한 검수용 별도 프로필에서만 제공합니다.
- 프리뷰와 내보내기의 래스터 입력 방향, 색 공간과 sampling 정합성을 맞췄습니다.
- Linux x64 데스크톱 빌드를 추가했습니다. X11(Wayland 세션에서는 XWayland)에서 실행되며 glibc 2.38 이상이 필요합니다.

### 검증과 배포

- Windows Release/Debug, staged Desktop runtime, Linux x64 portable processing과 Linux ARM64 native processing 검증을 통과했습니다.
- Linux x64 데스크톱은 전체 테스트와 WSLg 실행을 확인했습니다. Linux Worker/Desktop 배포 패키지를 만드는 `scripts/finalize-linux-public-release.sh`를 추가했습니다.
- `v0.4.0` tag(`2129321`)에서 Windows x64 Desktop, Linux x64 Desktop, Linux x64 Worker 패키지를 다시 빌드해 SHA-256 checksum과 함께 [GitHub Release](https://github.com/h1ghg3n/FlexRAW-public/releases/tag/v0.4.0)에 게시했습니다.

## 0.3.0

### 제품 기능

- Develop panel에 red/orange/yellow/green/aqua/blue/purple/magenta 8채널 HSL Color Mixer를 추가했습니다.
- 각 channel의 Hue/Saturation/Luminance 조정, channel reset과 전체 reset을 기존 Develop history에 연결했습니다.
- slider gesture는 기존 adjustment transaction을 재사용하고, 저장·재열기와 Local Export에 같은 Develop recipe를 적용합니다.
- 다른 사진과 선택하지 않은 HSL channel의 값을 보존하며 별도 Runtime state나 scheduling consumer를 추가하지 않습니다.

### 검증과 배포

- focused HSL/DevelopPanel test와 전체 UI test, Windows Release/Debug 및 staged Desktop runtime 검증을 통과했습니다.
- Linux x64 portable processing과 Linux ARM64 native processing 검증을 통과했습니다.
- 대표 Canon/Nikon/Sony RAW에서 사진별 보정값 저장·재열기와 JPEG Export를 확인했습니다.
- 첫 0.3.0 binary package는 Windows Desktop을 대상으로 하며 MCP, Worker와 CLI는 source/build capability로 제공합니다.

## 0.2.0

### 제품 기능

- Catalog 사진의 선별·제외 상태와 batch Export source 선택을 보완했습니다.
- Catalog에 저장된 사진별 Develop 값과 현재 Editor의 in-memory Develop 값을 Export에 적용합니다.
- General, Workers와 Export Settings의 validation과 화면 구성을 다듬었습니다.
- 선택한 사진을 Local JPEG로 내보내고 진행 상태를 조회·취소하는 MCP 도구를 추가했습니다.

### Processing과 실행 구성

- RAW, Develop, Color와 PNG encode의 neutral processing target을 추가했습니다.
- RAW 한 장을 PNG로 처리하는 `flexraw-cli`를 추가했습니다.
- bounded Float32 NR/Clarity/Sharpening processing과 project-owned RGBA8 storage를 적용했습니다.
- Windows display profile/target 경계와 cross-platform path 처리를 보완했습니다.
- Worker admission의 memory claim lifetime과 예외 처리를 수정했습니다.

### 배포와 검증

- Windows Desktop runtime을 clean directory에 staging하는 script를 추가했습니다.
- staged DLL의 vcpkg owner와 license notice, source revision 및 artifact checksum을 검증하는 public package finalizer를 추가했습니다.
- Windows Desktop/MCP/Debug, Linux x64 portable processing과 Linux ARM64 native processing 검증을 통과했습니다.

### 현재 제한

- HSL processing contract와 scalar implementation은 포함하지만 조작 UI는 아직 제공하지 않습니다.
- 첫 binary package는 Windows Desktop을 대상으로 하며 MCP, Worker와 CLI는 source/build capability로 제공합니다.
- Worker는 인증/TLS가 없는 trusted-LAN 구성입니다.

## 0.2.0-alpha.1

- M1.7 product acceptance와 repository review를 마친 source snapshot입니다.
- frontend-neutral Product Contract, standalone MCP consumer와 bounded Render Worker runtime을 포함합니다.
