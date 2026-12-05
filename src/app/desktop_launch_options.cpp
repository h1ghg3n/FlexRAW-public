#include "desktop_launch_options.h"

#include <stdexcept>

#include <QDir>
#include <QFileInfo>

namespace flexraw::app
{

// 목적: 명시한 검수 option만 App capability와 소유 profile 값으로 변환
// 입력: arguments — executable 이름을 포함한 Qt 처리 후 process arguments
// 출력: default-off 또는 검증된 opt-in 값; 잘못된 option은 invalid_argument
DesktopLaunchOptions parseDesktopLaunchOptions(const QStringList& arguments)
{
    const QString option = QStringLiteral("--local-mask-review-profile");
    const QString prefix = option + QLatin1Char('=');
    DesktopLaunchOptions result;
    for (qsizetype index = 1; index < arguments.size(); ++index)
    {
        const QString& argument = arguments[index];
        if (argument == QStringLiteral("--"))
            break;
        if (argument != option && !argument.startsWith(prefix))
            continue;
        if (result.localMaskEditingAvailable)
            throw std::invalid_argument("Local mask review profile may be specified only once.");

        QString profile;
        if (argument.startsWith(prefix))
            profile = argument.mid(prefix.size());
        else if (index + 1 < arguments.size() && !arguments[index + 1].startsWith(QStringLiteral("--")))
            profile = arguments[++index];
        else
            throw std::invalid_argument("Local mask review requires an absolute profile directory.");

        const QFileInfo info(profile);
        if (profile.isEmpty() || !info.isAbsolute())
            throw std::invalid_argument("Local mask review requires an absolute profile directory.");
        result.localMaskEditingAvailable = true;
        result.isolatedProfileRoot = QDir::cleanPath(info.absoluteFilePath());
    }
    return result;
}

}  // namespace flexraw::app
