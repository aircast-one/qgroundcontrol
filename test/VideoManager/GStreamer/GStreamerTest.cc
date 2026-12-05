#include "GStreamerTest.h"

#include "QGCLoggingCategory.h"

QGC_LOGGING_CATEGORY(GStreamerTestLog, "Video.GStreamer.GStreamerTest")

#ifdef QGC_GST_STREAMING

#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QLoggingCategory>
#include <QtCore/QRegularExpression>
#include <QtCore/QScopeGuard>
#include <QtCore/QStandardPaths>
#include <QtCore/QTemporaryDir>
#include <QtCore/QtEndian>
#include <QtNetwork/QUdpSocket>
#include <QtTest/QSignalSpy>
#include <atomic>
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>
#include <gst/video/videooverlay.h>
#include <memory>
#include <vector>

#include "Fact.h"
#include "Fixtures/RAIIFixtures.h"
#include "GStreamer.h"
#include "GStreamerHelpers.h"
#include "GStreamerLogging.h"
#include "GstVideoReceiver.h"
#include "LogManager.h"
#include "QGCVideoC.h"
#include "VideoBackend.h"

namespace {

constexpr GstClockTime kRecordingTestTimeout = 5 * GST_SECOND;

GstPadProbeReturn countBufferProbe([[maybe_unused]] GstPad* pad, GstPadProbeInfo* info, gpointer userData)
{
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER) {
        static_cast<std::atomic<int>*>(userData)->fetch_add(1, std::memory_order_relaxed);
    }
    return GST_PAD_PROBE_OK;
}

struct DemuxPadContext
{
    GstElement* parser = nullptr;
    std::atomic<bool> linked{false};
};

void linkH265DemuxPad([[maybe_unused]] GstElement* demux, GstPad* pad, gpointer userData)
{
    auto* context = static_cast<DemuxPadContext*>(userData);
    GstCaps* caps = gst_pad_get_current_caps(pad);
    if (!caps) {
        caps = gst_pad_query_caps(pad, nullptr);
    }
    if (!caps || gst_caps_is_any(caps) || gst_caps_is_empty(caps)) {
        gst_clear_caps(&caps);
        return;
    }

    bool isH265 = false;
    for (guint i = 0; i < gst_caps_get_size(caps); ++i) {
        if (gst_structure_has_name(gst_caps_get_structure(caps, i), "video/x-h265")) {
            isH265 = true;
            break;
        }
    }
    gst_clear_caps(&caps);
    if (!isH265) {
        return;
    }

    GstPad* sinkPad = gst_element_get_static_pad(context->parser, "sink");
    if (sinkPad) {
        context->linked.store(gst_pad_link(pad, sinkPad) == GST_PAD_LINK_OK, std::memory_order_relaxed);
        gst_clear_object(&sinkPad);
    }
}

bool waitForPipelineEos(GstElement* pipeline, QString& failure)
{
    GstBus* bus = gst_element_get_bus(pipeline);
    if (!bus) {
        failure = QStringLiteral("Pipeline has no bus");
        return false;
    }

    GstMessage* message = gst_bus_timed_pop_filtered(bus, kRecordingTestTimeout,
                                                     static_cast<GstMessageType>(GST_MESSAGE_EOS | GST_MESSAGE_ERROR));
    gst_clear_object(&bus);
    if (!message) {
        failure = QStringLiteral("Timed out waiting for EOS");
        return false;
    }

    const auto cleanup = qScopeGuard([&] { gst_message_unref(message); });
    if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_EOS) {
        return true;
    }

    GError* error = nullptr;
    gchar* debug = nullptr;
    gst_message_parse_error(message, &error, &debug);
    failure = QStringLiteral("%1 (%2)").arg(
        error ? QString::fromUtf8(error->message) : QStringLiteral("unknown GStreamer error"),
        debug ? QString::fromUtf8(debug) : QString());
    g_clear_error(&error);
    g_clear_pointer(&debug, g_free);
    return false;
}

GstFlowReturn pushAccessUnit(GstElement* appsrc, const QByteArray& bytes, GstClockTime timestamp)
{
    GstBuffer* buffer = gst_buffer_new_allocate(nullptr, static_cast<gsize>(bytes.size()), nullptr);
    if (!buffer) {
        return GST_FLOW_ERROR;
    }
    (void) gst_buffer_fill(buffer, 0, bytes.constData(), static_cast<gsize>(bytes.size()));
    GST_BUFFER_PTS(buffer) = timestamp;
    GST_BUFFER_DTS(buffer) = timestamp;
    GST_BUFFER_DURATION(buffer) = GST_SECOND / 4;
    return gst_app_src_push_buffer(GST_APP_SRC(appsrc), buffer);
}

struct RecordingOverlay
{
    GstElement parent;
    guintptr window;
};

struct RecordingOverlayClass
{
    GstElementClass parent;
};

void recordingOverlayInterfaceInit(GstVideoOverlayInterface* overlay)
{
    overlay->set_window_handle = [](GstVideoOverlay* self, guintptr window) {
        reinterpret_cast<RecordingOverlay*>(self)->window = window;
    };
}

G_DEFINE_TYPE_WITH_CODE(RecordingOverlay, recording_overlay, GST_TYPE_ELEMENT,
                        G_IMPLEMENT_INTERFACE(GST_TYPE_VIDEO_OVERLAY, recordingOverlayInterfaceInit))

void recording_overlay_class_init(RecordingOverlayClass*) {}

void recording_overlay_init(RecordingOverlay*) {}

RecordingOverlay* makeRecordingOverlay()
{
    return static_cast<RecordingOverlay*>(gst_object_ref_sink(g_object_new(recording_overlay_get_type(), nullptr)));
}

guintptr windowOf(void* window)
{
    return reinterpret_cast<guintptr>(window);
}

int playableFrames(const QByteArray& file)
{
    std::atomic<int> frames{0};
    GstElement* const pipeline =
        gst_parse_launch("filesrc name=file ! qtdemux ! h264parse ! fakesink name=played", nullptr);
    if (!pipeline) {
        return 0;
    }
    const auto teardown = qScopeGuard([pipeline] {
        (void) gst_element_set_state(pipeline, GST_STATE_NULL);
        gst_object_unref(pipeline);
    });
    GstElement* const source = gst_bin_get_by_name(GST_BIN(pipeline), "file");
    g_object_set(source, "location", file.constData(), nullptr);
    gst_object_unref(source);
    GstElement* const sink = gst_bin_get_by_name(GST_BIN(pipeline), "played");
    GstPad* const sinkPad = gst_element_get_static_pad(sink, "sink");
    (void) gst_pad_add_probe(sinkPad, GST_PAD_PROBE_TYPE_BUFFER, countBufferProbe, &frames, nullptr);
    gst_object_unref(sinkPad);
    gst_object_unref(sink);
    (void) gst_element_set_state(pipeline, GST_STATE_PLAYING);
    QString failure;
    (void) waitForPipelineEos(pipeline, failure);
    return frames.load();
}

QList<QByteArray> topLevelBoxes(const QByteArray& path)
{
    QFile file(QString::fromUtf8(path));
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    QList<QByteArray> boxes;
    for (qint64 offset = 0; offset + 8 <= file.size() && file.seek(offset);) {
        const QByteArray header = file.read(16);
        const quint64 compact = qFromBigEndian<quint32>(header.constData());
        const quint64 size =
            (compact == 1 && header.size() == 16) ? qFromBigEndian<quint64>(header.constData() + 8) : compact;
        boxes.append(header.mid(4, 4));
        if (size < 8) {
            break;
        }
        offset += static_cast<qint64>(size);
    }
    return boxes;
}

}  // namespace

void GStreamerTest::init()
{
#if defined(__SANITIZE_ADDRESS__) || (defined(__has_feature) && __has_feature(address_sanitizer))
    QSKIP("GStreamer init deadlocks under AddressSanitizer (bindtextdomain lock)");
#endif

    UnitTest::init();

    static const QRegularExpression sGLibTypeRe(
        QStringLiteral("cannot register existing type|"
                       "g_type_add_interface_static.*G_TYPE_IS_INSTANTIATABLE|"
                       "g_once_init_leave.*result != 0"));
    ignoreLogMessage("Video.GStreamer.GStreamerLogging", QtCriticalMsg, sGLibTypeRe);

    ignoreLogMessage("Video.GStreamer.GStreamerLogging", QtWarningMsg,
                     QRegularExpression(QStringLiteral("gpu-zerocopy.*can't be set after construction")));
    ignoreLogMessage("Video.GStreamer.HwBuffers.GstGlBridge", QtWarningMsg,
                     QRegularExpression(QStringLiteral("Qt GL context exposes neither EGL nor GLX")));

    if (!gst_is_initialized()) {
        GStreamer::prepareEnvironment();
        GStreamer::redirectGLibLogging();

        GError* error = nullptr;
        if (!gst_init_check(nullptr, nullptr, &error)) {
            const QString msg = error ? QString::fromUtf8(error->message) : QStringLiteral("unknown error");
            g_clear_error(&error);
            QSKIP(qPrintable(QStringLiteral("GStreamer unavailable: %1").arg(msg)));
        }
    }
}

void GStreamerTest::_testIsValidRtspUri()
{
    QVERIFY(GStreamer::isValidRtspUri("rtsp://127.0.0.1:8554/test"));
    QVERIFY(GStreamer::isValidRtspUri("rtsp://user:pass@10.0.0.1/stream"));
    QVERIFY(GStreamer::isValidRtspUri("rtspu://192.168.1.1:554/video"));
    QVERIFY(GStreamer::isValidRtspUri("rtspt://example.com/live"));

    QVERIFY(!GStreamer::isValidRtspUri(nullptr));
    QVERIFY(!GStreamer::isValidRtspUri(""));
    QVERIFY(!GStreamer::isValidRtspUri("not-a-uri"));
    QVERIFY(!GStreamer::isValidRtspUri("http://example.com"));
    QVERIFY(!GStreamer::isValidRtspUri("udp://127.0.0.1:5600"));
    QVERIFY(!GStreamer::isValidRtspUri("rtsp://"));
}

void GStreamerTest::_testIsHardwareDecoderFactory()
{
    GList* factories = gst_element_factory_list_get_elements(
        static_cast<GstElementFactoryListType>(GST_ELEMENT_FACTORY_TYPE_DECODER | GST_ELEMENT_FACTORY_TYPE_MEDIA_VIDEO),
        GST_RANK_NONE);
    if (!factories) {
        QSKIP("No video decoder factories available on this system");
    }

    int total = 0;
    int hwCount = 0;
    int swCount = 0;

    for (GList* node = factories; node != nullptr; node = node->next) {
        GstElementFactory* factory = GST_ELEMENT_FACTORY(node->data);
        QVERIFY(factory != nullptr);

        const gchar* name = gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory));
        QVERIFY(name != nullptr);

        if (GStreamer::isHardwareDecoderFactory(factory)) {
            ++hwCount;
        } else {
            ++swCount;
        }
        ++total;
    }

    qCDebug(GStreamerTestLog) << "Decoder factory classification:" << total << "total," << hwCount << "hardware,"
                              << swCount << "software";

    QVERIFY(total > 0);
    QVERIFY(swCount > 0);
    QVERIFY(!GStreamer::isHardwareDecoderFactory(nullptr));

    gst_plugin_feature_list_free(factories);
}

void GStreamerTest::_testSetCodecPrioritiesDefault()
{
    GStreamer::setCodecPriorities(GStreamer::ForceVideoDecoderDefault);

    GstRegistry* registry = gst_registry_get();
    QVERIFY(registry != nullptr);
}

void GStreamerTest::_testSetCodecPrioritiesDefaultPrefersMatchingD3DDecoder()
{
#ifndef Q_OS_WIN
    QSKIP("D3D decoder rank steering is Windows-only");
#else
    GstRegistry* registry = gst_registry_get();
    QVERIFY(registry != nullptr);

    auto lookup = [registry](const char* featureName) { return gst_registry_lookup_feature(registry, featureName); };

    GstPluginFeature* software = lookup("avdec_h265");
    GstPluginFeature* d3d11 = lookup("d3d11h265dec");
    GstPluginFeature* d3d12 = lookup("d3d12h265dec");
    if (!software || !d3d11 || !d3d12) {
        if (software) {
            gst_object_unref(software);
        }
        if (d3d11) {
            gst_object_unref(d3d11);
        }
        if (d3d12) {
            gst_object_unref(d3d12);
        }
        QSKIP("Required H.265 software/D3D decoder factories are not installed");
    }

    const guint oldSoftwareRank = gst_plugin_feature_get_rank(software);
    const guint oldD3D11Rank = gst_plugin_feature_get_rank(d3d11);
    const guint oldD3D12Rank = gst_plugin_feature_get_rank(d3d12);
    const auto restoreRanks = qScopeGuard([software, d3d11, d3d12, oldSoftwareRank, oldD3D11Rank, oldD3D12Rank]() {
        gst_plugin_feature_set_rank(software, oldSoftwareRank);
        gst_plugin_feature_set_rank(d3d11, oldD3D11Rank);
        gst_plugin_feature_set_rank(d3d12, oldD3D12Rank);
        gst_object_unref(software);
        gst_object_unref(d3d11);
        gst_object_unref(d3d12);
    });

    const QByteArray oldRhiBackend = qgetenv("QSG_RHI_BACKEND");
    qputenv("QSG_RHI_BACKEND", QByteArray("d3d11"));
    const auto restoreRhiEnv = qScopeGuard([oldRhiBackend]() {
        if (oldRhiBackend.isEmpty()) {
            qunsetenv("QSG_RHI_BACKEND");
        } else {
            qputenv("QSG_RHI_BACKEND", oldRhiBackend);
        }
    });

    gst_plugin_feature_set_rank(software, GST_RANK_PRIMARY + 1);
    gst_plugin_feature_set_rank(d3d11, GST_RANK_MARGINAL);
    gst_plugin_feature_set_rank(d3d12, GST_RANK_PRIMARY + 2);

    GStreamer::setCodecPriorities(GStreamer::ForceVideoDecoderDefault);

    const guint softwareRank = gst_plugin_feature_get_rank(software);
    const guint d3d11Rank = gst_plugin_feature_get_rank(d3d11);
    const guint d3d12Rank = gst_plugin_feature_get_rank(d3d12);

    QVERIFY2(d3d11Rank > softwareRank, "Default Windows D3D11 RHI must prefer d3d11h265dec over avdec_h265");
    QCOMPARE(d3d12Rank, static_cast<guint>(GST_RANK_NONE));
#endif
}

void GStreamerTest::_testSetCodecPrioritiesSkipsAbsentD3DDecoders()
{
#ifndef Q_OS_WIN
    QSKIP("D3D decoder rank steering is Windows-only");
#else
    GstRegistry* registry = gst_registry_get();
    QVERIFY(registry != nullptr);

    const QByteArray oldLoggingRules = qgetenv("QT_LOGGING_RULES");
    QLoggingCategory::setFilterRules(QStringLiteral("*.debug=false\nVideo.GStreamer.GStreamerHelpers.debug=true"));
    const auto restoreLoggingRules =
        qScopeGuard([oldLoggingRules]() { QLoggingCategory::setFilterRules(QString::fromUtf8(oldLoggingRules)); });

    LogManager::clearCapturedMessages();
    QVERIFY(!GStreamer::changeFeatureRank(registry, "__qgc_missing_d3d_decoder_for_test__", GST_RANK_NONE));

    const QList<LogEntry> helperMessages =
        LogManager::capturedMessages(QStringLiteral("Video.GStreamer.GStreamerHelpers"));
    for (const LogEntry& entry : helperMessages) {
        QVERIFY2(
            !entry.message.contains(QStringLiteral("Feature does not exist")),
            qPrintable(QStringLiteral("Optional D3D decoder factory was logged as a failure: %1").arg(entry.message)));
    }
#endif
}

void GStreamerTest::_testD3D12RhiDisablesGpuZeroCopySink()
{
#if !defined(Q_OS_WIN) || !defined(QGC_HAS_GST_D3D12_GPU_PATH)
    QSKIP("D3D12 sink policy is Windows D3D12-only");
#else
    const QByteArray oldRhiBackend = qgetenv("QSG_RHI_BACKEND");
    qputenv("QSG_RHI_BACKEND", QByteArray("d3d12"));
    const auto restoreRhiEnv = qScopeGuard([oldRhiBackend]() {
        if (oldRhiBackend.isEmpty()) {
            qunsetenv("QSG_RHI_BACKEND");
        } else {
            qputenv("QSG_RHI_BACKEND", oldRhiBackend);
        }
    });

    QVERIFY2(!VideoBackend::gpuZeroCopyAllowedForCurrentGraphicsApi(false, false),
             "D3D12 RHI must force the CPU sink path because gst-d3d12 cannot wrap Qt's ID3D12Device");
    QVERIFY(VideoBackend::gpuZeroCopyAllowedForCurrentGraphicsApi(false, true) == false);
    QVERIFY(VideoBackend::gpuZeroCopyAllowedForCurrentGraphicsApi(true, false) == false);

    qputenv("QSG_RHI_BACKEND", QByteArray("d3d11"));
    QVERIFY(VideoBackend::gpuZeroCopyAllowedForCurrentGraphicsApi(false, false));
#endif
}

void GStreamerTest::_testSetCodecPrioritiesSoftware()
{
    GStreamer::setCodecPriorities(GStreamer::ForceVideoDecoderSoftware);

    GList* factories = gst_element_factory_list_get_elements(
        static_cast<GstElementFactoryListType>(GST_ELEMENT_FACTORY_TYPE_DECODER | GST_ELEMENT_FACTORY_TYPE_MEDIA_VIDEO),
        GST_RANK_NONE);
    if (!factories) {
        QSKIP("No video decoder factories available on this system");
    }

    bool foundPrioritizedSoftware = false;
    for (GList* node = factories; node != nullptr; node = node->next) {
        GstElementFactory* factory = GST_ELEMENT_FACTORY(node->data);
        if (!factory)
            continue;

        if (!GStreamer::isHardwareDecoderFactory(factory)) {
            const guint rank = gst_plugin_feature_get_rank(GST_PLUGIN_FEATURE(factory));
            if (rank > GST_RANK_MARGINAL) {
                foundPrioritizedSoftware = true;
                break;
            }
        }
    }

    QVERIFY(foundPrioritizedSoftware);

    gst_plugin_feature_list_free(factories);
}

void GStreamerTest::_testSetCodecPrioritiesDefaultLeavesVideoToolboxBelowSoftware()
{
#ifdef Q_OS_MACOS
    GstElementFactory* vtdec = gst_element_factory_find("vtdec_hw");
    GstElementFactory* avdec = gst_element_factory_find("avdec_h265");
    if (!vtdec || !avdec) {
        gst_clear_object(&vtdec);
        gst_clear_object(&avdec);
        QSKIP("vtdec_hw/avdec_h265 unavailable");
    }
    gst_plugin_feature_set_rank(GST_PLUGIN_FEATURE(vtdec), GST_RANK_PRIMARY + 1);
    gst_plugin_feature_set_rank(GST_PLUGIN_FEATURE(avdec), GST_RANK_PRIMARY);
    GStreamer::setCodecPriorities(GStreamer::ForceVideoDecoderDefault);
    const guint vtdecRank = gst_plugin_feature_get_rank(GST_PLUGIN_FEATURE(vtdec));
    const guint avdecRank = gst_plugin_feature_get_rank(GST_PLUGIN_FEATURE(avdec));
    gst_object_unref(vtdec);
    gst_object_unref(avdec);
    QVERIFY2(vtdecRank < avdecRank,
             "VideoToolbox holds 16 H.265 frames before it outputs one; software decoding must win by default");
#else
    QSKIP("macOS only");
#endif
}

void GStreamerTest::_testSetCodecPrioritiesHardware()
{
    GStreamer::setCodecPriorities(GStreamer::ForceVideoDecoderHardware);

    GList* factories = gst_element_factory_list_get_elements(
        static_cast<GstElementFactoryListType>(GST_ELEMENT_FACTORY_TYPE_DECODER | GST_ELEMENT_FACTORY_TYPE_MEDIA_VIDEO),
        GST_RANK_NONE);
    if (!factories) {
        QSKIP("No video decoder factories available on this system");
    }

    for (GList* node = factories; node != nullptr; node = node->next) {
        GstElementFactory* factory = GST_ELEMENT_FACTORY(node->data);
        if (!factory)
            continue;

        if (!GStreamer::isHardwareDecoderFactory(factory)) {
            const guint rank = gst_plugin_feature_get_rank(GST_PLUGIN_FEATURE(factory));
            QCOMPARE(rank, static_cast<guint>(GST_RANK_NONE));
        }
    }

    gst_plugin_feature_list_free(factories);
}

void GStreamerTest::_testRedirectGLibLogging()
{
    GStreamer::redirectGLibLogging();

    ignoreLogMessage("Video.GStreamer.GStreamerLogging", QtDebugMsg,
                     QRegularExpression(QStringLiteral("GStreamerTest debug message")));
    expectLogMessage("Video.GStreamer.GStreamerLogging", QtWarningMsg,
                     QRegularExpression(QStringLiteral("GStreamerTest warning message")));
    g_log("TestDomain", G_LOG_LEVEL_DEBUG, "GStreamerTest debug message");
    g_log("TestDomain", G_LOG_LEVEL_WARNING, "GStreamerTest warning message");
    verifyExpectedLogMessage();
}

void GStreamerTest::_testConfigureDebugLoggingIsIdempotent()
{
    GStreamer::configureDebugLogging();
    GStreamer::configureDebugLogging();

    GST_DEBUG_CATEGORY_STATIC(qgcTestDebug);
    GST_DEBUG_CATEGORY_INIT(qgcTestDebug, "qgc-test-debug", 0, "QGC GStreamer test debug category");
    if (!qgcTestDebug) {
        QSKIP("GStreamer debug categories unavailable");
    }
    gst_debug_category_set_threshold(qgcTestDebug, GST_LEVEL_WARNING);

    expectLogMessage("Video.GStreamer.GStreamerAPI", QtWarningMsg,
                     QRegularExpression(QStringLiteral("idempotent configureDebugLogging probe")));
    gst_debug_log(qgcTestDebug, GST_LEVEL_WARNING, __FILE__, Q_FUNC_INFO, __LINE__, nullptr, "%s",
                  "idempotent configureDebugLogging probe");
    verifyExpectedLogMessage();

    gst_debug_category_set_threshold(qgcTestDebug, GST_LEVEL_NONE);
}

void GStreamerTest::_testVerifyRequiredPlugins()
{
    GstRegistry* registry = gst_registry_get();
    QVERIFY(registry != nullptr);

    GstPlugin* corePlugin = gst_registry_find_plugin(registry, "coreelements");
    QVERIFY2(corePlugin, "Required plugin not found: coreelements");
    gst_clear_object(&corePlugin);

    GstPlugin* parserPlugin = gst_registry_find_plugin(registry, "videoparsersbad");
    QVERIFY2(parserPlugin, "Required plugin not found: videoparsersbad");
    gst_clear_object(&parserPlugin);

    GList* plugins = gst_registry_get_plugin_list(registry);
    const int pluginCount = g_list_length(plugins);
    gst_plugin_list_free(plugins);
    QVERIFY2(pluginCount > 0, "GStreamer registry contains no plugins at all");

    GstElementFactory* playbinFactory = gst_element_factory_find("playbin");
    QVERIFY2(playbinFactory, "Required factory not found: playbin");
    gst_object_unref(playbinFactory);
}

void GStreamerTest::_testEnvironmentSetup()
{
    static constexpr const char* envVars[] = {
        "GIO_EXTRA_MODULES",
        "GIO_MODULE_DIR",
        "GIO_USE_VFS",
        "GST_PTP_HELPER",
        "GST_PTP_HELPER_1_0",
        "GST_PLUGIN_PATH",
        "GST_PLUGIN_PATH_1_0",
        "GST_PLUGIN_SYSTEM_PATH",
        "GST_PLUGIN_SYSTEM_PATH_1_0",
        "GST_PLUGIN_SCANNER",
        "GST_PLUGIN_SCANNER_1_0",
        "GST_REGISTRY_REUSE_PLUGIN_SCANNER",
        "GTK_PATH",
        "PYTHONHOME",
        "PYTHONPATH",
        "PYTHONUSERBASE",
        "VIRTUAL_ENV",
        "CONDA_PREFIX",
        "CONDA_DEFAULT_ENV",
        "PYTHONNOUSERSITE",
    };
    std::vector<TestFixtures::EnvVarFixture> envBackups;
    envBackups.reserve(std::size(envVars));
    for (const char* var : envVars) {
        envBackups.emplace_back(var);
        qunsetenv(var);
    }

    GStreamer::prepareEnvironment();

    for (const char* var :
         {"GST_PLUGIN_PATH", "GST_PLUGIN_PATH_1_0", "GST_PLUGIN_SYSTEM_PATH", "GST_PLUGIN_SYSTEM_PATH_1_0"}) {
        if (qEnvironmentVariableIsSet(var)) {
            const QString path = qEnvironmentVariable(var);
            const QStringList parts = path.split(QDir::listSeparator(), Qt::SkipEmptyParts);
            for (const QString& part : parts) {
                QVERIFY2(QDir(part).exists(),
                         qPrintable(QStringLiteral("%1 contains non-existent path: %2").arg(var, part)));
            }
        }
    }

    for (const char* var : {"GST_PLUGIN_SCANNER", "GST_PLUGIN_SCANNER_1_0"}) {
        if (qEnvironmentVariableIsSet(var)) {
            const QString path = qEnvironmentVariable(var);
            QVERIFY2(QFileInfo(path).isExecutable(),
                     qPrintable(QStringLiteral("%1 is not executable: %2").arg(var, path)));
        }
    }
}

void GStreamerTest::_testWritePipelineDotReturnsEmptyOnWriteFailure()
{
    if (QStandardPaths::writableLocation(QStandardPaths::CacheLocation).isEmpty()) {
        QSKIP("No writable cache location available");
    }

    const bool hadDumpDir = qEnvironmentVariableIsSet("GST_DEBUG_DUMP_DOT_DIR");
    const QByteArray oldDumpDir = qgetenv("GST_DEBUG_DUMP_DOT_DIR");
    qunsetenv("GST_DEBUG_DUMP_DOT_DIR");
    const auto restoreDumpDir = qScopeGuard([&] {
        if (hadDumpDir) {
            qputenv("GST_DEBUG_DUMP_DOT_DIR", oldDumpDir);
        } else {
            qunsetenv("GST_DEBUG_DUMP_DOT_DIR");
        }
    });

    GstElement* pipeline = gst_pipeline_new("dot-write-failure-test");
    QVERIFY(pipeline);
    const auto cleanup = qScopeGuard([&] { gst_object_unref(pipeline); });

    const QString path = GStreamer::writePipelineDot(pipeline, "missing-dir/pipeline");
    QVERIFY2(path.isEmpty(), qPrintable(QStringLiteral("Expected empty path for failed dot write, got %1").arg(path)));
}

void GStreamerTest::_testCompleteInit()
{
    GStreamer::redirectGLibLogging();
    const bool result = GStreamer::completeInit();
    QVERIFY2(result, "GStreamer::completeInit() failed");

    GstRegistry* registry = gst_registry_get();
    QVERIFY(registry);

    GstPlugin* qgcPlugin = gst_registry_find_plugin(registry, "qgc");
    QVERIFY2(qgcPlugin, "Static plugin 'qgc' not registered after completeInit()");
    gst_clear_object(&qgcPlugin);

    GstElementFactory* sinkFactory = gst_element_factory_find("appsink");
    QVERIFY2(sinkFactory, "Factory 'appsink' not found after completeInit()");
    gst_object_unref(sinkFactory);

    GstElementFactory* binFactory = gst_element_factory_find("qgcvideosinkbin");
    QVERIFY2(binFactory, "Factory 'qgcvideosinkbin' not found after completeInit()");
    gst_object_unref(binFactory);
}

void GStreamerTest::_testCreateVideoReceiver()
{
    std::unique_ptr<VideoReceiver> receiver(GStreamer::createVideoReceiver(nullptr));
    QVERIFY2(receiver, "GStreamer::createVideoReceiver() returned nullptr");
    QVERIFY(qobject_cast<GstVideoReceiver*>(receiver.get()));
}

void GStreamerTest::_testNativeSinkPlaysOnTheChannelItIsAttachedTo()
{
#ifdef Q_OS_ANDROID
    QSKIP("the Android native sink draws into a window and keeps no frames");
#endif
    qgc_video_stop(QGC_VIDEO_MAIN);
    qgc_video_stop(QGC_VIDEO_PIP);
    qgc_video_detach_appsink(QGC_VIDEO_MAIN);
    qgc_video_detach_appsink(QGC_VIDEO_PIP);
    GstElement* const pipeline = gst_pipeline_new(nullptr);
    GstElement* const source = gst_element_factory_make("videotestsrc", nullptr);
    GstElement* const sink = static_cast<GstElement*>(GStreamer::createNativeSink());
    QVERIFY(pipeline && source && sink);
    const auto teardown = qScopeGuard([pipeline] {
        (void) gst_element_set_state(pipeline, GST_STATE_NULL);
        gst_object_unref(pipeline);
        qgc_video_detach_appsink(QGC_VIDEO_MAIN);
        qgc_video_detach_appsink(QGC_VIDEO_PIP);
    });
    g_object_set(source, "is-live", TRUE, nullptr);
    gst_bin_add_many(GST_BIN(pipeline), source, sink, nullptr);
    QVERIFY(gst_element_link(source, sink));

    QVERIFY(GStreamer::attachNativeSink(sink, QGC_VIDEO_PIP));
    QVERIFY(gst_element_set_state(pipeline, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE);
    QTRY_VERIFY_WITH_TIMEOUT(qgc_video_frames(QGC_VIDEO_PIP) > 0, 5000);
    QCOMPARE(qgc_video_frames(QGC_VIDEO_MAIN), 0);

    QVERIFY(GStreamer::attachNativeSink(sink, QGC_VIDEO_MAIN));
    QCOMPARE(qgc_video_frames(QGC_VIDEO_PIP), 0);
    QTRY_VERIFY_WITH_TIMEOUT(qgc_video_frames(QGC_VIDEO_MAIN) > 1, 5000);
    const int64_t played = qgc_video_frames(QGC_VIDEO_MAIN);
    QVERIFY(GStreamer::attachNativeSink(sink, QGC_VIDEO_MAIN));
    QVERIFY(qgc_video_frames(QGC_VIDEO_MAIN) >= played);
    QCOMPARE(qgc_video_frames(QGC_VIDEO_PIP), 0);

    expectLogMessage("Video.GStreamer.GStreamer", QtCriticalMsg,
                     QRegularExpression(QStringLiteral("could not be attached to channel")));
    QVERIFY(!GStreamer::attachNativeSink(sink, QGC_VIDEO_CHANNELS));
    verifyExpectedLogMessage();
}

void GStreamerTest::_testASinkReplacedOnItsChannelStopsDrawingThere()
{
#ifdef Q_OS_ANDROID
    QSKIP("the Android native sink draws into a window and keeps no frames");
#endif
    std::atomic<int> rendered{0};
    GstElement* const pipeline = gst_pipeline_new(nullptr);
    GstElement* const source = gst_element_factory_make("videotestsrc", nullptr);
    GstElement* const sink = static_cast<GstElement*>(GStreamer::createNativeSink());
    GstElement* const replacement = static_cast<GstElement*>(GStreamer::createNativeSink());
    QVERIFY(pipeline && source && sink && replacement);
    (void) gst_object_ref_sink(replacement);
    const auto teardown = qScopeGuard([pipeline, replacement] {
        (void) gst_element_set_state(pipeline, GST_STATE_NULL);
        gst_object_unref(pipeline);
        qgc_video_detach_appsink(QGC_VIDEO_MAIN);
        gst_object_unref(replacement);
    });
    g_object_set(source, "is-live", TRUE, nullptr);
    gst_bin_add_many(GST_BIN(pipeline), source, sink, nullptr);
    QVERIFY(gst_element_link(source, sink));
    GstPad* const sinkPad = gst_element_get_static_pad(sink, "sink");
    (void) gst_pad_add_probe(
        sinkPad, GST_PAD_PROBE_TYPE_BUFFER,
        [](GstPad*, GstPadProbeInfo*, gpointer count) {
            static_cast<std::atomic<int>*>(count)->fetch_add(1);
            return GST_PAD_PROBE_OK;
        },
        &rendered, nullptr);
    gst_object_unref(sinkPad);

    QVERIFY(GStreamer::attachNativeSink(sink, QGC_VIDEO_MAIN));
    QVERIFY(gst_element_set_state(pipeline, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE);
    QTRY_VERIFY_WITH_TIMEOUT(qgc_video_frames(QGC_VIDEO_MAIN) > 0, 5000);

    QVERIFY(GStreamer::attachNativeSink(replacement, QGC_VIDEO_MAIN));
    QCOMPARE(qgc_video_frames(QGC_VIDEO_MAIN), 0);
    const int swapped = rendered.load();
    QTRY_VERIFY_WITH_TIMEOUT(rendered.load() > swapped + 3, 5000);
    QCOMPARE(qgc_video_frames(QGC_VIDEO_MAIN), 0);
}

void GStreamerTest::_testAnOverlaySinkLeavingAChannelLetsGoOfItsWindow()
{
    int mainWindow = 0;
    int pipWindow = 0;
    RecordingOverlay* const first = makeRecordingOverlay();
    RecordingOverlay* const second = makeRecordingOverlay();
    const auto teardown = qScopeGuard([first, second] {
        qgc_video_detach_appsink(QGC_VIDEO_MAIN);
        qgc_video_detach_appsink(QGC_VIDEO_PIP);
        (void) qgc_video_set_window(QGC_VIDEO_MAIN, nullptr);
        (void) qgc_video_set_window(QGC_VIDEO_PIP, nullptr);
        gst_object_unref(first);
        gst_object_unref(second);
    });
    QVERIFY(qgc_video_set_window(QGC_VIDEO_MAIN, &mainWindow));
    QVERIFY(qgc_video_set_window(QGC_VIDEO_PIP, nullptr));

    QVERIFY(qgc_video_attach_overlay(QGC_VIDEO_MAIN, first));
    QCOMPARE(first->window, windowOf(&mainWindow));

    QVERIFY(qgc_video_attach_overlay(QGC_VIDEO_PIP, first));
    QCOMPARE(first->window, windowOf(nullptr));

    QVERIFY(qgc_video_set_window(QGC_VIDEO_PIP, &pipWindow));
    QCOMPARE(first->window, windowOf(&pipWindow));

    QVERIFY(qgc_video_attach_overlay(QGC_VIDEO_PIP, second));
    QCOMPARE(first->window, windowOf(nullptr));
    QCOMPARE(second->window, windowOf(&pipWindow));

    QVERIFY(qgc_video_attach_overlay(QGC_VIDEO_MAIN, second));
    QCOMPARE(second->window, windowOf(&mainWindow));

    qgc_video_detach_appsink(QGC_VIDEO_MAIN);
    QCOMPARE(second->window, windowOf(nullptr));
    QVERIFY(qgc_video_set_window(QGC_VIDEO_MAIN, &mainWindow));
    QCOMPARE(second->window, windowOf(nullptr));
}

void GStreamerTest::_testStopEndsAPipelineWhoseUriWasCleared()
{
    QUdpSocket probe;
    QVERIFY(probe.bind(QHostAddress::LocalHost, 0));
    const quint16 port = probe.localPort();
    probe.close();

    GstVideoReceiver receiver;
    const auto running = [&receiver] {
        GstElement* const pipeline = receiver._acquirePipelineRef();
        if (pipeline) {
            gst_object_unref(pipeline);
        }
        return pipeline != nullptr;
    };
    QSignalSpy started(&receiver, &VideoReceiver::onStartComplete);
    QSignalSpy stopped(&receiver, &VideoReceiver::onStopComplete);

    receiver.setUri(QStringLiteral("udp://127.0.0.1:%1").arg(port));
    receiver.start(3);
    QTRY_COMPARE_WITH_TIMEOUT(started.count(), 1, 5000);
    QCOMPARE(started.first().first().value<VideoReceiver::STATUS>(), VideoReceiver::STATUS_OK);
    QVERIFY(running());

    receiver.setUri(QString());
    receiver.stop();
    QTRY_COMPARE_WITH_TIMEOUT(stopped.count(), 1, 5000);
    QVERIFY(!running());
}

void GStreamerTest::_testARecordingCutOffMidwayStillPlays()
{
    for (const char* factoryName : {"videotestsrc", "x264enc", "h264parse", "avdec_h264", "mp4mux", "qtdemux"}) {
        GstElementFactory* const factory = gst_element_factory_find(factoryName);
        if (!factory) {
            QSKIP(qPrintable(
                QStringLiteral("Required GStreamer factory is unavailable: %1").arg(QString::fromLatin1(factoryName))));
        }
        gst_object_unref(factory);
    }
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const QByteArray file = QDir(tempDir.path()).filePath(QStringLiteral("flight.mp4")).toUtf8();
    const auto teardown = qScopeGuard([] { qgc_video_stop(QGC_VIDEO_MAIN); });

    QVERIFY(qgc_video_start(QGC_VIDEO_MAIN,
                            "videotestsrc is-live=true ! video/x-raw,width=320,height=240,framerate=30/1 "
                            "! x264enc tune=zerolatency key-int-max=15 ! h264parse ! tee name=nativerec "
                            "! queue ! avdec_h264 ! videoconvert ! appsink name=nativesink"));
    QVERIFY(qgc_video_start_recording(QGC_VIDEO_MAIN, file.constData(), VideoReceiver::FILE_FORMAT_MP4));

    QTRY_VERIFY_WITH_TIMEOUT(playableFrames(file) > 0, 10000);
    const int cutOff = playableFrames(file);

    qgc_video_stop_recording(QGC_VIDEO_MAIN);
    const QList<QByteArray> boxes = topLevelBoxes(file);
    QVERIFY2(!boxes.contains("moof"), qPrintable(QString::fromLatin1(boxes.join(' '))));
    QCOMPARE(boxes.last(), QByteArray("moov"));
    QVERIFY(playableFrames(file) >= cutOff);
}

void GStreamerTest::_testRecordingSinkAcceptsElementaryStreams_data()
{
    QTest::addColumn<QString>("capsString");
    QTest::addColumn<int>("format");

    constexpr const char* h264Caps = "video/x-h264,stream-format=byte-stream,alignment=au";
    constexpr const char* h265Caps = "video/x-h265,stream-format=byte-stream,alignment=au";

    QTest::newRow("h264-mkv") << QString::fromLatin1(h264Caps) << int(VideoReceiver::FILE_FORMAT_MKV);
    QTest::newRow("h264-mov") << QString::fromLatin1(h264Caps) << int(VideoReceiver::FILE_FORMAT_MOV);
    QTest::newRow("h264-mp4") << QString::fromLatin1(h264Caps) << int(VideoReceiver::FILE_FORMAT_MP4);
    QTest::newRow("h265-mkv") << QString::fromLatin1(h265Caps) << int(VideoReceiver::FILE_FORMAT_MKV);
    QTest::newRow("h265-mov") << QString::fromLatin1(h265Caps) << int(VideoReceiver::FILE_FORMAT_MOV);
    QTest::newRow("h265-mp4") << QString::fromLatin1(h265Caps) << int(VideoReceiver::FILE_FORMAT_MP4);
}

void GStreamerTest::_testRecordingSinkAcceptsElementaryStreams()
{
    QFETCH(QString, capsString);
    QFETCH(int, format);

    const auto fileFormat = static_cast<VideoReceiver::FILE_FORMAT>(format);
    const char* parserFactory = capsString.startsWith(QLatin1String("video/x-h265")) ? "h265parse" : "h264parse";
    const char* muxerFactory = (fileFormat == VideoReceiver::FILE_FORMAT_MKV)
                                   ? "matroskamux"
                                   : ((fileFormat == VideoReceiver::FILE_FORMAT_MOV) ? "qtmux" : "mp4mux");

    for (const char* factoryName : {"capsfilter", parserFactory, "splitmuxsink", muxerFactory}) {
        GstElementFactory* factory = gst_element_factory_find(factoryName);
        if (!factory) {
            QSKIP(qPrintable(
                QStringLiteral("Required GStreamer factory is unavailable: %1").arg(QString::fromLatin1(factoryName))));
        }
        gst_object_unref(factory);
    }

    const QByteArray capsUtf8 = capsString.toUtf8();
    GstCaps* inputCaps = gst_caps_from_string(capsUtf8.constData());
    QVERIFY(inputCaps);

    GstElement* source = nullptr;
    GstElement* sink = nullptr;
    bool linked = false;
    const auto cleanup = qScopeGuard([&]() {
        if (linked) {
            gst_element_unlink(source, sink);
        }
        gst_clear_object(&sink);
        gst_clear_object(&source);
        gst_clear_caps(&inputCaps);
    });

    source = gst_element_factory_make("capsfilter", nullptr);
    QVERIFY(source);
    g_object_set(source, "caps", inputCaps, nullptr);

    sink = GstVideoReceiver::_makeFileSink(QStringLiteral("recording-test"), fileFormat, inputCaps);
    QVERIFY(sink);

    linked = gst_element_link(source, sink);
    QVERIFY2(linked, qPrintable(QStringLiteral("Recording sink rejected %1").arg(capsString)));
}

void GStreamerTest::_testRecordingSinkFinalizesMidStreamH265Mp4()
{
    for (const char* factoryName : {"appsrc", "h265parse", "tee", "queue", "fakesink", "valve", "splitmuxsink",
                                    "mp4mux", "filesrc", "qtdemux", "avdec_h265"}) {
        GstElementFactory* factory = gst_element_factory_find(factoryName);
        if (!factory) {
            QSKIP(qPrintable(
                QStringLiteral("Required GStreamer factory is unavailable: %1").arg(QString::fromLatin1(factoryName))));
        }
        gst_object_unref(factory);
    }

    const QByteArray initialAu = QByteArray::fromBase64(QByteArrayLiteral(
        "AAAAAUABDAH//wQIAAADAJgoAAADAAAeugJAAAAAAUIBAQQIAAADAJgoAAADAAAekAhBCKUt0lJhf/gACAALUGBgYEAAAAMAQ"
        "AAAAwECAAAAAUQBwHAwYBEgAAAAASgBrC2AE6/7X1g="));
    const QByteArray secondAu = QByteArray::fromBase64(QByteArrayLiteral("AAAAASgBrC2AE6/7X1g="));
    const QByteArray thirdAu = QByteArray::fromBase64(QByteArrayLiteral("AAAAASgBrCyAE6/7X1g="));
    QVERIFY(!initialAu.isEmpty());
    QVERIFY(!secondAu.isEmpty());
    QVERIFY(!thirdAu.isEmpty());

    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const QString outputPath = QDir(tempDir.path()).filePath(QStringLiteral("mid-stream.mp4"));

    GstElement* pipeline = gst_pipeline_new("mid-stream-recording-test");
    QVERIFY(pipeline);
    const auto pipelineCleanup = qScopeGuard([&] {
        (void) gst_element_set_state(pipeline, GST_STATE_NULL);
        gst_object_unref(pipeline);
    });

    GstElement* source = gst_element_factory_make("appsrc", nullptr);
    GstElement* upstreamParser = gst_element_factory_make("h265parse", nullptr);
    GstElement* tee = gst_element_factory_make("tee", nullptr);
    GstElement* displayQueue = gst_element_factory_make("queue", nullptr);
    GstElement* displaySink = gst_element_factory_make("fakesink", nullptr);
    GstElement* recorderQueue = gst_element_factory_make("queue", nullptr);
    GstElement* recorderValve = gst_element_factory_make("valve", nullptr);
    QVERIFY(source);
    QVERIFY(upstreamParser);
    QVERIFY(tee);
    QVERIFY(displayQueue);
    QVERIFY(displaySink);
    QVERIFY(recorderQueue);
    QVERIFY(recorderValve);

    GstCaps* sourceCaps =
        gst_caps_from_string("video/x-h265,stream-format=byte-stream,alignment=au,width=32,height=32,framerate=4/1");
    QVERIFY(sourceCaps);
    g_object_set(source, "caps", sourceCaps, "format", GST_FORMAT_TIME, nullptr);
    gst_clear_caps(&sourceCaps);
    g_object_set(upstreamParser, "config-interval", -1, nullptr);
    g_object_set(displaySink, "sync", FALSE, "async", FALSE, nullptr);
    g_object_set(recorderValve, "drop", TRUE, nullptr);
    gst_util_set_object_arg(G_OBJECT(recorderValve), "drop-mode", "forward-sticky-events");

    gst_bin_add_many(GST_BIN(pipeline), source, upstreamParser, tee, displayQueue, displaySink, recorderQueue,
                     recorderValve, nullptr);
    QVERIFY(gst_element_link_many(source, upstreamParser, tee, nullptr));
    QVERIFY(gst_element_link_many(tee, displayQueue, displaySink, nullptr));
    QVERIFY(gst_element_link_many(tee, recorderQueue, recorderValve, nullptr));

    std::atomic<int> displayedBuffers{0};
    GstPad* displayPad = gst_element_get_static_pad(displaySink, "sink");
    QVERIFY(displayPad);
    const gulong displayProbe =
        gst_pad_add_probe(displayPad, GST_PAD_PROBE_TYPE_BUFFER, countBufferProbe, &displayedBuffers, nullptr);
    QVERIFY(displayProbe != 0);
    const auto displayProbeCleanup = qScopeGuard([&] {
        gst_pad_remove_probe(displayPad, displayProbe);
        gst_clear_object(&displayPad);
    });

    QVERIFY(gst_element_set_state(pipeline, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE);
    QVERIFY(pushAccessUnit(source, initialAu, 0) == GST_FLOW_OK);
    QTRY_VERIFY_WITH_TIMEOUT(displayedBuffers.load(std::memory_order_relaxed) >= 1, 2000);

    GstPad* valveSrcPad = gst_element_get_static_pad(recorderValve, "src");
    QVERIFY(valveSrcPad);
    GstCaps* recordingCaps = gst_pad_get_current_caps(valveSrcPad);
    QVERIFY2(recordingCaps, "Closed recording valve did not preserve negotiated caps");

    GstElement* fileSink = GstVideoReceiver::_makeFileSink(outputPath, VideoReceiver::FILE_FORMAT_MP4, recordingCaps);
    gst_clear_caps(&recordingCaps);
    QVERIFY(fileSink);
    QVERIFY(gst_bin_add(GST_BIN(pipeline), fileSink));
    QVERIFY(gst_element_link(recorderValve, fileSink));
    QVERIFY(gst_element_sync_state_with_parent(fileSink));
    g_object_set(recorderValve, "drop", FALSE, nullptr);
    gst_clear_object(&valveSrcPad);

    QVERIFY(pushAccessUnit(source, secondAu, GST_SECOND / 4) == GST_FLOW_OK);
    QVERIFY(pushAccessUnit(source, thirdAu, GST_SECOND / 2) == GST_FLOW_OK);
    QVERIFY(gst_app_src_end_of_stream(GST_APP_SRC(source)) == GST_FLOW_OK);

    QString failure;
    QVERIFY2(waitForPipelineEos(pipeline, failure), qPrintable(failure));
    (void) gst_element_set_state(pipeline, GST_STATE_NULL);
    QVERIFY2(QFileInfo(outputPath).size() > 0, "Recording did not produce an MP4 file");

    GstElement* verifyPipeline = gst_pipeline_new("verify-mid-stream-recording");
    QVERIFY(verifyPipeline);
    const auto verifyCleanup = qScopeGuard([&] {
        (void) gst_element_set_state(verifyPipeline, GST_STATE_NULL);
        gst_object_unref(verifyPipeline);
    });

    GstElement* fileSource = gst_element_factory_make("filesrc", nullptr);
    GstElement* demux = gst_element_factory_make("qtdemux", nullptr);
    GstElement* verifyParser = gst_element_factory_make("h265parse", nullptr);
    GstElement* verifyDecoder = gst_element_factory_make("avdec_h265", nullptr);
    GstElement* verifySink = gst_element_factory_make("fakesink", nullptr);
    QVERIFY(fileSource);
    QVERIFY(demux);
    QVERIFY(verifyParser);
    QVERIFY(verifyDecoder);
    QVERIFY(verifySink);

    const QByteArray outputPathBytes = QFile::encodeName(outputPath);
    g_object_set(fileSource, "location", outputPathBytes.constData(), nullptr);
    g_object_set(verifySink, "sync", FALSE, "async", FALSE, nullptr);
    gst_bin_add_many(GST_BIN(verifyPipeline), fileSource, demux, verifyParser, verifyDecoder, verifySink, nullptr);
    QVERIFY(gst_element_link(fileSource, demux));
    QVERIFY(gst_element_link_many(verifyParser, verifyDecoder, verifySink, nullptr));

    DemuxPadContext demuxContext{verifyParser};
    const gulong padAddedHandler = g_signal_connect(demux, "pad-added", G_CALLBACK(linkH265DemuxPad), &demuxContext);
    QVERIFY(padAddedHandler != 0);
    const auto padAddedCleanup = qScopeGuard([&] { g_signal_handler_disconnect(demux, padAddedHandler); });

    std::atomic<int> verifiedBuffers{0};
    GstPad* verifyPad = gst_element_get_static_pad(verifySink, "sink");
    QVERIFY(verifyPad);
    const gulong verifyProbe =
        gst_pad_add_probe(verifyPad, GST_PAD_PROBE_TYPE_BUFFER, countBufferProbe, &verifiedBuffers, nullptr);
    QVERIFY(verifyProbe != 0);
    const auto verifyProbeCleanup = qScopeGuard([&] {
        gst_pad_remove_probe(verifyPad, verifyProbe);
        gst_clear_object(&verifyPad);
    });

    QVERIFY(gst_element_set_state(verifyPipeline, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE);
    failure.clear();
    QVERIFY2(waitForPipelineEos(verifyPipeline, failure), qPrintable(failure));
    QVERIFY2(demuxContext.linked.load(std::memory_order_relaxed), "MP4 has no H.265 video track");
    QVERIFY2(verifiedBuffers.load(std::memory_order_relaxed) >= 2,
             "Finalized MP4 did not decode the two mid-stream H.265 access units");
}

void GStreamerTest::_testBindDebugLevelFactRejectsNullContext()
{
    Fact fact;
    GStreamer::bindDebugLevelFact(&fact, nullptr);
}

void GStreamerTest::_testRuntimeVersionCheck()
{
    guint major, minor, micro, nano;
    gst_version(&major, &minor, &micro, &nano);

    QVERIFY2(major == 1, "Unexpected GStreamer major version");
#if defined(Q_OS_LINUX)
    QVERIFY2(minor >= 20, qPrintable(QStringLiteral("GStreamer runtime version %1.%2.%3 is below minimum 1.20.0")
                                         .arg(major)
                                         .arg(minor)
                                         .arg(micro)));
#else
    QVERIFY2(minor >= 28,
             qPrintable(QStringLiteral("GStreamer runtime version %1.%2.%3 is below bundled SDK minimum 1.28.0")
                            .arg(major)
                            .arg(minor)
                            .arg(micro)));
#endif

#ifdef QGC_GST_BUILD_VERSION_MAJOR
    if (major != QGC_GST_BUILD_VERSION_MAJOR || minor != QGC_GST_BUILD_VERSION_MINOR) {
        qCWarning(GStreamerTestLog) << "GStreamer version mismatch: built against" << QGC_GST_BUILD_VERSION_MAJOR << "."
                                    << QGC_GST_BUILD_VERSION_MINOR << "but runtime is" << major << "." << minor;
    }
#endif
}

#else

void GStreamerTest::init()
{
    UnitTest::init();
}

#define QGC_GST_SKIP_TEST(fn)           \
    void GStreamerTest::fn()            \
    {                                   \
        QSKIP("GStreamer not enabled"); \
    }

QGC_GST_SKIP_TEST(_testIsValidRtspUri)
QGC_GST_SKIP_TEST(_testIsHardwareDecoderFactory)
QGC_GST_SKIP_TEST(_testSetCodecPrioritiesDefault)
QGC_GST_SKIP_TEST(_testSetCodecPrioritiesDefaultPrefersMatchingD3DDecoder)
QGC_GST_SKIP_TEST(_testSetCodecPrioritiesSkipsAbsentD3DDecoders)
QGC_GST_SKIP_TEST(_testSetCodecPrioritiesSoftware)
QGC_GST_SKIP_TEST(_testSetCodecPrioritiesHardware)
QGC_GST_SKIP_TEST(_testRedirectGLibLogging)
QGC_GST_SKIP_TEST(_testConfigureDebugLoggingIsIdempotent)
QGC_GST_SKIP_TEST(_testVerifyRequiredPlugins)
QGC_GST_SKIP_TEST(_testEnvironmentSetup)
QGC_GST_SKIP_TEST(_testWritePipelineDotReturnsEmptyOnWriteFailure)
QGC_GST_SKIP_TEST(_testCompleteInit)
QGC_GST_SKIP_TEST(_testCreateVideoReceiver)
QGC_GST_SKIP_TEST(_testNativeSinkPlaysOnTheChannelItIsAttachedTo)
QGC_GST_SKIP_TEST(_testASinkReplacedOnItsChannelStopsDrawingThere)
QGC_GST_SKIP_TEST(_testAnOverlaySinkLeavingAChannelLetsGoOfItsWindow)
QGC_GST_SKIP_TEST(_testStopEndsAPipelineWhoseUriWasCleared)
QGC_GST_SKIP_TEST(_testARecordingCutOffMidwayStillPlays)

void GStreamerTest::_testRecordingSinkAcceptsElementaryStreams_data()
{
    QTest::addColumn<QString>("capsString");
    QTest::addColumn<int>("format");
    QTest::newRow("gstreamer-disabled") << QString() << 0;
}

QGC_GST_SKIP_TEST(_testRecordingSinkAcceptsElementaryStreams)
QGC_GST_SKIP_TEST(_testRecordingSinkFinalizesMidStreamH265Mp4)
QGC_GST_SKIP_TEST(_testBindDebugLevelFactRejectsNullContext)
QGC_GST_SKIP_TEST(_testRuntimeVersionCheck)
QGC_GST_SKIP_TEST(_testAppsinkFrameDelivery)
QGC_GST_SKIP_TEST(_testAppsinkYuvPassthrough)
QGC_GST_SKIP_TEST(_testAppsinkPtsAndColorimetry)
QGC_GST_SKIP_TEST(_testQgcVideoSinkBinGpuZeroCopyProperty)
QGC_GST_SKIP_TEST(_testQgcVideoSinkBinRejectsFailedAdopt)
QGC_GST_SKIP_TEST(_testGlMemoryDispatch)
QGC_GST_SKIP_TEST(_testDmaBufDispatch)
QGC_GST_SKIP_TEST(_testDmaDrmCapsRejectNonLinearModifiers)
QGC_GST_SKIP_TEST(_testDmaBufRejectsNonLinearDirectImport)
QGC_GST_SKIP_TEST(_testDmaBufTiledImportAvoidsTexStorage)
QGC_GST_SKIP_TEST(_testVulkanDispatchDemotesToCpu)
QGC_GST_SKIP_TEST(_testCapsCacheInvalidation)
QGC_GST_SKIP_TEST(_testGpuZeroCopyFallback)
QGC_GST_SKIP_TEST(_testWindowsGpuSinkPreservesSoftwarePixels)
QGC_GST_SKIP_TEST(_testWindowsGpuSinkPreservesDirectD3D11Memory)
QGC_GST_SKIP_TEST(_testAppsinkTeardownUnderLoad)
QGC_GST_SKIP_TEST(_testBridgeDispatcherFanout)
QGC_GST_SKIP_TEST(_testHwBufferMapTexturesGuard)
QGC_GST_SKIP_TEST(_testFrameCountsTelemetrySignal)
QGC_GST_SKIP_TEST(_testInactiveQgcQVideoSinkDropsAndCounts)
QGC_GST_SKIP_TEST(_testGetAppsinkAccessor)
QGC_GST_SKIP_TEST(_testQVideoSinkControllerClearsElementOnDestroy)
QGC_GST_SKIP_TEST(_testQVideoSinkControllerClearsElementWhenVideoSinkDestroyed)
QGC_GST_SKIP_TEST(_testQVideoSinkControllerNullSinkStillDeactivatesOnDestroy)
QGC_GST_SKIP_TEST(_testQVideoSinkControllerRepeatedSetupKeepsNewBindingActive)
QGC_GST_SKIP_TEST(_testQVideoSinkControllerNoWindowStartsInactive)
QGC_GST_SKIP_TEST(_testDetachAppSinkStopsAReceiverLeavingItsSharedSink)
QGC_GST_SKIP_TEST(_testSwitchingCamerasThroughVideoManagerDetachesTheOldSink)
QGC_GST_SKIP_TEST(_testContextBridgeRegistry)
QGC_GST_SKIP_TEST(_testHwBufferLifecycleResetsNativeCaches)
QGC_GST_SKIP_TEST(_testHwBufferFactoryDispatchSystemMemory)
QGC_GST_SKIP_TEST(_testHwBufferFactoryCacheRejectsMemoryTypeChange)
QGC_GST_SKIP_TEST(_testDmaBufSingleFdImportEnvGate)
QGC_GST_SKIP_TEST(_testCpuZeroCopyFrameRejectsWritableMap)
QGC_GST_SKIP_TEST(_testCpuMemcpyActiveRowStrideHandling)
QGC_GST_SKIP_TEST(_testQGCRhiCaptureCacheLifecycle)
QGC_GST_SKIP_TEST(_testColorimetryPixelFormatMapping)
QGC_GST_SKIP_TEST(_testCpuCapsFormatsRoundTripToQt)
QGC_GST_SKIP_TEST(_testAllocationQueryHwMemoryPoolHint)
QGC_GST_SKIP_TEST(_testAllocationQuerySystemMemoryNoPoolStillAdvertisesMetas)
QGC_GST_SKIP_TEST(_testColorimetryColorSpaceMapping)
QGC_GST_SKIP_TEST(_testColorimetryResolutionHeuristicMatchesQt)
QGC_GST_SKIP_TEST(_testColorimetryTransferMapping)
QGC_GST_SKIP_TEST(_testColorimetryFrameRatePropagation)
QGC_GST_SKIP_TEST(_testHwBufferCropMatrixIdentityWithoutMeta)
QGC_GST_SKIP_TEST(_testHwBufferCropMatrixFromVideoCropMeta)
QGC_GST_SKIP_TEST(_testApplyOrientationToFrameMapping)
QGC_GST_SKIP_TEST(_testAdapterFlushDropsInFlightSamples)
QGC_GST_SKIP_TEST(_testSourceFactoryUdpRtpJitterBuffer)
QGC_GST_SKIP_TEST(_testSourceFactoryJitterBufferNone)
QGC_GST_SKIP_TEST(_testSourceFactoryNoRetransmission)
QGC_GST_SKIP_TEST(_testSourceFactoryRtspExcludesStaticJitterBuffer)
QGC_GST_SKIP_TEST(_testSourceFactoryWhepLatency)
QGC_GST_SKIP_TEST(_testSourceFactoryWhepRequestsRetransmission)
QGC_GST_SKIP_TEST(_testSourceFactoryWhepSendsTheAuthToken)
QGC_GST_SKIP_TEST(_testSourceFactoryAdaptJitterLatency)
QGC_GST_SKIP_TEST(_testSourceFactoryKeyframeGate)
QGC_GST_SKIP_TEST(_testSourceFactoryRejectsBadUri)
QGC_GST_SKIP_TEST(_testSourceFactoryTcpMpegTs)
QGC_GST_SKIP_TEST(_testSourceFactoryRejectsBadTcpUri)
QGC_GST_SKIP_TEST(_testSourceFactoryUdp265Caps)
QGC_GST_SKIP_TEST(_testSourceFactoryUdpH264Caps)
QGC_GST_SKIP_TEST(_testSourceFactoryUdpMpegTs)
QGC_GST_SKIP_TEST(_testSourceFactorySchemeCaseInsensitive)
QGC_GST_SKIP_TEST(_testSourceFactoryNegativeLatencyClamped)
QGC_GST_SKIP_TEST(_testSourceFactoryDynamicRtpLinkFailureCleansJitterBuffer)
QGC_GST_SKIP_TEST(_testColorimetryColorRangeMapping)
QGC_GST_SKIP_TEST(_testPixelFormatAcceptedButNotAdvertised)
QGC_GST_SKIP_TEST(_testAdvertisedFormatListMatchesTable)
QGC_GST_SKIP_TEST(_testTelemetryMapDurationEwma)
QGC_GST_SKIP_TEST(_testTelemetryFallbackReasonMatrix)
QGC_GST_SKIP_TEST(_testTelemetrySyncWaitSplit)
QGC_GST_SKIP_TEST(_testTelemetryPathStatsFailuresAreNotDelivered)
QGC_GST_SKIP_TEST(_testTelemetryDmaBufExtraStatsDrain)

#undef QGC_GST_SKIP_TEST
#endif

UT_REGISTER_TEST(GStreamerTest, TestLabel::Integration)
