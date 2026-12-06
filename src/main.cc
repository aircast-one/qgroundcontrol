#include "QGCApplication.h"
#include "QGCCommandLineParser.h"
#include "LogManager.h"
#include "QGCLoggingCategory.h"
#include "Platform.h"

#include <QtCore/QUrl>

#ifdef Q_OS_ANDROID
    #include "AndroidInterface.h"
#endif

#ifdef QGC_UNITTEST_BUILD
    #include "UnitTestList.h"
#endif

QGC_LOGGING_CATEGORY_ON(MainLog, "Main")

int main(int argc, char *argv[])
{
    const auto args = QGCCommandLineParser::parse(argc, argv);
    if (const auto exitCode = QGCCommandLineParser::handleParseResult(args)) {
        return *exitCode;
    }

    if (const auto exitCode = Platform::initialize(argc, argv, args)) {
        return *exitCode;
    }

    QGCApplication app(argc, argv, args);

    if (const std::optional<QUrl> link = Platform::deepLinkArg(argc, argv)) {
        app.handleDeepLink(*link);
    }
#if !defined(Q_OS_ANDROID) && !defined(Q_OS_IOS)
    if (!args.allowMultiple && !args.runningUnitTests && !args.listTests) {
        Platform::receiveForwardedDeepLinks(&app, [&app](const QUrl& link) { app.handleDeepLink(link); });
    }
#endif

#ifdef Q_OS_ANDROID
    const QString androidDeepLink = AndroidInterface::getLaunchDeepLink();
    if (!androidDeepLink.isEmpty()) {
        app.handleDeepLink(QUrl(androidDeepLink));
    }
#endif

    LogManager::installHandler(args.logOutput);

    Platform::setupPostApp();

    app.init();

    LogManager::applyEnvironmentLogLevel();

    const auto run = [&]() -> int {
        using QGCCommandLineParser::AppMode;
        switch (QGCCommandLineParser::determineAppMode(args)) {
#ifdef QGC_UNITTEST_BUILD
        case AppMode::ListTests:
        case AppMode::Test:
            return QGCUnitTest::handleTestOptions(args);
#endif
        case AppMode::BootTest:
            if (!app.bootTestPassed()) {
                qCCritical(MainLog) << "Simple boot test failed";
                return EXIT_FAILURE;
            }
            qCInfo(MainLog) << "Simple boot test completed";
            return EXIT_SUCCESS;
        case AppMode::Gui:
            qCInfo(MainLog) << "Starting application event loop";
            return app.exec();
        }
        Q_UNREACHABLE();
    };

    const int exitCode = run();

    app.shutdown();

    qCInfo(MainLog) << "Exiting main";

    delete LogManager::instance();

    return exitCode;
}
