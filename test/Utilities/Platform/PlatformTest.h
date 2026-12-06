#pragma once

#include "UnitTest.h"

/// Tests for Platform utilities (safety checks, environment setup)
class PlatformTest : public UnitTest
{
    Q_OBJECT

private slots:
#if !defined(Q_OS_ANDROID) && !defined(Q_OS_IOS)
    void _testCheckSingleInstanceAllowMultiple();
    void _testCheckSingleInstanceBlocks();
    void _testForwardedDeepLinkReachesRunningInstance();
#endif

#if defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
    void _testIsRunningAsRootNormal();
#endif

#if defined(QGC_UNITTEST_BUILD)
    void _testInitializeSetsUnitTestEnvironment();
#endif
    void _testDeepLinkArgFindsLink();
};
