#include "UDPLinkTest.h"

#include <QtNetwork/QHostAddress>
#include <QtNetwork/QUdpSocket>
#include <QtTest/QSignalSpy>
#include <QtTest/QTest>

#include "UDPLink.h"

static quint16 freeUdpPort()
{
    QUdpSocket probe;
    return probe.bind(QHostAddress::LocalHost, 0) ? probe.localPort() : 0;
}

void UDPLinkTest::_testKeepsReceivingAfterEmptyDatagram()
{
    const quint16 port = freeUdpPort();
    QVERIFY(port != 0);

    UDPConfiguration config(QStringLiteral("UDPLinkTest"));
    config.setLocalPort(port);

    UDPWorker worker(&config);
    worker.setupSocket();
    worker.connectLink();
    QVERIFY(worker.isConnected());

    QSignalSpy receivedSpy(&worker, &UDPWorker::dataReceived);
    const QByteArray telemetry = QByteArrayLiteral("telemetry");

    QUdpSocket vehicle;
    QCOMPARE(vehicle.writeDatagram(QByteArray(), QHostAddress::LocalHost, port), 0);
    QCOMPARE(vehicle.writeDatagram(telemetry, QHostAddress::LocalHost, port), telemetry.size());

    QTRY_COMPARE(receivedSpy.count(), 1);
    QCOMPARE(receivedSpy.first().first().toByteArray(), telemetry);
}

UT_REGISTER_TEST(UDPLinkTest, TestLabel::Unit, TestLabel::Comms)
