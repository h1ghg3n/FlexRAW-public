#pragma once

#include <memory>
#include <optional>

#include "runtime_resource_settings_client.h"

class QSettings;

namespace flexraw::runtime
{

class RuntimeResourceSettings final : public core::client::IRuntimeResourceSettingsClient
{
public:
    // 목적: Composition이 선택한 전용 저장 객체의 ownership과 일회성 override 획득
    // 입력: settings: non-null owned QSettings, overrides: 저장하지 않는 launch 의도
    // 출력: execution consumer를 아직 연결하지 않은 application-scoped 설정 owner
    explicit RuntimeResourceSettings(std::unique_ptr<QSettings> settings,
                                     core::client::RuntimeResourceLaunchOverrides overrides = {});

    // 목적: downstream Adapter 사용 종료 뒤 전용 저장 객체 정리
    // 입력: 없음
    // 출력: 없음
    ~RuntimeResourceSettings() override;

    // 목적: 저장 상태와 생성 시 고정한 startup 선택을 조회
    // 입력: 없음
    // 출력: ConfiguredOnly snapshot 또는 저장소/override 오류
    [[nodiscard]] core::client::RuntimeResourceSettingsResult resourceSettings() override;

    // 목적: 전체 사용자 choice를 하나의 versioned key로 저장
    // 입력: choice: 독립 profile/CPU/render 사용자 선택
    // 출력: 갱신된 snapshot 또는 validation/write 오류
    [[nodiscard]] core::client::RuntimeResourceSettingsResult saveResourceSettings(
        const core::client::RuntimeResourceSettingsChoice& choice) override;

private:
    // 목적: 명시적 save 재시도에서 QSettings의 sticky write error를 새 owned 객체로 분리
    // 입력: 없음
    // 출력: 같은 file/format을 사용하며 읽기 오류를 성공으로 숨기지 않는 저장 객체
    void reopenStorageAfterError();

    std::unique_ptr<QSettings> m_settings;
    core::client::RuntimeResourceLaunchOverrides m_overrides;
    std::optional<core::client::RuntimeResourceSettingsResult> m_snapshot;
};

}  // namespace flexraw::runtime
