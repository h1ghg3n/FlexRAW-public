#pragma once

#include <optional>

#include <QImage>
#include <QSize>
#include <QString>

#include "error.h"
#include "file_types.h"
#include "preview_source_binding.h"
#include "preview_source_grid.h"
#include "raw_file_reader.h"
#include "result.h"

namespace flexraw::core::preview {

using ThumbnailPreviewResult = types::Result<QImage, types::CoreError>;

struct PreviewSourceImage
{
    QImage image;
    // embedded RAW thumbnail에는 full source geometry를 추정하지 않는다.
    std::optional<QSize> sourceSize;
    std::optional<PreviewSourceGrid> sourceGrid;
    std::optional<PreviewSourceBinding> sourceBinding;
};

using PreviewSourceImageResult = types::Result<PreviewSourceImage, types::CoreError>;

// 목적: LibRaw thumbnail 데이터를 UI가 표시할 QImage로 변환하고 필요 시 downscale
// 입력: thumbnail: LibRaw에서 추출한 thumbnail 데이터, targetSize: 최대 preview 크기
// 출력: QImage 값 또는 구조화된 오류
[[nodiscard]] ThumbnailPreviewResult createThumbnailPreview(
    const raw::RawThumbnail& thumbnail,
    const QSize& targetSize);

// 목적: LibRaw full decode bitmap을 UI가 표시할 QImage로 변환하고 필요 시 downscale
// 입력: image: LibRaw가 현상한 bitmap 이미지, targetSize: 최대 preview 크기
// 출력: QImage 값 또는 구조화된 오류
[[nodiscard]] ThumbnailPreviewResult createStandardRawPreview(
    const raw::RawPreviewImage& image,
    const QSize& targetSize);

// 목적: 기존 RAW preview pixel에 decoder observation 기반의 full-frame sampling provenance 연결
// 입력: decoded raster와 targetSize; 원본 sourceFlip과 pendingOrientation은 서로 다른 의미
// 출력: 기존 image/sourceSize 및 증명 가능한 optional source grid 또는 decode 오류
[[nodiscard]] PreviewSourceImageResult createStandardRawPreviewSource(const raw::RawPreviewImage& image,
                                                                      const QSize& targetSize);

// 목적: RAW 파일의 embedded thumbnail을 추출해 UI용 QImage preview 생성
// 입력: filePath: 열 RAW 파일 경로, targetSize: 최대 preview 크기
// 출력: QImage 값 또는 구조화된 오류
[[nodiscard]] ThumbnailPreviewResult loadRawThumbnailPreview(const QString& filePath, const QSize& targetSize);

// 목적: RAW 파일을 표준 preview 품질로 full decode해 UI용 QImage 생성
// 입력: filePath: 열 RAW 파일 경로, targetSize: 최대 preview 크기
// 출력: QImage 값 또는 구조화된 오류
[[nodiscard]] ThumbnailPreviewResult loadStandardRawPreview(const QString& filePath, const QSize& targetSize);

// 목적: catalog 파일 종류에 맞는 lightweight preview를 생성
// 입력: file: preview를 생성할 지원 파일 정보, targetSize: 최대 preview 크기
// 출력: QImage 값 또는 구조화된 오류
[[nodiscard]] ThumbnailPreviewResult loadFilePreview(const types::FileDescriptor& file, const QSize& targetSize);

// 목적: standard RAW preview와 source orientation 적용 후 full pixel geometry를 함께 생성
// 입력: filePath: 열 RAW 파일 경로, targetSize: 최대 preview 크기
// 출력: downscale된 image와 full source 크기 또는 구조화된 오류
[[nodiscard]] PreviewSourceImageResult loadStandardRawPreviewSource(
    const QString& filePath,
    const QSize& targetSize);

// 목적: catalog 파일의 preview와 정확히 확인 가능한 source pixel geometry를 함께 생성
// 입력: file: preview를 생성할 지원 파일 정보, targetSize: 최대 preview 크기
// 출력: downscale된 image와 optional source 크기 또는 구조화된 오류
[[nodiscard]] PreviewSourceImageResult loadFilePreviewSource(
    const types::FileDescriptor& file,
    const QSize& targetSize);

// 목적: bounded source-detail processing을 위해 file의 orientation 적용 full raster를 transient decode
// 입력: file: full-resolution decode할 지원 file 정보
// 출력: downscale하지 않은 image와 정확한 source 크기 또는 구조화된 오류
[[nodiscard]] PreviewSourceImageResult loadFullFilePreviewSource(const types::FileDescriptor& file);

// 목적: Standard용 raster를 decoder observation 기반 exact grid와 함께 decode
// 입력: raster descriptor와 positive target 크기
// 출력: orientation 적용 proxy/full geometry 또는 typed unsupported/decode 오류
[[nodiscard]] PreviewSourceImageResult loadStandardRasterPreviewSource(const types::FileDescriptor& file,
                                                                       const QSize& targetSize);

// 목적: native Detail용 raster를 같은 verified orientation 규칙으로 full decode
// 입력: raster descriptor
// 출력: full oriented pixels/grid 또는 typed 오류
[[nodiscard]] PreviewSourceImageResult loadFullRasterPreviewSource(const types::FileDescriptor& file);

} // namespace flexraw::core::preview
