#include "desktop_launch_options.h"

#include <stdexcept>

#include <QDir>
#include <QFileInfo>

namespace flexraw::app
{

// 목적: 기본 Mask capability에 opt-out과 독립 검수 profile option을 적용
// 입력: arguments — executable 이름을 포함한 Qt 처리 후 process arguments
// 출력: default-on 또는 opt-out 값과 검증된 profile; 잘못된 option은 invalid_argument
DesktopLaunchOptions parseDesktopLaunchOptions(const QStringList& arguments)
{
    const QString option = QStringLiteral("--local-mask-review-profile");
    const QString prefix = option + QLatin1Char('=');
    const QString disableOption = QStringLiteral("--disable-local-masks");
    DesktopLaunchOptions result;
    bool disabled = false;
    for (qsizetype index = 1; index < arguments.size(); ++index)
    {
        const QString& argument = arguments[index];
        if (argument == QStringLiteral("--"))
            break;
        if (argument == disableOption)
        {
            if (disabled)
                throw std::invalid_argument("Local masks may be disabled only once.");
            disabled = true;
            continue;
        }
        if (argument != option && !argument.startsWith(prefix))
            continue;
        if (!result.isolatedProfileRoot.isEmpty())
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
        result.isolatedProfileRoot = QDir::cleanPath(info.absoluteFilePath());
    }
    result.localMaskEditingAvailable = !disabled;
    return result;
}

}  // namespace flexraw::app
