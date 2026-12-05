#pragma once

#include <QString>
#include <QStringList>

namespace flexraw::app
{

struct DesktopLaunchOptions
{
    bool localMaskEditingAvailable{false};
    QString isolatedProfileRoot;
};

// 목적: 명시한 검수 option만 App capability와 소유 profile 값으로 변환
// 입력: arguments — executable 이름을 포함한 Qt 처리 후 process arguments
// 출력: default-off 또는 검증된 opt-in 값; 잘못된 option은 invalid_argument
[[nodiscard]] DesktopLaunchOptions parseDesktopLaunchOptions(const QStringList& arguments);

}  // namespace flexraw::app
