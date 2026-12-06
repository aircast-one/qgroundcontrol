#include "PlatformTest.h"

#include <QtCore/QByteArray>
#include <QtCore/QCoreApplication>
#include <QtCore/QUrl>

#include "Fixtures/RAIIFixtures.h"
#include "Platform.h"
#include "QGCCommandLineParser.h"
#include "UnitTest.h"
#include "qgc_version.h"

#if !defined(Q_OS_ANDROID) && !defined(Q_OS_IOS)
void PlatformTest::_testCheckSingleInstanceAllowMultiple()
{
    QVERIFY(Platform::checkSingleInstance(true));
    QVERIFY(Platform::checkSingleInstance(true));
    QVERIFY(Platform::checkSingleInstance(true));
}

void PlatformTest::_testCheckSingleInstanceBlocks()
{
    const QString lockKey = QStringLiteral("%1 RunGuardKey").arg(QLatin1String(QGC_APP_NAME));
    TestFixtures::SingleInstanceLockFixture heldLock(lockKey);
    if (!heldLock.isLocked()) {
        QSKIP("Single-instance lock is already held by another process.");
    }

    QVERIFY(!Platform::checkSingleInstance(false));
}

void PlatformTest::_testForwardedDeepLinkReachesRunningInstance()
{
    const QString serverName = QStringLiteral("/tmp/qgc-deeplink-%1").arg(QCoreApplication::applicationPid());
    const QUrl link(QStringLiteral("aircast-qgc://setup?host=pi4.local"));
    QVERIFY(!Platform::forwardDeepLink(link, serverName));

    QObject owner;
    QUrl received;
    Platform::receiveForwardedDeepLinks(
        &owner, [&received](const QUrl& forwarded) { received = forwarded; }, serverName);
    QVERIFY(Platform::forwardDeepLink(link, serverName));
    QTRY_COMPARE_WITH_TIMEOUT(received, link, 5000);
}
#endif
#if defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
void PlatformTest::_testIsRunningAsRootNormal()
{
    QVERIFY2(!Platform::isRunningAsRoot(), "Tests should not be run as root. Running QGC as root is dangerous.");
}
#endif

#if defined(QGC_UNITTEST_BUILD)
void PlatformTest::_testInitializeSetsUnitTestEnvironment()
{
    TestFixtures::EnvVarFixture restoreConsole("QT_ASSUME_STDERR_HAS_CONSOLE");
    TestFixtures::EnvVarFixture restoreLogging("QT_FORCE_STDERR_LOGGING");
    TestFixtures::EnvVarFixture restoreQpa("QT_QPA_PLATFORM");

    (void) qunsetenv("QT_ASSUME_STDERR_HAS_CONSOLE");
    (void) qunsetenv("QT_FORCE_STDERR_LOGGING");
    (void) qunsetenv("QT_QPA_PLATFORM");

    QGCCommandLineParser::CommandLineParseResult args;
    args.runningUnitTests = true;
    args.allowMultiple = true;

    char appName[] = "qgc-unit-test";
    char *argv[] = { appName };
    const std::optional<int> initResult = Platform::initialize(1, argv, args);

    QVERIFY(!initResult.has_value());
    QCOMPARE(qgetenv("QT_ASSUME_STDERR_HAS_CONSOLE"), QByteArray("1"));
    QCOMPARE(qgetenv("QT_FORCE_STDERR_LOGGING"), QByteArray("1"));
    QCOMPARE(qgetenv("QT_QPA_PLATFORM"), QByteArray("offscreen"));
}
#endif

void PlatformTest::_testDeepLinkArgFindsLink()
{
    char app[] = "AircastQGC";
    char option[] = "--logging:API.QGCApplication";
    char link[] = "aircast-qgc://setup?host=pi4.local";
    char* argv[] = {app, option, link};
    QCOMPARE(Platform::deepLinkArg(3, argv).value_or(QUrl()),
             QUrl(QStringLiteral("aircast-qgc://setup?host=pi4.local")));
    QVERIFY(!Platform::deepLinkArg(2, argv));
    char* linkAsProgram[] = {link};
    QVERIFY(!Platform::deepLinkArg(1, linkAsProgram));
}

UT_REGISTER_TEST(PlatformTest, TestLabel::Unit, TestLabel::Utilities)
