# FlexRAW

RAW 사진을 정리하고 보정해서 내보내는 데스크톱 편집기입니다. C++20과 Qt로 만들고 있고, Worker를 이용해서 렌더링을 외부자원을 빌려 할 수 있지만 처리를 내부에서 하게 할수도 있습니다. Windows를 중심으로 개발하고 있으며 0.4.0부터 Linux x64 빌드도 함께 배포합니다.

현재 소스 스냅샷은 **0.5.1 공개 준비본** 기준입니다. 아래 기능 설명은 지금 소스 기준이며, 현재 내려받을 수 있는
최신 binary는 0.4.0입니다.

아직 개발 중인 프로그램이라 시중의 완성된 도구를 대신하지는 못합니다. 지금 할 수 있는 일과 못 하는 일은
아래에 정리해 두었습니다.

![FlexRAW 편집 화면](images/flexraw-editor.png)

*편집 화면에서 Exposure를 조정하는 모습입니다. 사진: NASA Earth Observatory,
[Blue Marble: Next Generation — Alps, July 2004](https://science.nasa.gov/earth/earth-observatory/blue-marble-next-generation/)
([사용 지침](https://www.nasa.gov/nasa-brand-center/images-and-media/)).*

## 다운로드

최신 버전은 [FlexRAW 0.4.0 Release](https://github.com/h1ghg3n/FlexRAW-public/releases/tag/v0.4.0)에서 받을 수 있습니다.

| 파일 | 내용 |
|---|---|
| `Flexraw-0.4.0-windows-x64.zip` | Windows 데스크톱 앱. 압축을 풀고 `flexraw.exe`를 실행합니다. |
| `Flexraw-0.4.0-linux-x64-desktop.tar.gz` | Linux 데스크톱 앱. X11(또는 XWayland) 환경, glibc 2.38 이상(Ubuntu 24.04, Debian 13 등)이 필요합니다. 실행이 안 되면 `libxcb-cursor0`, `libxkbcommon-x11-0` 설치 여부를 확인해 주세요. |
| `Flexraw-0.4.0-linux-x64-worker.tar.gz` | 다른 컴퓨터의 내보내기 작업을 대신 처리하는 Render Worker입니다. |

각 파일 옆의 `.sha256`으로 내려받은 파일을 확인할 수 있습니다. 설치 프로그램과 코드 서명은 아직 없습니다.

## 할 수 있는 것

**사진 정리**
- 폴더를 카탈로그로 가져와 RAW와 JPEG/PNG/TIFF를 한곳에서 봅니다.
- 프로젝트로 사진을 묶고, 고른 사진과 뺄 사진을 표시합니다.
- 원본 파일이 옮겨지거나 바뀌면 알려 주고 다시 연결할 수 있습니다.

**보정**
- 노출, 대비, 밝은/어두운 영역, 흰색/검은색 영역, 화이트밸런스, 채도, 생동감
- 명료도, 디헤이즈, 샤프닝, 노이즈 감소, 톤 커브, 8채널 HSL
- 자르기와 90도 회전
- Linear/Radial Local Mask로 영역별 노출을 조절합니다. 기본으로 켜지며 `--disable-local-masks`로 끌 수 있습니다.
- 클리핑 표시와 원본 픽셀 1:1 보기
- 편집값은 자동 저장되고 사진마다 실행 취소/다시 실행을 지원합니다.
- 카탈로그에 프리셋을 저장해 다른 사진에 적용할 수 있습니다.

**내보내기**
- JPEG, PNG, TIFF로 내보내며 크기, 색 공간, 메타데이터 포함 여부를 고를 수 있습니다.
- 여러 장을 한 번에 내보낼 수 있고, 같은 네트워크의 Worker에 작업을 넘길 수도 있습니다.
- `Performance` 설정에서 Preview·Local Export의 보정 계산이 공유하는 CPU 상한과 동시 Local Export 수를 지정합니다.
  변경은 재시작 후 적용됩니다.
- 원본 사진 크기와 가용 memory를 고려해 새 Local Export의 시작 여부를 판단합니다.
- Auto는 시작 시 관측한 논리 thread 수로 CPU·동시 Local Export 상한을 계산합니다. Manual 저장값은 유지합니다.

## Auto 설정 예시

논리 thread 수를 N이라고 할 때 성능 옵션이 자동인 경우 할당 스레드는 다음과 같이 계산됩니다.

```text
공유 보정 CPU 상한 = max(1, N - (N >= 8이면 2, 아니면 1))
동시 Local Export 상한 = max(1, min(24, N - 4))
```

| 논리 thread | 공유 CPU 상한 | Preview·Export가 함께 대기할 때 배분 타겟 | 동시 Export 상한 |
|---:|---:|---|---:|
| 8 | 6 | Preview 2 / Export 4 | 4장 |
| 16 | 14 | Preview 4 / Export 10 | 12장 |
| 32 | 30 | Preview 8 / Export 22 | 24장 |

일반적으로 프리뷰만 계산하는 중에는 프리뷰 파이프라인은 공유 CPU 상한까지 사용할 수 있습니다. Export만 시행하면 Preview 몫도 사용할 수 있지만, 현재 사진당
보정 계산과 동시 장수 제한 때문에 위 32-thread 예시에서는 동시에 최대 24장을 내보낼 수 있습니다. 작업 크기와 계산
단계에 따라 실제 사용량은 더 작을 수 있고, 이미 사용 중인 CPU는 할당된 작업까지의 실행을 보장합니다.

실제 Export 장수는 **원본 크기·가용 RAM·process RSS를 반영한 memory 판단**으로 더 줄어듭니다. RSS 증가량은 이미 할당한
memory를 다시 예약량으로 차감하지 않도록 보정하는 용도입니다.
작은 상한에서도 최소 한 장씩 진행하며, 각 파이프라인이 상한 1을 함께 사용하면 번갈아 진행합니다.

이 CPU 상한은 geometry·Develop 계산에 적용됩니다. Decode·encode·외부 library의 모든 thread나 별도 Worker process까지
포함하는 전체 PC CPU 제한은 아직 도입하지 않았습니다. Manual을 선택할 시 설정에 적용한 수동 값을 사용하며, 설정 변경은 재시작 후 적용됩니다.

## 미구현 사항

- 디스크 썸네일 캐시
- 임의 각도 수평 맞추기, 원근 보정, 컬러 그레이딩, 레이어
- 모니터별 색 프로필, 렌즈 보정, HDR/파노라마, AI 기능
- macOS 앱, Linux ARM64 데스크톱 앱

## 같이 들어 있는 도구

데스크톱 앱 외에 같은 처리 코드를 쓰는 실행 파일이 세 개 더 있습니다. 소스에서 빌드해서 쓸 수 있고, Release에는
Linux Worker만 포함합니다.

- `flexraw-worker`: 내보내기 작업을 받아 처리하는 TCP 서버입니다. 데스크톱과 Worker가 같은 저장소를 공유하는
  환경을 전제로 하며 아직 파일단위로 주고받지는 않습니다. **인증과 암호화가 없으므로 집이나 사무실 같은 믿을 수 있는
  내부 네트워크에서만 쓰세요.**
- `flexraw-mcp`: AI 도구가 카탈로그를 조회하거나 보정·내보내기를 할 수 있게 해 주는 로컬 MCP 서버입니다. 쓰기
  작업은 `--allow-write`를 줬을 때만 열립니다.
- `flexraw-cli`: RAW 한 장에 대해 PNG 내보내기를 할 수 있는 명령줄 도구입니다. 추후 기능 확장이 예정되어 있습니다.

## 개인정보

FlexRAW는 사진이나 사용 정보를 어디에도 보내지 않습니다. 직접 설정하면 모르겠으나...

- **Remote 내보내기**를 켜면 지정한 Worker에 보정값과 파일 경로를 보냅니다.
- **MCP**를 연결하면 요청받은 카탈로그 정보와 편집 상태를 연결된 AI 도구에 넘깁니다. 그 다음은 해당 도구의
  정책을 따릅니다.

## 빌드

Windows에서는 Visual Studio 2022, CMake 3.25 이상, vcpkg가 필요합니다. `VCPKG_ROOT`를 설정한 뒤:

```powershell
.\scripts\build-msvc.ps1 -Configuration Release -Test
```

결과물은 `build/release/Release/flexraw.exe`에 생깁니다. 처음에는 의존성을 빌드하느라 오래 걸립니다.

Linux 데스크톱(x64)은 X11 개발 패키지가 필요합니다. Debian/Ubuntu 계열이라면 다음 패키지를 설치한 뒤 빌드합니다.

```bash
sudo apt-get install -y autoconf autoconf-archive automake libtool ninja-build \
  libx11-dev libx11-xcb-dev libxext-dev libxrender-dev libxi-dev libsm-dev libice-dev \
  libgl-dev libegl-dev libxkbcommon-dev libxkbcommon-x11-dev \
  libxcb1-dev libxcb-cursor-dev libxcb-icccm4-dev libxcb-image0-dev libxcb-keysyms1-dev \
  libxcb-randr0-dev libxcb-render-util0-dev libxcb-shape0-dev libxcb-shm0-dev libxcb-sync-dev \
  libxcb-xfixes0-dev libxcb-xinput-dev libxcb-xkb-dev libxcb-util-dev
cmake --preset linux-x64-desktop-release
cmake --build --preset desktop-linux-x64-release
ctest --preset desktop-linux-x64-release
```

Worker, MCP, CLI 빌드 설정은 [CMakePresets.json](CMakePresets.json)에 있습니다. 내부 구조는
[architecture.md](architecture.md)에 정리해 두었습니다.

## 라이선스

FlexRAW 소스는 [AGPL-3.0-or-later](LICENSE)로 공개합니다. 함께 쓰는 라이브러리의 라이선스는
[THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md)에 정리되어 있습니다.
