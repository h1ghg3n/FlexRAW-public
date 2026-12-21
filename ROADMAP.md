# FlexRAW Roadmap

이 문서는 공개 source에서 확인할 수 있는 현재 기능과 가까운 제품 개발 범위를 요약합니다. 세부 구현 상태는 실제 source와
test를 기준으로 합니다.

## 0.5.1 source snapshot 현재 상태

| 영역 | 현재 상태 |
|---|---|
| Windows Desktop | Catalog, Editor, Preview, HSL Color Mixer, Crop/90도 회전, Preset, Performance Settings와 Local/Remote/Auto Export 제공 |
| Catalog | Folder import, Project, 선별·제외, source replacement/relink, 사진별 Develop 자동 저장과 Catalog preset 지원 |
| Processing | Bayer/X-Trans RAW decode, 줄 단위 Develop와 8채널 HSL, color transform와 JPEG/PNG/TIFF output 지원 |
| Batch Export | 사진별 recipe와 Local Mask 적용, 원본 크기·가용 memory를 고려하는 Local admission |
| Performance | 논리 thread 기반 CPU·동시 Export Auto, Manual 상한과 기존 25:75 공유 배분 |
| Local Mask | Linear/Radial과 Local EV, Desktop·MCP 기본 활성화 |
| Terminal CLI | RAW 한 장을 neutral processing 경로로 처리해 PNG로 기록 |
| MCP | Catalog/Project/Editor와 선택 사진의 bounded Local JPEG Export 제공 |
| Render Worker | Windows, Linux x64와 Linux ARM64에서 제한된 trusted-LAN workflow 검증 |
| Portable processing | Windows x64, Linux x64와 Linux ARM64에서 no-Qt build/test 제공 |

## 다음 제품 범위

### 편집과 표시

- 임의 각도 straighten과 before/after 비교
- Local Mask 종류 확대와 성능 최적화
- monitor별 ICC와 high-bit-depth display 검증
- 정밀/full-resolution preview 단계

### Catalog workflow

- 자동 저장 conflict 처리
- rating, flag, label과 filter
- adjustment copy/apply 보완
- disk thumbnail cache

### Export와 외부 사용

- CPU·동시 Export Auto와 memory 제한의 다양한 PC 환경 검증

- 고급 JPEG/TIFF/PNG option
- destination과 artifact publication 확장
- MCP Export 결과 조회 범위 보완
- Worker deployment와 storage workflow 보완

### Platform

- Linux Desktop의 배포 환경 검증 확대
- macOS frontend와 platform integration
- Windows/Linux ARM64 package 검증 확대

## 현재 지원하지 않는 범위

- Worker 인증/TLS와 public internet 운영
- 자동 Worker discovery와 multi-worker scheduling
- Lensfun lens correction
- HDR/panorama와 ML inference
- 독립 설치형 processing engine 또는 plugin SDK

현재 지원 범위와 설치·실행 방법은 [README.md](README.md), source 구조는 [architecture.md](architecture.md)를 참고해 주세요.
