#include <QApplication>
#include <QByteArray>
#include <QDir>

#include <gtest/gtest.h>

// 목적: UI test용 QApplication을 생성하고 Google Test suite 실행
// 입력: argc: argument 개수, argv: argument 문자열 배열
// 출력: Google Test 종료 code
int main(int argc, char** argv)
{
    const QByteArray tempPath(FLEXRAW_UI_TEST_TEMP_PATH);
    if (!QDir().mkpath(QString::fromUtf8(tempPath)))
    {
        return 2;
    }
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
    {
        qputenv("QT_QPA_PLATFORM", QByteArrayLiteral("minimal"));
    }
    qputenv("QT_PLUGIN_PATH", QByteArray(FLEXRAW_UI_TEST_QT_PLUGIN_PATH));
    qputenv("TEMP", tempPath);
    qputenv("TMP", tempPath);
    qputenv("TMPDIR", tempPath);
    QApplication application(argc, argv);
    testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
