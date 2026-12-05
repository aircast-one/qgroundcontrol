#include "GstSourceFactory.h"

#include <QtCore/QFile>
#include <QtCore/QUrl>
#include <algorithm>
#include <gst/gst.h>
#include <gst/rtsp/gstrtsptransport.h>

#include "GStreamerHelpers.h"
#include "QGCLoggingCategory.h"

QGC_LOGGING_CATEGORY(GstSourceFactoryLog, "Video.GStreamer.GstSourceFactory")

namespace {

constexpr guint64 kRtspTcpTimeoutUs = G_GUINT64_CONSTANT(5000000);
constexpr int kRtspRetry = 3;
constexpr int kUdpBufferSizeBytes = 8 * 1024 * 1024;
constexpr guint kWhepRequestTimeoutSec = 8;
constexpr guint kWhepLowLatencyJitterMs = 40;
constexpr gint64 kJitterAdaptIntervalUs = G_USEC_PER_SEC;
constexpr guint kJitterStepUpMs = 40;
constexpr guint kJitterRtxMarginMs = 50;
constexpr guint kJitterCapMs = 500;
constexpr gint64 kKeyframeWaitLimitUs = 5 * G_USEC_PER_SEC;

bool isH26xDepayloader(GstElement* element)
{
    GstElementFactory* factory = gst_element_get_factory(element);
    if (!factory) {
        return false;
    }
    const char* factoryName = gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory));
    return (g_strcmp0(factoryName, "rtph264depay") == 0) || (g_strcmp0(factoryName, "rtph265depay") == 0);
}

void configureH26xDepayloader(GstElement* element)
{
    if (!isH26xDepayloader(element)) {
        return;
    }
    if (g_object_class_find_property(G_OBJECT_GET_CLASS(element), "request-keyframe")) {
        g_object_set(element, "request-keyframe", TRUE, nullptr);
    }
}

void configureH26xParser(GstElement* element)
{
    GstElementFactory* factory = gst_element_get_factory(element);
    if (!factory) {
        return;
    }

    const char* factoryName = gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory));
    if ((g_strcmp0(factoryName, "h264parse") == 0) || (g_strcmp0(factoryName, "h265parse") == 0)) {
        g_object_set(element, "config-interval", -1, nullptr);
    }
}

void configureAutopluggedParser([[maybe_unused]] GstBin* bin, [[maybe_unused]] GstBin* subBin, GstElement* element,
                                [[maybe_unused]] gpointer data)
{
    configureH26xParser(element);
    configureH26xDepayloader(element);
}

#if defined(QGC_GST_ENABLE_LEGACY_PARSEBIN_CAPS_FILTER)
gboolean filterParserCaps([[maybe_unused]] GstElement* bin, [[maybe_unused]] GstPad* pad,
                          [[maybe_unused]] GstElement* element, GstQuery* query, [[maybe_unused]] gpointer data)
{
    if (GST_QUERY_TYPE(query) != GST_QUERY_CAPS) {
        return FALSE;
    }

    GstCaps* srcCaps;
    gst_query_parse_caps(query, &srcCaps);
    if (!srcCaps || gst_caps_is_any(srcCaps)) {
        return FALSE;
    }

    GstCaps* sinkCaps = nullptr;
    GstCaps* filter = nullptr;
    GstStructure* structure = gst_caps_get_structure(srcCaps, 0);
    if (gst_structure_has_name(structure, "video/x-h265")) {
        filter = gst_caps_from_string("video/x-h265");
        if (gst_caps_can_intersect(srcCaps, filter)) {
            sinkCaps = gst_caps_from_string("video/x-h265,stream-format=hvc1");
        }
        gst_clear_caps(&filter);
    } else if (gst_structure_has_name(structure, "video/x-h264")) {
        filter = gst_caps_from_string("video/x-h264");
        if (gst_caps_can_intersect(srcCaps, filter)) {
            sinkCaps = gst_caps_from_string("video/x-h264,stream-format=avc");
        }
        gst_clear_caps(&filter);
    }

    if (sinkCaps) {
        gst_query_set_caps_result(query, sinkCaps);
        gst_clear_caps(&sinkCaps);
        return TRUE;
    }

    return FALSE;
}
#endif

GstPadProbeReturn dropUntilKeyframe([[maybe_unused]] GstPad* pad, GstPadProbeInfo* info, gpointer data)
{
    const GstBuffer* buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    const bool drop = GStreamer::SourceFactory::keyframeGateDrops(
        *static_cast<GStreamer::SourceFactory::KeyframeGate*>(data),
        static_cast<GstBufferFlags>(GST_BUFFER_FLAGS(buffer)), g_get_monotonic_time());
    return drop ? GST_PAD_PROBE_DROP : GST_PAD_PROBE_OK;
}

void wrapWithGhostPad(GstElement* element, GstPad* pad, [[maybe_unused]] gpointer data)
{
    (void) gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, dropUntilKeyframe,
                             new GStreamer::SourceFactory::KeyframeGate{},
                             [](gpointer gate) { delete static_cast<GStreamer::SourceFactory::KeyframeGate*>(gate); });

    gchar* name = gst_pad_get_name(pad);
    if (!name) {
        qCCritical(GstSourceFactoryLog) << "gst_pad_get_name() failed";
        return;
    }

    GstPad* ghostpad = gst_ghost_pad_new(name, pad);
    if (!ghostpad) {
        qCCritical(GstSourceFactoryLog) << "gst_ghost_pad_new() failed";
        g_clear_pointer(&name, g_free);
        return;
    }

    g_clear_pointer(&name, g_free);

    (void) gst_pad_set_active(ghostpad, TRUE);

    GstObject* parent = gst_object_get_parent(GST_OBJECT(element));
    if (parent) {
        if (!gst_element_add_pad(GST_ELEMENT(parent), ghostpad)) {
            qCCritical(GstSourceFactoryLog) << "gst_element_add_pad() failed";
            gst_object_unref(ghostpad);
        }
        gst_object_unref(parent);
    } else {
        qCWarning(GstSourceFactoryLog) << "wrapWithGhostPad: element has no parent — bin already torn down?";
        gst_object_unref(ghostpad);
    }
}

gboolean padProbe([[maybe_unused]] GstElement* element, GstPad* pad, gpointer user_data)
{
    int* probeRes = static_cast<int*>(user_data);
    *probeRes |= 1;

    GstCaps* filter = gst_caps_from_string("application/x-rtp");
    if (filter) {
        GstCaps* caps = gst_pad_query_caps(pad, nullptr);
        if (caps) {
            if (!gst_caps_is_any(caps) && gst_caps_can_intersect(caps, filter)) {
                *probeRes |= 2;
            }

            gst_clear_caps(&caps);
        }

        gst_clear_caps(&filter);
    }

    return TRUE;
}

bool addStaticGhostPad(GstElement* element)
{
    GstPad* srcPad = gst_element_get_static_pad(element, "src");
    if (!srcPad) {
        qCCritical(GstSourceFactoryLog) << "gst_element_get_static_pad('src') failed";
        return false;
    }

    wrapWithGhostPad(element, srcPad, nullptr);
    gst_object_unref(srcPad);
    return true;
}

bool validPort(int port)
{
    return port > 0 && port <= 65535;
}

}  // namespace

namespace GStreamer::SourceFactory {

namespace {

void configureJitterBuffer(GstElement* buffer, const Config& config, guint latencyMs)
{
    g_object_set(buffer, "latency", latencyMs, "do-lost", TRUE, "do-retransmission",
                 config.doRetransmission ? TRUE : FALSE, "drop-on-latency",
                 config.jitterBuffer == JitterBuffer::DropOnLatency ? TRUE : FALSE, nullptr);
    if (config.doRetransmission) {
        g_object_set(buffer, "rtx-delay", 25, "rtx-max-retries", 1, nullptr);
    }
}

struct DynamicLinkContext
{
    GstElement* binParser;
    Config config;
    guint latencyMs;
    bool allowJitterBuffer;
};

void linkPad(GstElement* element, GstPad* pad, gpointer data)
{
    const auto* ctx = static_cast<const DynamicLinkContext*>(data);

    if (GST_PAD_DIRECTION(pad) != GST_PAD_SRC) {
        return;
    }

    bool isVideo = false;
    bool isRtp = false;
    GstCaps* caps = gst_pad_get_current_caps(pad);
    if (!caps) {
        caps = gst_pad_query_caps(pad, nullptr);
    }
    if (caps) {
        const guint n = gst_caps_get_size(caps);
        for (guint i = 0; i < n; ++i) {
            const GstStructure* st = gst_caps_get_structure(caps, i);
            const gchar* sname = gst_structure_get_name(st);
            if (!sname) {
                continue;
            }
            if (g_str_has_prefix(sname, "video/")) {
                isVideo = true;
            } else if (g_str_equal(sname, "application/x-rtp")) {
                isRtp = true;
                isVideo = true;
            }
        }
        gst_clear_caps(&caps);
    }
    if (!isVideo) {
        return;
    }

    if (GstPad* parserSink = gst_element_get_static_pad(ctx->binParser, "sink")) {
        const gboolean alreadyLinked = gst_pad_is_linked(parserSink);
        gst_object_unref(parserSink);
        if (alreadyLinked) {
            return;
        }
    }

    GstElement* downstream = ctx->binParser;
    GstElement* dynamicBuffer = nullptr;
    const auto removeDynamicBuffer = [&dynamicBuffer] {
        if (!dynamicBuffer) {
            return;
        }

        GstObject* parent = gst_object_get_parent(GST_OBJECT(dynamicBuffer));
        if (parent) {
            gst_bin_remove(GST_BIN(parent), dynamicBuffer);
            gst_object_unref(parent);
        }
        dynamicBuffer = nullptr;
    };

    if (isRtp && ctx->allowJitterBuffer && (ctx->config.jitterBuffer != JitterBuffer::None)) {
        GstElement* bin = GST_ELEMENT(gst_object_get_parent(GST_OBJECT(ctx->binParser)));
        if (bin) {
            GstElement* buffer = gst_element_factory_make("rtpjitterbuffer", nullptr);
            if (buffer && gst_bin_add(GST_BIN(bin), buffer)) {
                configureJitterBuffer(buffer, ctx->config, ctx->latencyMs);
                if (gst_element_sync_state_with_parent(buffer) && gst_element_link(buffer, ctx->binParser)) {
                    downstream = buffer;
                    dynamicBuffer = buffer;
                } else {
                    qCWarning(GstSourceFactoryLog)
                        << "dynamic rtpjitterbuffer link/sync failed; linking pad straight to parser";
                    gst_bin_remove(GST_BIN(bin), buffer);
                    buffer = nullptr;
                }
            } else {
                qCWarning(GstSourceFactoryLog) << "dynamic rtpjitterbuffer create/add failed; skipping jitter buffer";
                if (buffer) {
                    gst_object_unref(buffer);
                }
            }
            gst_object_unref(bin);
        }
    }

    gchar* name = gst_pad_get_name(pad);
    if (!name) {
        qCWarning(GstSourceFactoryLog) << "gst_pad_get_name() failed";
        removeDynamicBuffer();
        return;
    }

    if (!gst_element_link_pads(element, name, downstream, "sink")) {
        qCWarning(GstSourceFactoryLog) << "gst_element_link_pads() failed for" << name;
        removeDynamicBuffer();
    }

    g_clear_pointer(&name, g_free);
}

GstElement* buildRtspSource(const QString& uri, const QUrl& sourceUrl, const Config& config, guint latencyMs)
{
    if (!GStreamer::isValidRtspUri(uri.toUtf8().constData())) {
        qCCritical(GstSourceFactoryLog) << "Invalid RTSP URI:" << sourceUrl.toDisplayString(QUrl::RemoveUserInfo);
        return nullptr;
    }

    GstElement* source = gst_element_factory_make("rtspsrc", "source");
    if (!source) {
        qCCritical(GstSourceFactoryLog) << "gst_element_factory_make('rtspsrc') failed";
        return nullptr;
    }

    QUrl cleanUrl(sourceUrl);
    cleanUrl.setUserInfo(QString());
    const QByteArray cleanLocation = cleanUrl.toEncoded();

    constexpr GstRTSPLowerTrans kRtspProtocols =
        static_cast<GstRTSPLowerTrans>(GST_RTSP_LOWER_TRANS_UDP | GST_RTSP_LOWER_TRANS_TCP);

    const gboolean dropOnLatency = (config.jitterBuffer == JitterBuffer::Buffered) ? FALSE : TRUE;
    g_object_set(source, "location", cleanLocation.constData(), "latency", latencyMs, "do-rtcp", TRUE,
                 "do-retransmission", config.doRetransmission ? TRUE : FALSE, "tcp-timeout", kRtspTcpTimeoutUs,
                 "udp-reconnect", TRUE, "drop-on-latency", dropOnLatency, "retry", kRtspRetry, "protocols",
                 kRtspProtocols, nullptr);

    const QString rtspUser = sourceUrl.userName(QUrl::FullyDecoded);
    const QString rtspPassword = sourceUrl.password(QUrl::FullyDecoded);
    if (!rtspUser.isEmpty()) {
        g_object_set(source, "user-id", rtspUser.toUtf8().constData(), "user-pw", rtspPassword.toUtf8().constData(),
                     nullptr);
    }
    return source;
}

struct JitterAdapter
{
    GstElement* jitterBuffer;
    guint floorMs;
    guint currentMs;
    guint64 lost;
    guint64 late;
    gint64 lastCheckUs;
};

GstPadProbeReturn adaptJitterLatency([[maybe_unused]] GstPad* pad, [[maybe_unused]] GstPadProbeInfo* info,
                                     gpointer data)
{
    auto* adapter = static_cast<JitterAdapter*>(data);
    const gint64 now = g_get_monotonic_time();
    if ((now - adapter->lastCheckUs) < kJitterAdaptIntervalUs) {
        return GST_PAD_PROBE_OK;
    }
    adapter->lastCheckUs = now;

    GstStructure* stats = nullptr;
    g_object_get(adapter->jitterBuffer, "stats", &stats, nullptr);
    if (!stats) {
        return GST_PAD_PROBE_OK;
    }
    guint64 lost = 0;
    guint64 late = 0;
    guint64 rttNs = 0;
    (void) gst_structure_get_uint64(stats, "num-lost", &lost);
    (void) gst_structure_get_uint64(stats, "num-late", &late);
    (void) gst_structure_get_uint64(stats, "rtx-rtt", &rttNs);
    gst_structure_free(stats);

    const bool degraded = (lost > adapter->lost) || (late > adapter->late);
    adapter->lost = lost;
    adapter->late = late;

    const guint next =
        adaptJitterLatencyMs(adapter->currentMs, adapter->floorMs, degraded, static_cast<guint>(rttNs / GST_MSECOND));
    if (next != adapter->currentMs) {
        g_object_set(adapter->jitterBuffer, "latency", next, nullptr);
        qCDebug(GstSourceFactoryLog) << "WHEP jitter buffer" << adapter->currentMs << "->" << next << "ms, lost" << lost
                                     << "late" << late << "rtt" << (rttNs / GST_MSECOND) << "ms";
        adapter->currentMs = next;
    }
    return GST_PAD_PROBE_OK;
}

void adaptNewJitterBuffer([[maybe_unused]] GstElement* rtpbin, GstElement* jitterBuffer, [[maybe_unused]] guint session,
                          [[maybe_unused]] guint ssrc, gpointer data)
{
    guint currentMs = 0;
    g_object_get(jitterBuffer, "latency", &currentMs, nullptr);
    const gint64 now = g_get_monotonic_time();
    auto* adapter = new JitterAdapter{jitterBuffer, GPOINTER_TO_UINT(data), currentMs, 0, 0, now};
    g_object_set_data_full(G_OBJECT(jitterBuffer), "qgc-jitter-adapter", adapter,
                           [](gpointer p) { delete static_cast<JitterAdapter*>(p); });

    GstPad* src = gst_element_get_static_pad(jitterBuffer, "src");
    if (!src) {
        return;
    }
    (void) gst_pad_add_probe(src, GST_PAD_PROBE_TYPE_BUFFER, adaptJitterLatency, adapter, nullptr);
    gst_object_unref(src);
}

void requestRetransmission([[maybe_unused]] GstElement* webrtcbin, GObject* transceiver, [[maybe_unused]] gpointer data)
{
    g_object_set(transceiver, "do-nack", TRUE, nullptr);
}

GstElement* findChildByFactory(GstElement* bin, const char* factoryName)
{
    GstIterator* it = gst_bin_iterate_elements(GST_BIN(bin));
    GValue item = G_VALUE_INIT;
    GstElement* found = nullptr;
    while (!found && (gst_iterator_next(it, &item) == GST_ITERATOR_OK)) {
        GstElement* child = GST_ELEMENT(g_value_get_object(&item));
        GstElementFactory* childFactory = gst_element_get_factory(child);
        if (childFactory && g_str_equal(GST_OBJECT_NAME(childFactory), factoryName)) {
            found = child;
        }
        g_value_reset(&item);
    }
    g_value_unset(&item);
    gst_iterator_free(it);
    return found;
}

GstElement* buildWhepSource(const QUrl& sourceUrl, const Config& config, guint latencyMs)
{
    GstElement* source = gst_element_factory_make("whepsrc", "source");
    if (!source) {
        qCCritical(GstSourceFactoryLog)
            << "gst_element_factory_make('whepsrc') failed - GStreamer is missing the webrtchttp/webrtc plugins";
        return nullptr;
    }

    QUrl endpointUrl(sourceUrl);
    const QString scheme = sourceUrl.scheme().toLower();
    if (scheme == QLatin1String("whep")) {
        endpointUrl.setScheme(QStringLiteral("http"));
    } else if (scheme == QLatin1String("wheps")) {
        endpointUrl.setScheme(QStringLiteral("https"));
    }

    GstCaps* videoCaps = gst_caps_from_string(
        "application/x-rtp,media=(string)video,encoding-name=(string)H264,payload=(int)96,clock-rate=(int)90000;"
        "application/x-rtp,media=(string)video,encoding-name=(string)H265,payload=(int)97,clock-rate=(int)90000");
    if (!videoCaps) {
        qCCritical(GstSourceFactoryLog) << "gst_caps_from_string() failed";
        gst_object_unref(source);
        return nullptr;
    }
    GstCaps* audioCaps = gst_caps_new_empty();

    g_object_set(source, "whep-endpoint", endpointUrl.toString().toUtf8().constData(), "video-caps", videoCaps,
                 "audio-caps", audioCaps, "timeout", kWhepRequestTimeoutSec, nullptr);
    gst_clear_caps(&videoCaps);
    gst_clear_caps(&audioCaps);
    if (!config.authToken.isEmpty()) {
        g_object_set(source, "auth-token", config.authToken.toUtf8().constData(), nullptr);
    }

    const guint webrtcLatencyMs = (config.jitterBuffer == JitterBuffer::None) ? kWhepLowLatencyJitterMs : latencyMs;
    GstElement* webrtcbin = findChildByFactory(source, "webrtcbin");
    if (!webrtcbin) {
        return source;
    }
    g_object_set(webrtcbin, "latency", webrtcLatencyMs, nullptr);
    (void) g_signal_connect(webrtcbin, "on-new-transceiver", G_CALLBACK(requestRetransmission), nullptr);
    if (GstElement* rtpbin = findChildByFactory(webrtcbin, "rtpbin")) {
        (void) g_signal_connect(rtpbin, "new-jitterbuffer", G_CALLBACK(adaptNewJitterBuffer),
                                GUINT_TO_POINTER(webrtcLatencyMs));
    }
    return source;
}

GstElement* buildTcpSource(const QUrl& sourceUrl)
{
    const int port = sourceUrl.port();
    if (!validPort(port)) {
        qCCritical(GstSourceFactoryLog) << "Invalid TCP port" << port << "in"
                                        << sourceUrl.toDisplayString(QUrl::RemoveUserInfo);
        return nullptr;
    }
    const QString host = sourceUrl.host();
    if (host.isEmpty()) {
        qCCritical(GstSourceFactoryLog) << "Missing host in TCP URI" << sourceUrl.toDisplayString(QUrl::RemoveUserInfo);
        return nullptr;
    }

    GstElement* source = gst_element_factory_make("tcpclientsrc", "source");
    if (!source) {
        qCCritical(GstSourceFactoryLog) << "gst_element_factory_make('tcpclientsrc') failed";
        return nullptr;
    }

    g_object_set(source, "host", host.toUtf8().constData(), "port", static_cast<int>(port), nullptr);
    return source;
}

GstElement* buildUdpSource(const QUrl& sourceUrl, bool isUdpH264, bool isUdpH265)
{
    const int port = sourceUrl.port();
    if (!validPort(port)) {
        qCCritical(GstSourceFactoryLog) << "Invalid UDP port" << port << "in"
                                        << sourceUrl.toDisplayString(QUrl::RemoveUserInfo);
        return nullptr;
    }

    GstElement* source = gst_element_factory_make("udpsrc", "source");
    if (!source) {
        qCCritical(GstSourceFactoryLog) << "gst_element_factory_make('udpsrc') failed";
        return nullptr;
    }

    QUrl udpUrl(sourceUrl);
    udpUrl.setScheme(QStringLiteral("udp"));
    udpUrl.setUserInfo(QString());
    const QByteArray udpUri = udpUrl.toEncoded();

    int udpBufferSize = kUdpBufferSizeBytes;
#ifdef Q_OS_LINUX
    static const int s_rmemMax = [] {
        QFile rmemMaxFile(QStringLiteral("/proc/sys/net/core/rmem_max"));
        if (rmemMaxFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
            bool ok = false;
            const int sysMax = rmemMaxFile.readAll().trimmed().toInt(&ok);
            if (ok && (sysMax > 0)) {
                return sysMax;
            }
        }
        return 0;
    }();
    if ((s_rmemMax > 0) && (s_rmemMax < udpBufferSize)) {
        qCDebug(GstSourceFactoryLog) << "Clamping UDP buffer-size from" << udpBufferSize << "to net.core.rmem_max"
                                     << s_rmemMax;
        udpBufferSize = s_rmemMax;
    }
#endif
    g_object_set(source, "uri", udpUri.constData(), "buffer-size", udpBufferSize, nullptr);

    GstCaps* caps = nullptr;
    if (isUdpH264) {
        caps = gst_caps_from_string(
            "application/x-rtp, media=(string)video, clock-rate=(int)90000, encoding-name=(string)H264");
    } else if (isUdpH265) {
        caps = gst_caps_from_string(
            "application/x-rtp, media=(string)video, clock-rate=(int)90000, encoding-name=(string)H265");
    }

    if ((isUdpH264 || isUdpH265) && !caps) {
        qCCritical(GstSourceFactoryLog) << "gst_caps_from_string() failed";
        gst_object_unref(source);
        return nullptr;
    }

    if (caps) {
        g_object_set(source, "caps", caps, nullptr);
        gst_clear_caps(&caps);
    }
    return source;
}

bool linkSourceToParser(GstElement* bin, GstElement* upstream, GstElement* binParser, const Config& config,
                        guint latencyMs, bool isMpegTs, bool isRtsp)
{
    int probeRes = 0;
    if (!isMpegTs) {
        (void) gst_element_foreach_src_pad(upstream, padProbe, &probeRes);
    }

    if (probeRes & 1) {
        if ((probeRes & 2) && config.jitterBuffer != JitterBuffer::None) {
            GstElement* buffer = gst_element_factory_make("rtpjitterbuffer", nullptr);
            if (!buffer) {
                qCCritical(GstSourceFactoryLog) << "gst_element_factory_make('rtpjitterbuffer') failed";
                return false;
            }

            configureJitterBuffer(buffer, config, latencyMs);

            if (!gst_bin_add(GST_BIN(bin), buffer)) {
                qCCritical(GstSourceFactoryLog) << "gst_bin_add(rtpjitterbuffer) failed";
                gst_object_unref(buffer);
                return false;
            }
            if (!gst_element_link_many(upstream, buffer, binParser, nullptr)) {
                qCCritical(GstSourceFactoryLog) << "gst_element_link_many(source, rtpjitterbuffer, parser) failed";
                return false;
            }
        } else {
            if (!gst_element_link(upstream, binParser)) {
                qCCritical(GstSourceFactoryLog) << "gst_element_link(source, parser) failed";
                return false;
            }
        }
    } else {
        auto* ctx = new DynamicLinkContext{binParser, config, latencyMs, !isRtsp};
        g_object_set_data_full(G_OBJECT(binParser), "qgc-dynamic-link-ctx", ctx,
                               [](gpointer p) { delete static_cast<DynamicLinkContext*>(p); });
        (void) g_signal_connect(upstream, "pad-added", G_CALLBACK(linkPad), ctx);
    }

    (void) g_signal_connect(binParser, "pad-added", G_CALLBACK(wrapWithGhostPad), nullptr);
    return true;
}

bool linkUdpRtpToDepayAndParser(GstElement* bin, GstElement* source, GstElement* depay, GstElement* parser,
                                const Config& config, guint latencyMs)
{
    if (config.jitterBuffer == JitterBuffer::None) {
        if (!gst_element_link_many(source, depay, parser, nullptr)) {
            qCCritical(GstSourceFactoryLog) << "gst_element_link_many(source, depay, parser) failed";
            return false;
        }
        return true;
    }

    GstElement* buffer = gst_element_factory_make("rtpjitterbuffer", nullptr);
    if (!buffer) {
        qCCritical(GstSourceFactoryLog) << "gst_element_factory_make('rtpjitterbuffer') failed";
        return false;
    }

    configureJitterBuffer(buffer, config, latencyMs);

    if (!gst_bin_add(GST_BIN(bin), buffer)) {
        qCCritical(GstSourceFactoryLog) << "gst_bin_add(rtpjitterbuffer) failed";
        gst_object_unref(buffer);
        return false;
    }

    if (!gst_element_link_many(source, buffer, depay, parser, nullptr)) {
        qCCritical(GstSourceFactoryLog) << "gst_element_link_many(source, rtpjitterbuffer, depay, parser) failed";
        return false;
    }

    return true;
}

}  // namespace

bool isWhepUri(const QString& uri)
{
    const QString scheme = QUrl(uri).scheme().toLower();
    return (scheme == QLatin1String("http")) || (scheme == QLatin1String("https")) ||
           (scheme == QLatin1String("whep")) || (scheme == QLatin1String("wheps"));
}

GstElement* create(const QString& uri, const Config& config)
{
    if (uri.isEmpty()) {
        qCCritical(GstSourceFactoryLog) << "Failed because URI is not specified";
        return nullptr;
    }

    const guint latencyMs = (config.latencyMs < 0) ? 0u : static_cast<guint>(config.latencyMs);

    const QUrl sourceUrl(uri);
    const QString scheme = sourceUrl.scheme().toLower();

    const bool isRtsp = scheme.startsWith(QLatin1String("rtsp"));
    const bool isWhep = isWhepUri(uri);
    const bool isUdpH264 = (scheme == QLatin1String("udp"));
    const bool isUdpH265 = (scheme == QLatin1String("udp265"));
    const bool isUdpMPEGTS = (scheme == QLatin1String("mpegts"));
    const bool isTcpMPEGTS = (scheme == QLatin1String("tcp"));

    if (!isRtsp && !isWhep && !isUdpH264 && !isUdpH265 && !isUdpMPEGTS && !isTcpMPEGTS) {
        qCWarning(GstSourceFactoryLog) << "Unsupported URI scheme:" << scheme << "in"
                                       << sourceUrl.toDisplayString(QUrl::RemoveUserInfo);
        return nullptr;
    }

    GstElement* source = nullptr;
    GstElement* parser = nullptr;
    GstElement* rtpDepay = nullptr;
    GstElement* tsdemux = nullptr;
    GstElement* bin = nullptr;
    GstElement* srcbin = nullptr;

    do {
        if (isRtsp) {
            source = buildRtspSource(uri, sourceUrl, config, latencyMs);
        } else if (isWhep) {
            source = buildWhepSource(sourceUrl, config, latencyMs);
        } else if (isTcpMPEGTS) {
            source = buildTcpSource(sourceUrl);
        } else {
            source = buildUdpSource(sourceUrl, isUdpH264, isUdpH265);
        }
        if (!source) {
            break;
        }

        bin = gst_bin_new("sourcebin");
        if (!bin) {
            qCCritical(GstSourceFactoryLog) << "gst_bin_new('sourcebin') failed";
            break;
        }

        parser = gst_element_factory_make(isUdpH265 ? "h265parse" : "parsebin", "parser");
        if (!parser) {
            qCCritical(GstSourceFactoryLog)
                << "gst_element_factory_make(" << (isUdpH265 ? "'h265parse'" : "'parsebin'") << ") failed";
            break;
        }

        if (isUdpH265) {
            rtpDepay = gst_element_factory_make("rtph265depay", nullptr);
            if (!rtpDepay) {
                qCCritical(GstSourceFactoryLog) << "gst_element_factory_make('rtph265depay') failed";
                break;
            }
            configureH26xDepayloader(rtpDepay);
            configureH26xParser(parser);
        } else {
            (void) g_signal_connect(parser, "deep-element-added", G_CALLBACK(configureAutopluggedParser), nullptr);
        }

#if defined(QGC_GST_ENABLE_LEGACY_PARSEBIN_CAPS_FILTER)
        if (!isUdpH265) {
            (void) g_signal_connect(parser, "autoplug-query", G_CALLBACK(filterParserCaps), nullptr);
        }
#endif

        if (!gst_bin_add(GST_BIN(bin), source)) {
            qCCritical(GstSourceFactoryLog) << "gst_bin_add(source) failed";
            break;
        }
        GstElement* upstream = source;
        source = nullptr;

        if (rtpDepay && !gst_bin_add(GST_BIN(bin), rtpDepay)) {
            qCCritical(GstSourceFactoryLog) << "gst_bin_add(rtph265depay) failed";
            break;
        }
        GstElement* depay = rtpDepay;
        rtpDepay = nullptr;

        if (!gst_bin_add(GST_BIN(bin), parser)) {
            qCCritical(GstSourceFactoryLog) << "gst_bin_add(parser) failed";
            break;
        }
        GstElement* binParser = parser;
        parser = nullptr;

        if (isTcpMPEGTS || isUdpMPEGTS) {
            tsdemux = gst_element_factory_make("tsdemux", nullptr);
            if (!tsdemux) {
                qCCritical(GstSourceFactoryLog) << "gst_element_factory_make('tsdemux') failed";
                break;
            }

            if (!gst_bin_add(GST_BIN(bin), tsdemux)) {
                qCCritical(GstSourceFactoryLog) << "gst_bin_add(tsdemux) failed";
                break;
            }
            GstElement* demux = tsdemux;
            tsdemux = nullptr;

            if (!gst_element_link(upstream, demux)) {
                qCCritical(GstSourceFactoryLog) << "gst_element_link(source, tsdemux) failed";
                break;
            }

            upstream = demux;
        }

        if (isUdpH265) {
            if (!linkUdpRtpToDepayAndParser(bin, upstream, depay, binParser, config, latencyMs)) {
                break;
            }
            if (!addStaticGhostPad(binParser)) {
                break;
            }
        } else {
            if (!linkSourceToParser(bin, upstream, binParser, config, latencyMs, isTcpMPEGTS || isUdpMPEGTS,
                                    isRtsp || isWhep)) {
                break;
            }
        }

        srcbin = bin;
        bin = nullptr;
    } while (0);

    gst_clear_object(&bin);
    gst_clear_object(&parser);
    gst_clear_object(&rtpDepay);
    gst_clear_object(&tsdemux);
    gst_clear_object(&source);

    return srcbin;
}

guint adaptJitterLatencyMs(guint currentMs, guint floorMs, bool degraded, guint rttMs)
{
    if (!degraded) {
        return currentMs;
    }
    const guint rtxTarget = (rttMs > 0) ? (rttMs + kJitterRtxMarginMs) : 0;
    return std::min(kJitterCapMs, std::max({currentMs + kJitterStepUpMs, rtxTarget, floorMs}));
}

bool keyframeGateDrops(KeyframeGate& gate, GstBufferFlags flags, gint64 nowUs)
{
    if ((flags & GST_BUFFER_FLAG_DISCONT) && !gate.waiting) {
        gate.waiting = true;
        gate.waitingSinceUs = nowUs;
    }
    if (!gate.waiting) {
        return false;
    }
    if (!(flags & GST_BUFFER_FLAG_DELTA_UNIT) || (nowUs - gate.waitingSinceUs) >= kKeyframeWaitLimitUs) {
        gate.waiting = false;
        return false;
    }
    return true;
}

}  // namespace GStreamer::SourceFactory
