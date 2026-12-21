#pragma once

#include <QString>
#include <QStringList>

namespace flexraw::app
{

struct DesktopLaunchOptions
{
    bool localMaskEditingAvailable{true};
    QString isolatedProfileRoot;
};

// 목적: 기본 Mask capability에 opt-out과 독립 검수 profile option을 적용
// 입력: arguments — executable 이름을 포함한 Qt 처리 후 process arguments
// 출력: default-on 또는 opt-out 값과 검증된 profile; 잘못된 option은 invalid_argument
[[nodiscard]] DesktopLaunchOptions parseDesktopLaunchOptions(const QStringList& arguments);

}  // namespace flexraw::app
