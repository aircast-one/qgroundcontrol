#include "OtlpLogExporterTest.h"

#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtNetwork/QTcpServer>
#include <QtNetwork/QTcpSocket>

#include "OtlpLogExporter.h"

namespace {

LogEntry entryAt(LogEntry::Level level, const QString& message)
{
    LogEntry entry;
    entry.timestamp = QDateTime::fromMSecsSinceEpoch(1790085600123LL, QTimeZone::UTC);
    entry.level = level;
    entry.category = QStringLiteral("VideoManager.GstVideoReceiver");
    entry.message = message;
    entry.file = QStringLiteral("GstVideoReceiver.cc");
    entry.function = QStringLiteral("start");
    entry.line = 42;
    return entry;
}

class FakeHttp : public QObject
{
public:
    FakeHttp()
    {
        _server.listen(QHostAddress::LocalHost, 0);
        (void) connect(&_server, &QTcpServer::newConnection, this, [this]() {
            QTcpSocket* socket = _server.nextPendingConnection();
            (void) connect(socket, &QTcpSocket::readyRead, socket, [this, socket]() {
                const QByteArray request = socket->readAll();
                if (socket->property("answered").toBool()) {
                    return;
                }
                socket->setProperty("answered", true);
                requests.append(request);
                const QString route = QString::fromUtf8(request).section(QLatin1Char(' '), 0, 1);
                const QPair<int, QByteArray> reply = routes.value(route, {404, QByteArray()});
                socket->write(QByteArrayLiteral("HTTP/1.1 ") + QByteArray::number(reply.first) +
                              QByteArrayLiteral(" X\r\nContent-Type: application/json\r\nContent-Length: ") +
                              QByteArray::number(reply.second.size()) +
                              QByteArrayLiteral("\r\nConnection: close\r\n\r\n") + reply.second);
                socket->disconnectFromHost();
            });
            (void) connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
        });
    }

    QString hostWithPort() const { return QStringLiteral("127.0.0.1:%1").arg(_server.serverPort()); }

    QHash<QString, QPair<int, QByteArray>> routes;
    QList<QByteArray> requests;

private:
    QTcpServer _server;
};

}  // namespace

void OtlpLogExporterTest::_logsURL_data()
{
    QTest::addColumn<QString>("endpoint");
    QTest::addColumn<QString>("expected");

    QTest::newRow("bare host:port") << "otel.aircast.one:443" << "https://otel.aircast.one:443/v1/logs";
    QTest::newRow("bare host") << "otel.aircast.one" << "https://otel.aircast.one/v1/logs";
    QTest::newRow("plaintext grpc port") << "127.0.0.1:4317" << "http://127.0.0.1:4317/v1/logs";
    QTest::newRow("plaintext http port") << "127.0.0.1:4318" << "http://127.0.0.1:4318/v1/logs";
    QTest::newRow("explicit scheme") << "http://collector:8080" << "http://collector:8080/v1/logs";
    QTest::newRow("explicit path kept") << "https://collector/ingest/v1/logs" << "https://collector/ingest/v1/logs";
    QTest::newRow("whitespace") << "  otel.aircast.one:443  " << "https://otel.aircast.one:443/v1/logs";
    QTest::newRow("empty") << "" << "";
}

void OtlpLogExporterTest::_logsURL()
{
    QFETCH(QString, endpoint);
    QFETCH(QString, expected);
    QCOMPARE(OtlpLogExporter::logsURL(endpoint), expected);
}

void OtlpLogExporterTest::_severityMapping()
{
    QCOMPARE(OtlpLogExporter::severityNumber(LogEntry::Debug), 5);
    QCOMPARE(OtlpLogExporter::severityNumber(LogEntry::Info), 9);
    QCOMPARE(OtlpLogExporter::severityNumber(LogEntry::Warning), 13);
    QCOMPARE(OtlpLogExporter::severityNumber(LogEntry::Critical), 17);
    QCOMPARE(OtlpLogExporter::severityNumber(LogEntry::Fatal), 21);
    QCOMPARE(OtlpLogExporter::severityText(LogEntry::Critical), QStringLiteral("ERROR"));
}

void OtlpLogExporterTest::_payloadShape()
{
    OtlpLogExporter exporter;
    exporter.setIdentity(QStringLiteral("aircast-qgc"), QStringLiteral("5.5.0"), QStringLiteral("session-1"));

    const QByteArray body = exporter.buildPayload({entryAt(LogEntry::Warning, QStringLiteral("video stalled"))});
    const QJsonObject root = QJsonDocument::fromJson(body).object();

    const QJsonObject resourceLogs = root.value(QStringLiteral("resourceLogs")).toArray().at(0).toObject();
    const QJsonArray resourceAttrs =
        resourceLogs.value(QStringLiteral("resource")).toObject().value(QStringLiteral("attributes")).toArray();
    QVariantMap resource;
    for (const QJsonValue& kv : resourceAttrs) {
        resource.insert(
            kv.toObject().value(QStringLiteral("key")).toString(),
            kv.toObject().value(QStringLiteral("value")).toObject().value(QStringLiteral("stringValue")).toVariant());
    }
    QCOMPARE(resource.value(QStringLiteral("service.name")).toString(), QStringLiteral("aircast-qgc"));
    QCOMPARE(resource.value(QStringLiteral("service.version")).toString(), QStringLiteral("5.5.0"));
    QCOMPARE(resource.value(QStringLiteral("session.id")).toString(), QStringLiteral("session-1"));

    const QJsonObject record = resourceLogs.value(QStringLiteral("scopeLogs"))
                                   .toArray()
                                   .at(0)
                                   .toObject()
                                   .value(QStringLiteral("logRecords"))
                                   .toArray()
                                   .at(0)
                                   .toObject();
    QCOMPARE(record.value(QStringLiteral("severityNumber")).toInt(), 13);
    QCOMPARE(record.value(QStringLiteral("severityText")).toString(), QStringLiteral("WARN"));
    QCOMPARE(record.value(QStringLiteral("body")).toObject().value(QStringLiteral("stringValue")).toString(),
             QStringLiteral("video stalled"));
    QCOMPARE(record.value(QStringLiteral("timeUnixNano")).toString(), QStringLiteral("1790085600123000000"));

    QVariantMap attrs;
    for (const QJsonValue& kv : record.value(QStringLiteral("attributes")).toArray()) {
        const QJsonObject value = kv.toObject().value(QStringLiteral("value")).toObject();
        attrs.insert(kv.toObject().value(QStringLiteral("key")).toString(),
                     value.contains(QStringLiteral("intValue"))
                         ? value.value(QStringLiteral("intValue")).toVariant()
                         : value.value(QStringLiteral("stringValue")).toVariant());
    }
    QCOMPARE(attrs.value(QStringLiteral("log.category")).toString(), QStringLiteral("VideoManager.GstVideoReceiver"));
    QCOMPARE(attrs.value(QStringLiteral("code.lineno")).toString(), QStringLiteral("42"));
}

void OtlpLogExporterTest::_queueIsBoundedAndDropsTheOldest()
{
    OtlpLogExporter exporter;
    exporter.configure(QStringLiteral("127.0.0.1:65000"), QString(), true);

    for (int i = 0; i < 2100; ++i) {
        exporter.enqueue(entryAt(LogEntry::Info, QStringLiteral("line %1").arg(i)));
    }
    QCOMPARE(exporter.queued(), 2000);
    QVERIFY(exporter.dropped() > 0);
}

void OtlpLogExporterTest::_nothingIsQueuedWhileDisabled()
{
    OtlpLogExporter exporter;
    exporter.configure(QStringLiteral("otel.aircast.one:443"), QStringLiteral("t"), false);
    exporter.enqueue(entryAt(LogEntry::Critical, QStringLiteral("this stays home")));
    QCOMPARE(exporter.queued(), 0);

    exporter.configure(QStringLiteral("otel.aircast.one:443"), QStringLiteral("t"), true);
    exporter.enqueue(entryAt(LogEntry::Debug, QStringLiteral("chatter")));
    QCOMPARE(exporter.queued(), 0);
    exporter.enqueue(entryAt(LogEntry::Info, QStringLiteral("worth sending")));
    QCOMPARE(exporter.queued(), 1);
}

void OtlpLogExporterTest::_noKeyShipsWithTheApplication()
{
    OtlpLogExporter exporter;
    exporter.configure(QStringLiteral("otel.aircast.one:443"), QString(), true);
    QVERIFY(!exporter.hasCredential());

    exporter.configure(QStringLiteral("otel.example.com:443"), QStringLiteral("my-key"), true);
    QVERIFY(exporter.hasCredential());

    OtlpLogExporter paired;
    paired.configure(QStringLiteral("otel.aircast.one:443"), QString(), true);
    paired.setDeviceHost(QStringLiteral("guta-test.tail.ts.net"));
    QVERIFY(paired.hasCredential());
}

void OtlpLogExporterTest::_tokenComesFromThePairedDevice_data()
{
    QTest::addColumn<bool>("preV1Api");
    QTest::newRow("api v1 device") << false;
    QTest::newRow("pre-v1 device") << true;
}

void OtlpLogExporterTest::_tokenComesFromThePairedDevice()
{
    QFETCH(bool, preV1Api);
    FakeHttp device;
    FakeHttp collector;
    const QByteArray token = QByteArrayLiteral(R"({"token":"minted"})");
    if (preV1Api) {
        device.routes.insert(QStringLiteral("POST /api/v1/diagnostics/tokens"), {405, QByteArray()});
        device.routes.insert(QStringLiteral("GET /api/diagnostics/token"), {200, token});
    } else {
        device.routes.insert(QStringLiteral("POST /api/v1/diagnostics/tokens"), {200, token});
    }

    OtlpLogExporter exporter;
    exporter.configure(QStringLiteral("http://%1").arg(collector.hostWithPort()), QString(), true);
    exporter.setDeviceHost(device.hostWithPort());
    exporter.enqueue(entryAt(LogEntry::Info, QStringLiteral("worth sending")));
    exporter.flush();

    QTRY_COMPARE_WITH_TIMEOUT(collector.requests.size(), 1, 5000);
    QVERIFY(collector.requests.first().contains("Authorization: Bearer minted"));
}

UT_REGISTER_TEST_LIGHTWEIGHT(OtlpLogExporterTest, TestLabel::Unit, TestLabel::Utilities)
