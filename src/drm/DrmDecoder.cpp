#include "drm/DrmDecoder.h"

#include "drm/DrmStream.h"
#include "drm/WidevineCdm.h"

#include <QDebug>
#include <QEventLoop>
#include <QFileInfo>
#include <QHash>
#include <QList>
#include <QMutex>
#include <QMutexLocker>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>
#include <QWaitCondition>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <memory>
#include <utility>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/encryption_info.h>
#include <libavutil/error.h>
#include <libavutil/log.h>
#include <libavutil/mem.h>
#include <libswresample/swresample.h>
}

// SoundCloud's license endpoint: the challenge produced by the CDM is POSTed here, the answer is the
// license the CDM loads its content keys from. The token comes from resolving the encrypted transcoding.
static constexpr auto kLicenseUrl = "https://license.media-streaming.soundcloud.cloud/playback/widevine";
// Widevine's system id in HLS' KEYFORMAT.
static constexpr auto kWidevineSystemId = "edef8ba9-79d6-4ace-a3c8-27dcd51d21ed";
static constexpr auto kUserAgent =
    "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/140.0.0.0 Safari/537.36";

namespace {

QString avError(int err)
{
    char text[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(err, text, sizeof text);
    return QString::fromLatin1(text);
}

// The init data of a Widevine EXT-X-KEY is usually a data: URI holding the PSSH box in base64.
QByteArray initDataFromUri(const QString &uri)
{
    if (!uri.startsWith(QLatin1StringView("data:"), Qt::CaseInsensitive))
        return {};
    const int comma = uri.indexOf(QLatin1Char(','));
    if (comma < 0)
        return {};
    const QString meta = uri.mid(5, comma - 5).toLower();
    const QByteArray payload = uri.mid(comma + 1).toLatin1();
    if (meta.contains(QLatin1StringView("base64")))
        return QByteArray::fromBase64(payload);
    return QUrl::fromPercentEncoding(payload).toUtf8();
}

// Comma separated KEY=VALUE list as used by HLS tags; quoted values may contain commas.
QHash<QString, QString> parseAttributes(const QString &list)
{
    QHash<QString, QString> attrs;
    int i = 0;
    while (i < list.size()) {
        while (i < list.size() && (list.at(i) == QLatin1Char(',') || list.at(i).isSpace()))
            ++i;
        const int eq = list.indexOf(QLatin1Char('='), i);
        if (eq < 0)
            break;
        const QString key = list.mid(i, eq - i).trimmed();
        int j = eq + 1;
        QString value;
        if (j < list.size() && list.at(j) == QLatin1Char('"')) {
            const int end = list.indexOf(QLatin1Char('"'), j + 1);
            if (end < 0)
                break;
            value = list.mid(j + 1, end - j - 1);
            j = end + 1;
        } else {
            int end = list.indexOf(QLatin1Char(','), j);
            if (end < 0)
                end = list.size();
            value = list.mid(j, end - j).trimmed();
            j = end;
        }
        attrs.insert(key, value);
        i = j;
    }
    return attrs;
}

struct ParsedPlaylist {
    bool master = false;
    QUrl variant;
    QByteArray pssh;
    QUrl init;
    QList<QUrl> segments;
    double durationSeconds = 0.0;  // sum of EXTINF (fallback total length if the sample table can't be read)
};

bool parsePlaylist(const QByteArray &body, const QUrl &base, ParsedPlaylist *out, QString *error)
{
    const QString text = QString::fromUtf8(body);
    if (!text.contains(QLatin1StringView("#EXTM3U"))) {
        *error = QStringLiteral("not an HLS playlist");
        return false;
    }
    bool expectingVariant = false;
    qint64 variantBandwidth = -1;
    qint64 bestBandwidth = -1;
    for (const QString &raw : text.split(QLatin1Char('\n'))) {
        const QString line = raw.trimmed();
        if (line.isEmpty())
            continue;
        if (line.startsWith(QLatin1Char('#'))) {
            if (line.startsWith(QLatin1StringView("#EXT-X-STREAM-INF:"))) {
                const auto attrs = parseAttributes(line.mid(line.indexOf(QLatin1Char(':')) + 1));
                expectingVariant = true;
                variantBandwidth = attrs.value(QStringLiteral("BANDWIDTH")).toLongLong();
                out->master = true;
            } else if (line.startsWith(QLatin1StringView("#EXTINF:"))) {
                bool ok = false;
                const double seconds = line.mid(8).section(QLatin1Char(','), 0, 0).trimmed().toDouble(&ok);
                if (ok)
                    out->durationSeconds += seconds;
            } else if (line.startsWith(QLatin1StringView("#EXT-X-KEY:"))
                       || line.startsWith(QLatin1StringView("#EXT-X-SESSION-KEY:"))) {
                const auto attrs = parseAttributes(line.mid(line.indexOf(QLatin1Char(':')) + 1));
                if (attrs.value(QStringLiteral("KEYFORMAT")).contains(QLatin1StringView(kWidevineSystemId),
                                                                       Qt::CaseInsensitive)) {
                    // the first Widevine key is the one the CDM session is opened with; SoundCloud
                    // tracks use a single key
                    const QByteArray pssh = initDataFromUri(attrs.value(QStringLiteral("URI")));
                    if (!pssh.isEmpty() && out->pssh.isEmpty())
                        out->pssh = pssh;
                }
            } else if (line.startsWith(QLatin1StringView("#EXT-X-MAP:"))) {
                const auto attrs = parseAttributes(line.mid(line.indexOf(QLatin1Char(':')) + 1));
                const QString uri = attrs.value(QStringLiteral("URI"));
                if (!uri.isEmpty())
                    out->init = base.resolved(QUrl(uri));
            }
            continue;
        }
        const QUrl url = base.resolved(QUrl(line));
        if (expectingVariant) {
            expectingVariant = false;
            if (out->variant.isEmpty() || variantBandwidth > bestBandwidth) {
                out->variant = url;
                bestBandwidth = variantBandwidth;
            }
        } else {
            out->segments.append(url);
        }
    }
    return true;
}

// Counts the samples in one fMP4 media segment. SoundCloud's HLS pieces begin with a moof box
// (sometimes after styp/sidx); every trun box holds its track fragment's sample count and each AAC
// access unit decodes to the same number of PCM frames, so reading the first 64 KB of every segment
// gives the exact PCM size before anything is decoded.
bool sampleCountFromMoof(const QByteArray &data, qint64 *samples)
{
    const auto u32 = [&data](qint64 at) -> quint32 {
        const auto *p = reinterpret_cast<const uchar *>(data.constData() + at);
        return quint32(p[0]) << 24 | quint32(p[1]) << 16 | quint32(p[2]) << 8 | quint32(p[3]);
    };
    const auto u64 = [&data, &u32](qint64 at) -> quint64 {
        return quint64(u32(at)) << 32 | quint64(u32(at + 4));
    };
    // Iterates the boxes in [from, to); false when a box does not fit (a truncated download).
    auto boxes = [&](qint64 from, qint64 to, auto &&fn) -> bool {
        qint64 pos = from;
        while (pos + 8 <= to) {
            quint64 size = u32(pos);
            const QByteArray type = data.mid(int(pos + 4), 4);
            qint64 header = 8;
            if (size == 1) {
                if (pos + 16 > to)
                    return false;
                size = u64(pos + 8);
                header = 16;
            } else if (size == 0) {
                size = quint64(to - pos);
            }
            if (size < quint64(header) || qint64(size) > to - pos)
                return false;
            if (!fn(type, pos + header, qint64(size) - header))
                return false;
            pos += qint64(size);
        }
        return true;
    };

    const qint64 end = data.size();
    qint64 pos = 0;
    qint64 total = 0;
    bool found = false;
    while (pos + 8 <= end) {
        quint64 size = u32(pos);
        const QByteArray type = data.mid(int(pos + 4), 4);
        qint64 header = 8;
        if (size == 1) {
            if (pos + 16 > end)
                return false;
            size = u64(pos + 8);
            header = 16;
        } else if (size == 0) {
            size = quint64(end - pos);
        }
        if (size < quint64(header) || qint64(size) > end - pos) {
            if (type == "moof")
                return false;
            break;  // a partial mdat after the moof is fine, the sample tables are before it
        }
        if (type == "moof") {
            found = true;
            const qint64 moofPayload = pos + header;
            const qint64 moofLength = qint64(size) - header;
            if (!boxes(moofPayload, moofPayload + moofLength,
                       [&](const QByteArray &t1, qint64 p1, qint64 l1) {
                           if (t1 != "traf")
                               return true;
                           return boxes(p1, p1 + l1, [&](const QByteArray &t2, qint64 p2, qint64 l2) {
                               if (t2 == "trun") {
                                   if (l2 < 8)
                                       return false;
                                   total += qint64(u32(p2 + 4));
                               }
                               return true;
                           });
                       }))
                return false;
            break;  // one moof per segment
        }
        pos += qint64(size);
    }
    if (!found || total <= 0)
        return false;
    *samples = total;
    return true;
}

struct MemReader {
    QByteArray data;
    qint64 pos = 0;
};

int memRead(void *opaque, uint8_t *buf, int size)
{
    auto *r = static_cast<MemReader *>(opaque);
    if (r->pos >= r->data.size())
        return AVERROR_EOF;
    const int n = int(std::min<qint64>(size, r->data.size() - r->pos));
    std::memcpy(buf, r->data.constData() + r->pos, size_t(n));
    r->pos += n;
    return n;
}

int64_t memSeek(void *opaque, int64_t offset, int whence)
{
    auto *r = static_cast<MemReader *>(opaque);
    whence &= ~AVSEEK_FORCE;
    qint64 base = 0;
    if (whence == AVSEEK_SIZE)
        return r->data.size();
    if (whence == SEEK_CUR)
        base = r->pos;
    else if (whence == SEEK_END)
        base = r->data.size();
    else if (whence != SEEK_SET)
        return -1;
    const qint64 next = base + offset;
    if (next < 0)
        return -1;
    r->pos = next;
    return next;
}

// One init segment plus one media segment is a complete fragmented MP4 that FFmpeg's mov demuxer reads as
// a normal stream, leaving the CENC encryption info on every packet for the CDM to decrypt.
struct SegmentDemux {
    MemReader reader;
    AVIOContext *avio = nullptr;
    AVFormatContext *fmt = nullptr;

    SegmentDemux(const QByteArray &init, const QByteArray &segment) : reader{init + segment, 0} {}
    ~SegmentDemux()
    {
        if (fmt)
            avformat_close_input(&fmt);
        if (avio) {
            av_freep(&avio->buffer);
            avio_context_free(&avio);
        }
    }

    bool open(QString *error)
    {
        auto *buffer = static_cast<unsigned char *>(av_malloc(4096));
        if (!buffer) {
            *error = QStringLiteral("out of memory");
            return false;
        }
        avio = avio_alloc_context(buffer, 4096, 0, &reader, memRead, nullptr, memSeek);
        if (!avio) {
            av_free(buffer);
            *error = QStringLiteral("out of memory");
            return false;
        }
        avio->seekable = AVIO_SEEKABLE_NORMAL;
        fmt = avformat_alloc_context();
        if (!fmt) {
            *error = QStringLiteral("out of memory");
            return false;
        }
        fmt->pb = avio;
        fmt->flags |= AVFMT_FLAG_CUSTOM_IO;
        int ret = avformat_open_input(&fmt, nullptr, nullptr, nullptr);
        if (ret < 0) {
            *error = avError(ret);
            return false;
        }
        // FFmpeg probes by decoding a few packets, which here are still encrypted: the AAC decoder then
        // logs errors for every probe. They say nothing about the stream, so keep them out of the journal.
        av_log_set_level(AV_LOG_QUIET);
        ret = avformat_find_stream_info(fmt, nullptr);
        av_log_set_level(AV_LOG_ERROR);
        if (ret < 0) {
            *error = avError(ret);
            return false;
        }
        return true;
    }
};

// Decrypts nothing itself: it takes the clear packets the CDM produced and decodes the AAC into one
// continuous 16-bit PCM buffer.
struct AudioDecoder {
    AVCodecContext *dec = nullptr;
    SwrContext *swr = nullptr;
    AVPacket *pkt = nullptr;
    AVPacket *clearPkt = nullptr;
    AVFrame *frame = nullptr;
    // called once, when the first decoded frame reveals the format; creates the output stream
    std::function<bool(int rate, int channels, int frameSamples, QString *error)> onFormat;
    // called with each block of 16-bit PCM, as it is decoded
    std::function<void(const QByteArray &)> onPcm;
    int rate = 0;
    int channels = 0;

    ~AudioDecoder()
    {
        if (swr)
            swr_free(&swr);
        if (dec)
            avcodec_free_context(&dec);
        if (pkt)
            av_packet_free(&pkt);
        if (clearPkt)
            av_packet_free(&clearPkt);
        if (frame)
            av_frame_free(&frame);
    }

    bool ensure(const AVCodecParameters *par, QString *error)
    {
        if (dec)
            return true;
        const AVCodec *codec = avcodec_find_decoder(par->codec_id);
        if (!codec) {
            *error = QStringLiteral("no decoder for the audio codec");
            return false;
        }
        dec = avcodec_alloc_context3(codec);
        if (!dec) {
            *error = QStringLiteral("out of memory");
            return false;
        }
        int ret = avcodec_parameters_to_context(dec, par);
        if (ret >= 0)
            ret = avcodec_open2(dec, codec, nullptr);
        if (ret < 0) {
            *error = avError(ret);
            return false;
        }
        pkt = av_packet_alloc();
        clearPkt = av_packet_alloc();
        frame = av_frame_alloc();
        if (!pkt || !clearPkt || !frame) {
            *error = QStringLiteral("out of memory");
            return false;
        }
        return true;
    }

    bool appendFrame(AVFrame *f, QString *error)
    {
        if (!swr) {
            rate = f->sample_rate;
            channels = f->ch_layout.nb_channels;
            if (rate <= 0 || channels <= 0) {
                *error = QStringLiteral("the decoded audio has no sample format");
                return false;
            }
            if (swr_alloc_set_opts2(&swr, &f->ch_layout, AV_SAMPLE_FMT_S16, rate, &f->ch_layout,
                                    static_cast<AVSampleFormat>(f->format), f->sample_rate, 0, nullptr) < 0
                || swr_init(swr) < 0) {
                *error = QStringLiteral("cannot convert the decoded audio");
                return false;
            }
            if (onFormat && !onFormat(rate, channels, f->nb_samples, error))
                return false;
        }
        const int outCount = int(av_rescale_rnd(swr_get_delay(swr, rate) + f->nb_samples, rate, f->sample_rate,
                                                AV_ROUND_UP));
        if (outCount <= 0)
            return true;
        QByteArray out;
        out.resize(qsizetype(outCount) * channels * 2);
        uint8_t *outPtr = reinterpret_cast<uint8_t *>(out.data());
        const int converted = swr_convert(swr, &outPtr, outCount, const_cast<const uint8_t **>(f->extended_data),
                                          f->nb_samples);
        if (converted < 0) {
            *error = avError(converted);
            return false;
        }
        out.resize(qsizetype(converted) * channels * 2);
        if (onPcm)
            onPcm(out);
        return true;
    }

    // Receives everything the decoder has for what was sent so far.
    bool drain(QString *error)
    {
        for (;;) {
            const int ret = avcodec_receive_frame(dec, frame);
            if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF)
                return true;
            if (ret < 0) {
                *error = avError(ret);
                return false;
            }
            const bool ok = appendFrame(frame, error);
            av_frame_unref(frame);
            if (!ok)
                return false;
        }
    }

    bool sendPacket(AVPacket *input, QString *error)
    {
        int ret = avcodec_send_packet(dec, input);
        if (ret == AVERROR(EAGAIN)) {
            if (!drain(error))
                return false;
            ret = avcodec_send_packet(dec, input);
        }
        if (ret < 0 && ret != AVERROR_EOF) {
            *error = avError(ret);
            return false;
        }
        return drain(error);
    }

    bool flush(QString *error)
    {
        if (!dec)
            return true;
        const int ret = avcodec_send_packet(dec, nullptr);
        if (ret < 0 && ret != AVERROR_EOF && ret != AVERROR(EAGAIN)) {
            *error = avError(ret);
            return false;
        }
        if (!drain(error))
            return false;
        // drain the resampler's delayed samples too
        if (swr && rate > 0) {
            for (;;) {
                const int delay = int(swr_get_delay(swr, rate));
                if (delay <= 0)
                    break;
                QByteArray out;
                out.resize(qsizetype(delay) * channels * 2);
                uint8_t *outPtr = reinterpret_cast<uint8_t *>(out.data());
                const int converted = swr_convert(swr, &outPtr, delay, nullptr, 0);
                if (converted <= 0)
                    break;
                out.resize(qsizetype(converted) * channels * 2);
                if (onPcm)
                    onPcm(out);
            }
        }
        return true;
    }
};

} // namespace

class DrmDecoder::Private
{
public:
    explicit Private(QString path) : cdmPath(std::move(path)) {}

    struct JobState {
        DrmJob job;
        std::atomic<bool> cancel{false};
    };

    QString cdmPath;
    QMutex mutex;
    QWaitCondition wake;
    QList<std::shared_ptr<JobState>> jobs;
    std::shared_ptr<JobState> running;
    bool quit = false;

    // worker thread only
    DrmDecoder *owner = nullptr;
    QNetworkAccessManager *net = nullptr;
    WidevineCdm cdm;
    bool cdmTried = false;
    bool cdmOk = false;
    QString cdmError;
    std::shared_ptr<DrmStream> currentStream;

    void run(DrmDecoder *decoder);
    bool ensureCdm(QString *error);
    QByteArray fetch(const QUrl &url, const std::shared_ptr<JobState> &job, QString *error);
    QByteArray fetchLicense(const QByteArray &challenge, const QString &token,
                            const std::shared_ptr<JobState> &job, QString *error);
    bool countSamples(const QList<QUrl> &segments, const std::shared_ptr<JobState> &job, qint64 *total,
                      QString *error);
    bool decodeSegment(const QByteArray &init, const QByteArray &segment, AudioDecoder &audio,
                       const std::shared_ptr<JobState> &job, QString *error);
    bool decode(const std::shared_ptr<JobState> &job, QString *error);
};

DrmDecoder::DrmDecoder(QString cdmPath, QObject *parent) : QThread(parent), d(std::make_unique<Private>(std::move(cdmPath)))
{
    // FFmpeg prints by default at info level; segment URLs are signed, so keep it to real errors.
    av_log_set_level(AV_LOG_ERROR);
}

DrmDecoder::~DrmDecoder()
{
    shutdown();
}

void DrmDecoder::submit(const DrmJob &job)
{
    auto state = std::make_shared<Private::JobState>();
    state->job = job;
    {
        QMutexLocker lock(&d->mutex);
        if (d->running)
            d->running->cancel.store(true);
        d->jobs.clear();
        d->jobs.append(state);
        d->wake.wakeAll();
    }
    if (!isRunning())
        start();
}

void DrmDecoder::cancelPending()
{
    QMutexLocker lock(&d->mutex);
    if (d->running)
        d->running->cancel.store(true);
    d->jobs.clear();
    d->wake.wakeAll();
}

void DrmDecoder::shutdown()
{
    {
        QMutexLocker lock(&d->mutex);
        d->quit = true;
        if (d->running)
            d->running->cancel.store(true);
        d->jobs.clear();
        d->wake.wakeAll();
    }
    if (isRunning())
        wait();
}

void DrmDecoder::run()
{
    d->run(this);
}

void DrmDecoder::Private::run(DrmDecoder *decoder)
{
    owner = decoder;
    net = new QNetworkAccessManager;
    for (;;) {
        std::shared_ptr<JobState> job;
        {
            QMutexLocker lock(&mutex);
            while (jobs.isEmpty() && !quit)
                wake.wait(&mutex);
            if (jobs.isEmpty() && quit)
                break;
            job = jobs.takeFirst();
            running = job;
        }
        currentStream.reset();
        QString error;
        const bool ok = decode(job, &error);
        const bool cancelled = job->cancel.load();
        std::shared_ptr<DrmStream> stream = std::move(currentStream);
        currentStream.reset();
        {
            QMutexLocker lock(&mutex);
            if (running == job)
                running.reset();
        }
        if (cancelled) {
            if (stream)
                stream->abort(QStringLiteral("cancelled"));
            continue;
        }
        if (ok && stream) {
            stream->finish();
        } else {
            const QString message = error.isEmpty() ? QStringLiteral("the stream decoded to no audio") : error;
            if (stream)
                stream->abort(message);
            if (owner->onFailed)
                owner->onFailed(job->job.generation, message);
        }
    }
    delete net;
    net = nullptr;
    owner = nullptr;
    cdm.close();  // the CDM must be torn down on the thread that opened it
}

bool DrmDecoder::Private::ensureCdm(QString *error)
{
    if (cdmOk)
        return true;
    if (!cdmTried) {
        cdmTried = true;
        if (cdmPath.isEmpty()) {
            cdmError = QStringLiteral("Widevine CDM is not configured (SOUNDCLOUD_RPC_WIDEVINE_CDM is unset)");
        } else if (!QFileInfo::exists(cdmPath)) {
            cdmError = QStringLiteral("Widevine CDM not found at %1").arg(cdmPath);
        } else {
            cdmOk = cdm.open(cdmPath, &cdmError);
        }
    }
    if (!cdmOk && error)
        *error = cdmError;
    return cdmOk;
}

QByteArray DrmDecoder::Private::fetch(const QUrl &url, const std::shared_ptr<JobState> &job, QString *error)
{
    if (job->cancel)
        return {};
    if (!net)
        net = new QNetworkAccessManager;
    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::UserAgentHeader, QByteArray(kUserAgent));
    req.setRawHeader("Origin", "https://soundcloud.com");
    req.setRawHeader("Referer", "https://soundcloud.com/");
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setTransferTimeout(30000);
    QNetworkReply *reply = net->get(req);
    QEventLoop loop;
    QTimer poll;
    poll.setInterval(100);
    QObject::connect(&poll, &QTimer::timeout, &loop, [&] {
        if (job->cancel)
            reply->abort();
    });
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    poll.start();
    loop.exec();
    poll.stop();
    const auto netError = reply->error();
    const QByteArray data = reply->readAll();
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QString netErrorText = reply->errorString();
    reply->deleteLater();
    if (job->cancel)
        return {};
    if (netError != QNetworkReply::NoError || status < 200 || status >= 300) {
        if (error)
            *error = status > 0 ? QStringLiteral("HTTP %1").arg(status) : netErrorText;
        return {};
    }
    return data;
}

QByteArray DrmDecoder::Private::fetchLicense(const QByteArray &challenge, const QString &token,
                                             const std::shared_ptr<JobState> &job, QString *error)
{
    if (job->cancel)
        return {};
    if (!net)
        net = new QNetworkAccessManager;
    QUrl url(QString::fromLatin1(kLicenseUrl));
    QUrlQuery query;
    query.addQueryItem(QStringLiteral("license_token"), token);
    url.setQuery(query);
    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::ContentTypeHeader, QByteArrayLiteral("application/octet-stream"));
    req.setHeader(QNetworkRequest::UserAgentHeader, QByteArray(kUserAgent));
    req.setRawHeader("Origin", "https://soundcloud.com");
    req.setRawHeader("Referer", "https://soundcloud.com/");
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setTransferTimeout(30000);
    QNetworkReply *reply = net->post(req, challenge);
    QEventLoop loop;
    QTimer poll;
    poll.setInterval(100);
    QObject::connect(&poll, &QTimer::timeout, &loop, [&] {
        if (job->cancel)
            reply->abort();
    });
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    poll.start();
    loop.exec();
    poll.stop();
    const auto netError = reply->error();
    const QByteArray data = reply->readAll();
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QString netErrorText = reply->errorString();
    reply->deleteLater();
    if (job->cancel)
        return {};
    if (netError != QNetworkReply::NoError || status < 200 || status >= 300) {
        if (error)
            *error = status == 403 ? QStringLiteral("the license server refused the license (HTTP 403)")
                                   : status > 0 ? QStringLiteral("license request failed: HTTP %1").arg(status)
                                                : netErrorText;
        return {};
    }
    return data;
}

bool DrmDecoder::Private::countSamples(const QList<QUrl> &segments, const std::shared_ptr<JobState> &job,
                                       qint64 *total, QString *error)
{
    if (segments.isEmpty())
        return false;
    if (!net)
        net = new QNetworkAccessManager;
    struct Pending {
        QNetworkReply *reply = nullptr;
        QByteArray data;
        bool failed = false;
        QString error;
    };
    QList<Pending> pending;
    pending.reserve(segments.size());
    for (const QUrl &url : segments) {
        QNetworkRequest req(url);
        req.setHeader(QNetworkRequest::UserAgentHeader, QByteArray(kUserAgent));
        req.setRawHeader("Origin", "https://soundcloud.com");
        req.setRawHeader("Referer", "https://soundcloud.com/");
        req.setRawHeader("Range", "bytes=0-65535");
        req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
        req.setTransferTimeout(30000);
        Pending p;
        p.reply = net->get(req);
        pending.append(p);
    }
    QEventLoop loop;
    QTimer poll;
    int remaining = pending.size();
    for (int i = 0; i < pending.size(); ++i) {
        QNetworkReply *reply = pending[i].reply;
        QObject::connect(reply, &QNetworkReply::finished, &loop, [&, i] {
            QNetworkReply *r = pending[i].reply;
            const int status = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            pending[i].data = r->readAll();
            if (r->error() != QNetworkReply::NoError || (status != 200 && status != 206)) {
                pending[i].failed = true;
                pending[i].error = status > 0 ? QStringLiteral("HTTP %1").arg(status) : r->errorString();
            }
            r->deleteLater();
            if (--remaining == 0)
                loop.quit();
        });
    }
    poll.setInterval(100);
    QObject::connect(&poll, &QTimer::timeout, &loop, [&] {
        if (!job->cancel)
            return;
        for (const Pending &p : pending) {
            if (p.reply && p.reply->isRunning())
                p.reply->abort();
        }
    });
    poll.start();
    if (remaining > 0)
        loop.exec();
    poll.stop();
    if (job->cancel)
        return false;
    for (const Pending &p : pending) {
        if (p.failed) {
            if (error && error->isEmpty())
                *error = p.error;
            return false;
        }
    }
    qint64 sum = 0;
    for (const Pending &p : pending) {
        qint64 samples = 0;
        if (!sampleCountFromMoof(p.data, &samples)) {
            if (error && error->isEmpty())
                *error = QStringLiteral("cannot read the segment's sample table");
            return false;
        }
        sum += samples;
    }
    if (sum <= 0)
        return false;
    *total = sum;
    return true;
}

bool DrmDecoder::Private::decodeSegment(const QByteArray &init, const QByteArray &segment, AudioDecoder &audio,
                                        const std::shared_ptr<JobState> &job, QString *error)
{
    SegmentDemux demux(init, segment);
    if (!demux.open(error))
        return false;
    const int audioIndex = av_find_best_stream(demux.fmt, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    if (audioIndex < 0) {
        *error = QStringLiteral("the stream has no audio track");
        return false;
    }
    const AVCodecParameters *par = demux.fmt->streams[audioIndex]->codecpar;
    if (!audio.ensure(par, error))
        return false;
    for (;;) {
        if (job->cancel)
            return false;
        const int ret = av_read_frame(demux.fmt, audio.pkt);
        if (ret == AVERROR_EOF)
            break;
        if (ret < 0) {
            *error = avError(ret);
            return false;
        }
        if (audio.pkt->stream_index != audioIndex) {
            av_packet_unref(audio.pkt);
            continue;
        }
        AVPacket *feed = audio.pkt;
        size_t sideSize = 0;
        const uint8_t *side = av_packet_get_side_data(audio.pkt, AV_PKT_DATA_ENCRYPTION_INFO, &sideSize);
        if (side) {
            AVEncryptionInfo *info = av_encryption_info_get_side_data(side, sideSize);
            if (!info) {
                *error = QStringLiteral("cannot read the sample's encryption info");
                av_packet_unref(audio.pkt);
                return false;
            }
            if (info->scheme != MKBETAG('c', 'e', 'n', 'c')) {
                *error = QStringLiteral("unsupported encryption scheme (only CENC is handled)");
                av_encryption_info_free(info);
                av_packet_unref(audio.pkt);
                return false;
            }
            const QByteArray encrypted(reinterpret_cast<const char *>(audio.pkt->data), audio.pkt->size);
            const QByteArray kid(reinterpret_cast<const char *>(info->key_id), int(info->key_id_size));
            const QByteArray iv(reinterpret_cast<const char *>(info->iv), int(info->iv_size));
            QList<QPair<quint32, quint32>> subsamples;
            subsamples.reserve(int(info->subsample_count));
            for (uint32_t i = 0; i < info->subsample_count; ++i)
                subsamples.append({info->subsamples[i].bytes_of_clear_data, info->subsamples[i].bytes_of_protected_data});
            av_encryption_info_free(info);
            const QByteArray clear = cdm.decrypt(encrypted, kid, iv, subsamples, error);
            if (clear.size() != encrypted.size()) {
                if (error->isEmpty())
                    *error = QStringLiteral("the CDM returned no clear sample");
                av_packet_unref(audio.pkt);
                return false;
            }
            av_packet_unref(audio.clearPkt);
            if (av_new_packet(audio.clearPkt, int(clear.size())) < 0) {
                *error = QStringLiteral("out of memory");
                av_packet_unref(audio.pkt);
                return false;
            }
            std::memcpy(audio.clearPkt->data, clear.constData(), size_t(clear.size()));
            audio.clearPkt->pts = audio.pkt->pts;
            audio.clearPkt->dts = audio.pkt->dts;
            audio.clearPkt->duration = audio.pkt->duration;
            audio.clearPkt->stream_index = 0;
            feed = audio.clearPkt;
        }
        const bool ok = audio.sendPacket(feed, error);
        if (feed == audio.clearPkt)
            av_packet_unref(audio.clearPkt);
        av_packet_unref(audio.pkt);
        if (!ok)
            return false;
    }
    return true;
}

bool DrmDecoder::Private::decode(const std::shared_ptr<JobState> &job, QString *error)
{
    if (!ensureCdm(error))
        return false;
    if (job->job.manifestUrl.isEmpty() || job->job.licenseAuthToken.isEmpty()) {
        *error = QStringLiteral("no DRM stream to resolve");
        return false;
    }
    QUrl manifestUrl(job->job.manifestUrl);
    QByteArray pssh;
    ParsedPlaylist playlist;
    bool media = false;
    for (int depth = 0; depth < 3 && !media; ++depth) {
        if (job->cancel)
            return false;
        const QByteArray body = fetch(manifestUrl, job, error);
        if (job->cancel)
            return false;
        if (body.isEmpty()) {
            if (error->isEmpty())
                *error = QStringLiteral("the stream returned no playlist");
            return false;
        }
        ParsedPlaylist parsed;
        if (!parsePlaylist(body, manifestUrl, &parsed, error))
            return false;
        if (!parsed.pssh.isEmpty())
            pssh = parsed.pssh;
        if (parsed.master) {
            if (parsed.variant.isEmpty()) {
                *error = QStringLiteral("the master playlist names no stream");
                return false;
            }
            manifestUrl = parsed.variant;
            continue;
        }
        playlist = parsed;
        media = true;
    }
    if (!media) {
        *error = QStringLiteral("the master playlist names no media playlist");
        return false;
    }
    if (pssh.isEmpty()) {
        *error = QStringLiteral("the stream has no Widevine init data");
        return false;
    }
    if (playlist.init.isEmpty() || playlist.segments.isEmpty()) {
        *error = QStringLiteral("the stream has no media segments");
        return false;
    }

    if (job->cancel)
        return false;
    const QByteArray challenge = cdm.challenge(pssh, error);
    if (challenge.isEmpty()) {
        if (error->isEmpty())
            *error = QStringLiteral("the CDM produced no license challenge");
        return false;
    }
    const QByteArray license = fetchLicense(challenge, job->job.licenseAuthToken, job, error);
    if (job->cancel)
        return false;
    if (license.isEmpty()) {
        if (error->isEmpty())
            *error = QStringLiteral("the license server returned no license");
        return false;
    }
    if (!cdm.update(license, error))
        return false;

    const QByteArray init = fetch(playlist.init, job, error);
    if (job->cancel)
        return false;
    if (init.isEmpty()) {
        if (error->isEmpty())
            *error = QStringLiteral("the stream returned no init segment");
        return false;
    }

    // Exact PCM size: sum the AAC access units in the segments' trun sample tables (small Range
    // requests), so the WAV header handed to QMediaPlayer is final before the first byte plays.
    qint64 totalSamples = 0;
    if (!countSamples(playlist.segments, job, &totalSamples, error)) {
        if (job->cancel)
            return false;
        qWarning() << "DRM stream: sample table unreadable, estimating from the playlist:" << *error;
        totalSamples = 0;
        error->clear();
    }

    AudioDecoder audio;
    audio.onFormat = [this, job, totalSamples, &playlist, &audio](int rate, int channels, int frameSamples,
                                                                  QString *err) -> bool {
        qint64 totalPcm = 0;
        if (totalSamples > 0) {
            totalPcm = totalSamples * qint64(frameSamples) * channels * 2;
        } else {
            const double seconds = playlist.durationSeconds > 0.0 ? playlist.durationSeconds : 0.0;
            if (seconds <= 0.0) {
                *err = QStringLiteral("the stream has no readable duration");
                return false;
            }
            // EXTINF is often a little shorter than the decoded PCM (AAC frame rounding); the extra
            // half second is padded with silence at the end, which is better than cutting frames off
            totalPcm = (qint64(seconds * rate + 0.5) + qint64(rate) / 2) * channels * 2;
        }
        if (totalPcm <= 0 || totalPcm > qint64(0xffffffffu) - 36) {
            *err = QStringLiteral("the stream is too long");
            return false;
        }
        QByteArray header = DrmStream::wavHeader(rate, channels, totalPcm);
        if (header.isEmpty()) {
            *err = QStringLiteral("could not build the audio header");
            return false;
        }
        auto stream = std::make_shared<DrmStream>(std::move(header), totalPcm);
        currentStream = stream;
        audio.onPcm = [stream](const QByteArray &chunk) { stream->append(chunk); };
        if (owner->onStreamReady)
            owner->onStreamReady(job->job.generation, stream);
        return true;
    };

    for (const QUrl &segmentUrl : std::as_const(playlist.segments)) {
        if (job->cancel)
            return false;
        const QByteArray segment = fetch(segmentUrl, job, error);
        if (job->cancel)
            return false;
        if (segment.isEmpty()) {
            if (error->isEmpty())
                *error = QStringLiteral("the stream returned no segment");
            return false;
        }
        if (!decodeSegment(init, segment, audio, job, error))
            return false;
    }
    if (job->cancel)
        return false;
    if (!audio.flush(error))
        return false;
    if (!currentStream) {
        *error = QStringLiteral("the stream decoded to no audio");
        return false;
    }
    return true;
}
