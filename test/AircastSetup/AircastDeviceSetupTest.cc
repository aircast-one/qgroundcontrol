/****************************************************************************
 *
 * (c) 2009-2024 QGROUNDCONTROL PROJECT <http://www.qgroundcontrol.org>
 *
 * QGroundControl is licensed according to the terms in the file
 * COPYING.md in the root of the source code directory.
 *
 ****************************************************************************/

#include "AircastDeviceSetupTest.h"

#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QRegularExpression>
#include <QtNetwork/QTcpServer>
#include <QtNetwork/QTcpSocket>
#include <QtTest/QTest>
#include <algorithm>

#include "LinkManager.h"
#include "LogManager.h"
#include "QGCApplication.h"
#include "QmlObjectListModel.h"
#include "SettingsManager.h"
#include "UDPLink.h"
#include "VideoSettings.h"

namespace {

class FakeAircastd : public QObject
{
public:
    FakeAircastd()
    {
        _server.listen(QHostAddress::LocalHost, 0);
        connect(&_server, &QTcpServer::newConnection, this, [this]() {
            QTcpSocket *socket = _server.nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, socket, [this, socket]() {
                const QString path = QString::fromUtf8(socket->readAll()).section(QLatin1Char(' '), 1, 1);
                const QByteArray body = routes.value(path);
                const QByteArray response = body.isNull()
                    ? QByteArrayLiteral("HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n")
                    : QByteArrayLiteral("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: ")
                        + QByteArray::number(body.size()) + QByteArrayLiteral("\r\nConnection: close\r\n\r\n") + body;
                socket->write(response);
                socket->disconnectFromHost();
            });
            connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
        });
    }

    QString hostWithPort() const { return QStringLiteral("127.0.0.1:%1").arg(_server.serverPort()); }

    void setDevice(const QStringList &cameras, const QStringList &telemetryEndpoints)
    {
        QJsonObject paths{{QStringLiteral("no-source"), QJsonObject{}}};
        for (const QString &camera : cameras) {
            paths.insert(camera, QJsonObject{{QStringLiteral("source"), QStringLiteral("rtsp://192.168.144.25:8554/main")}});
        }
        routes.insert(preV1Api ? QStringLiteral("/api/stream/config") : QStringLiteral("/api/v1/settings/media"),
                      QJsonDocument(QJsonObject{{QStringLiteral("paths"), paths}}).toJson(QJsonDocument::Compact));
        routes.insert(
            preV1Api ? QStringLiteral("/api/telemetry/config") : QStringLiteral("/api/v1/settings/telemetry"),
            QJsonDocument(QJsonObject{{QStringLiteral("baud"), 115200},
                                      {QStringLiteral("endpoints"), QJsonArray::fromStringList(telemetryEndpoints)}})
                .toJson(QJsonDocument::Compact));
    }

    QHash<QString, QByteArray> routes;
    bool preV1Api = false;

private:
    QTcpServer _server;
};

const QString kLinkName = QStringLiteral("Aircast 127.0.0.1");

QList<LinkConfiguration*> _aircastLinkConfigs()
{
    QList<LinkConfiguration*> found;
    QmlObjectListModel *configs = LinkManager::instance()->linkConfigurations();
    for (int i = 0; i < configs->count(); i++) {
        LinkConfiguration *config = qobject_cast<LinkConfiguration*>(configs->get(i));
        if (config && config->name() == kLinkName) {
            found.append(config);
        }
    }
    return found;
}

bool _aircastLinkAlive()
{
    const QList<SharedLinkInterfacePtr> links = LinkManager::instance()->links();
    return std::any_of(links.cbegin(), links.cend(), [](const SharedLinkInterfacePtr& link) {
        return link->linkConfiguration() && link->linkConfiguration()->name() == kLinkName;
    });
}

void _removeAircastLinkConfigs()
{
    for (LinkConfiguration *config : _aircastLinkConfigs()) {
        QTRY_VERIFY_WITH_TIMEOUT(config->link() && config->link()->isConnected(), 5000);
        LinkManager::instance()->removeConfiguration(config);
    }
    QTRY_VERIFY_WITH_TIMEOUT(!_aircastLinkAlive(), 5000);
}

void _applySetupDeepLink(const FakeAircastd &device)
{
    qgcApp()->handleDeepLink(QUrl(QStringLiteral("aircast-qgc://setup?host=%1").arg(device.hostWithPort())));
}

bool _setupMessageShown(const QRegularExpression& pattern)
{
    const QList<LogEntry> shown = LogManager::capturedMessages(QStringLiteral("API.QGCApplication.AppMessage"));
    return std::any_of(shown.cbegin(), shown.cend(),
                       [&pattern](const LogEntry& entry) { return pattern.match(entry.message).hasMatch(); });
}

}  // namespace

void AircastDeviceSetupTest::_configuresCamerasAndTelemetryFromDevice()
{
    FakeAircastd device;
    device.setDevice({QStringLiteral("cam1"), QStringLiteral("cam2")}, {QStringLiteral("udps:0.0.0.0:14550")});

    const QRegularExpression report(
        QStringLiteral("(?s)Set up from 127\\.0\\.0\\.1.*Video: showing cam1\\. Also in the camera list: "
                       "cam2\\..*Telemetry: connected over UDP 14550\\."));
    expectAppMessage(report);
    _applySetupDeepLink(device);
    QTRY_VERIFY_WITH_TIMEOUT(_setupMessageShown(report), 5000);
    verifyExpectedLogMessage();

    VideoSettings *videoSettings = SettingsManager::instance()->videoSettings();
    QTRY_COMPARE_WITH_TIMEOUT(videoSettings->rtspUrl()->rawValue().toString(), QStringLiteral("rtsp://127.0.0.1:8554/cam1"), 5000);
    QCOMPARE(videoSettings->videoSource()->rawValue().toString(), QString::fromUtf8(VideoSettings::videoSourceRTSP));
    QCOMPARE(videoSettings->primaryCameraName()->rawValue().toString(), QStringLiteral("cam1 (127.0.0.1)"));

    const QJsonArray extras = QJsonDocument::fromJson(videoSettings->extraVideoSources()->rawValue().toString().toUtf8()).array();
    QCOMPARE(extras.size(), 1);
    const QJsonObject extra = extras.first().toObject();
    QCOMPARE(extra.value(QStringLiteral("name")).toString(), QStringLiteral("cam2 (127.0.0.1)"));
    QCOMPARE(extra.value(QStringLiteral("source")).toString(), QString::fromUtf8(VideoSettings::videoSourceWebRTC));
    QCOMPARE(extra.value(QStringLiteral("url")).toString(), QStringLiteral("http://127.0.0.1:8889/cam2/whep"));

    QTRY_COMPARE_WITH_TIMEOUT(_aircastLinkConfigs().size(), 1, 5000);
    LinkConfiguration *linkConfig = _aircastLinkConfigs().first();
    QCOMPARE(linkConfig->type(), LinkConfiguration::TypeUdp);
    QVERIFY(linkConfig->isAutoConnect());
    QVERIFY(linkConfig->link());
    const UDPConfiguration *udpConfig = qobject_cast<UDPConfiguration*>(linkConfig);
    QVERIFY(udpConfig);
    QCOMPARE(udpConfig->hostList(), QStringList{QStringLiteral("127.0.0.1:14550")});
    QCOMPARE(udpConfig->localPort(), quint16(0));

    _removeAircastLinkConfigs();
}

void AircastDeviceSetupTest::_reapplyReplacesExistingLink()
{
    FakeAircastd device;
    device.setDevice({QStringLiteral("cam1")}, {QStringLiteral("udps:0.0.0.0:14550")});
    const QRegularExpression first(
        QStringLiteral("(?s)Video: showing cam1\\..*Telemetry: connected over UDP 14550\\."));
    expectAppMessage(first);
    _applySetupDeepLink(device);
    QTRY_VERIFY_WITH_TIMEOUT(_setupMessageShown(first), 5000);
    verifyExpectedLogMessage();
    QCOMPARE(_aircastLinkConfigs().size(), 1);

    device.setDevice({QStringLiteral("front")}, {QStringLiteral("udps:0.0.0.0:14551")});
    const QRegularExpression second(
        QStringLiteral("(?s)Video: showing front\\..*Telemetry: connected over UDP 14551\\."));
    expectAppMessage(second);
    _applySetupDeepLink(device);
    QTRY_VERIFY_WITH_TIMEOUT(_setupMessageShown(second), 5000);
    verifyExpectedLogMessage();

    VideoSettings *videoSettings = SettingsManager::instance()->videoSettings();
    QTRY_COMPARE_WITH_TIMEOUT(videoSettings->rtspUrl()->rawValue().toString(), QStringLiteral("rtsp://127.0.0.1:8554/front"), 5000);
    QTRY_COMPARE_WITH_TIMEOUT(_aircastLinkConfigs().size(), 1, 5000);
    const UDPConfiguration *udpConfig = qobject_cast<UDPConfiguration*>(_aircastLinkConfigs().first());
    QVERIFY(udpConfig);
    QTRY_COMPARE_WITH_TIMEOUT(udpConfig->hostList(), QStringList{QStringLiteral("127.0.0.1:14551")}, 5000);

    _removeAircastLinkConfigs();
}

void AircastDeviceSetupTest::_clientOnlyTelemetryEndpointCreatesNoLink()
{
    FakeAircastd device;
    device.setDevice({QStringLiteral("cam1")}, {QStringLiteral("udpc:10.0.0.5:14550")});

    const QRegularExpression report(QStringLiteral(
        "(?s)Video: showing cam1\\..*Telemetry: 127\\.0\\.0\\.1 offers no connection a ground station can open\\."));
    expectLogMessage("API.QGCApplication", QtWarningMsg, QRegularExpression(QStringLiteral("no udps/tcps telemetry endpoint")));
    expectAppMessage(report);
    _applySetupDeepLink(device);
    QTRY_VERIFY_WITH_TIMEOUT(_setupMessageShown(report), 5000);
    verifyExpectedLogMessage();
    verifyExpectedLogMessage();

    VideoSettings *videoSettings = SettingsManager::instance()->videoSettings();
    QCOMPARE(videoSettings->rtspUrl()->rawValue().toString(), QStringLiteral("rtsp://127.0.0.1:8554/cam1"));
    QCOMPARE(_aircastLinkConfigs().size(), 0);
}

void AircastDeviceSetupTest::_setsUpFromADeviceWithoutApiV1()
{
    FakeAircastd device;
    device.preV1Api = true;
    device.setDevice({QStringLiteral("cam1")}, {QStringLiteral("udps:0.0.0.0:14550")});

    const QRegularExpression report(
        QStringLiteral("(?s)Video: showing cam1\\..*Telemetry: connected over UDP 14550\\."));
    expectAppMessage(report);
    _applySetupDeepLink(device);
    QTRY_VERIFY_WITH_TIMEOUT(_setupMessageShown(report), 5000);
    verifyExpectedLogMessage();

    QCOMPARE(SettingsManager::instance()->videoSettings()->rtspUrl()->rawValue().toString(),
             QStringLiteral("rtsp://127.0.0.1:8554/cam1"));
    QTRY_COMPARE_WITH_TIMEOUT(_aircastLinkConfigs().size(), 1, 5000);

    _removeAircastLinkConfigs();
}

UT_REGISTER_TEST(AircastDeviceSetupTest, TestLabel::Unit)
