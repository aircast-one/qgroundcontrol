#pragma once

#include "UnitTest.h"

class UDPLinkTest : public UnitTest
{
    Q_OBJECT

private slots:
    void _testKeepsReceivingAfterEmptyDatagram();
};
