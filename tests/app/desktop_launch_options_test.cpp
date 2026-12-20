#include <stdexcept>

#include <QDir>
#include <QFileInfo>
#include <QTemporaryDir>

#include <gtest/gtest.h>

#include "desktop_launch_options.h"

namespace flexraw::app
{
namespace
{

TEST(DesktopLaunchOptionsTest, DefaultOnAndUnrelatedArgumentsUseSharedProfile)
{
    for (const auto& arguments : {QStringList{},
                                  QStringList{QStringLiteral("flexraw")},
                                  QStringList{QStringLiteral("flexraw"),
                                              QStringLiteral("photo.raw"),
                                              QStringLiteral("--unrelated"),
                                              QStringLiteral("--local-mask-review-profile-other=ignored")}})
    {
        const auto actual = parseDesktopLaunchOptions(arguments);
        EXPECT_TRUE(actual.localMaskEditingAvailable);
        EXPECT_TRUE(actual.isolatedProfileRoot.isEmpty());
    }
}

TEST(DesktopLaunchOptionsTest, ExplicitProfileSupportsBothFormsWithoutCreatingStorage)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString profile = directory.filePath(QStringLiteral("검수 profile/child/../profile"));
    const QString expected = QDir::cleanPath(profile);
    for (const auto& arguments :
         {QStringList{QStringLiteral("flexraw"), QStringLiteral("--local-mask-review-profile"), profile},
          QStringList{QStringLiteral("flexraw"), QStringLiteral("--local-mask-review-profile=") + profile}})
    {
        const auto actual = parseDesktopLaunchOptions(arguments);
        EXPECT_TRUE(actual.localMaskEditingAvailable);
        EXPECT_EQ(actual.isolatedProfileRoot, expected);
        EXPECT_FALSE(QFileInfo::exists(expected));
    }
}

TEST(DesktopLaunchOptionsTest, MissingEmptyRelativeAndDuplicateProfilesFailBeforeProductStartup)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString profile = directory.filePath(QStringLiteral("review"));
    const QString option = QStringLiteral("--local-mask-review-profile");
    for (const auto& arguments :
         {QStringList{QStringLiteral("flexraw"), option},
          QStringList{QStringLiteral("flexraw"), option, QString{}},
          QStringList{QStringLiteral("flexraw"), option + QLatin1Char('=')},
          QStringList{QStringLiteral("flexraw"), option, QStringLiteral("relative-profile")},
          QStringList{QStringLiteral("flexraw"), option, QStringLiteral("--another")},
          QStringList{QStringLiteral("flexraw"), option, profile, option, profile},
          QStringList{QStringLiteral("flexraw"), option + QLatin1Char('=') + profile, option, profile}})
    {
        EXPECT_THROW((void)parseDesktopLaunchOptions(arguments), std::invalid_argument);
        EXPECT_FALSE(QFileInfo::exists(profile));
    }
}

TEST(DesktopLaunchOptionsTest, PositionalSeparatorIgnoresLaunchOptions)
{
    const auto actual = parseDesktopLaunchOptions({QStringLiteral("flexraw"),
                                                   QStringLiteral("--"),
                                                   QStringLiteral("--local-mask-review-profile"),
                                                   QDir::rootPath(),
                                                   QStringLiteral("--disable-local-masks")});
    EXPECT_TRUE(actual.localMaskEditingAvailable);
    EXPECT_TRUE(actual.isolatedProfileRoot.isEmpty());
}

TEST(DesktopLaunchOptionsTest, DisableOptionTurnsMasksOffAloneOrWithReviewProfile)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString profile = QDir::cleanPath(directory.filePath(QStringLiteral("review")));
    const QString disable = QStringLiteral("--disable-local-masks");

    const auto alone = parseDesktopLaunchOptions({QStringLiteral("flexraw"), disable});
    EXPECT_FALSE(alone.localMaskEditingAvailable);
    EXPECT_TRUE(alone.isolatedProfileRoot.isEmpty());

    for (const auto& arguments :
         {QStringList{QStringLiteral("flexraw"), disable, QStringLiteral("--local-mask-review-profile"), profile},
          QStringList{QStringLiteral("flexraw"), QStringLiteral("--local-mask-review-profile=") + profile, disable}})
    {
        const auto actual = parseDesktopLaunchOptions(arguments);
        EXPECT_FALSE(actual.localMaskEditingAvailable);
        EXPECT_EQ(actual.isolatedProfileRoot, profile);
        EXPECT_FALSE(QFileInfo::exists(profile));
    }
}

TEST(DesktopLaunchOptionsTest, DuplicateDisableOptionFailsBeforeProductStartup)
{
    const QString disable = QStringLiteral("--disable-local-masks");
    EXPECT_THROW((void)parseDesktopLaunchOptions({QStringLiteral("flexraw"), disable, disable}),
                 std::invalid_argument);
}

}  // namespace
}  // namespace flexraw::app
