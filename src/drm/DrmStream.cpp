#include "drm/DrmStream.h"

#include <QMutexLocker>
#include <algorithm>
#include <cstring>

namespace {

void putU16(QByteArray &out, quint16 v)
{
    const char b[2] = {char(v), char(v >> 8)};
    out.append(b, 2);
}

void putU32(QByteArray &out, quint32 v)
{
    const char b[4] = {char(v), char(v >> 8), char(v >> 16), char(v >> 24)};
    out.append(b, 4);
}

} // namespace

DrmStream::DrmStream(QByteArray header, qint64 totalPcmBytes)
    : m_header(std::move(header)), m_totalPcm(totalPcmBytes)
{
    if (m_totalPcm > 0 && m_totalPcm < (qint64(1) << 30))
        m_pcm.reserve(qsizetype(m_totalPcm));
}

QByteArray DrmStream::wavHeader(int rate, int channels, qint64 pcmBytes)
{
    if (rate <= 0 || channels <= 0 || pcmBytes < 0 || pcmBytes > qint64(0xffffffffu) - 36)
        return {};
    QByteArray wav;
    wav.reserve(44);
    wav.append("RIFF");
    putU32(wav, quint32(36 + pcmBytes));
    wav.append("WAVE");
    wav.append("fmt ");
    putU32(wav, 16);
    putU16(wav, 1);  // PCM
    putU16(wav, quint16(channels));
    putU32(wav, quint32(rate));
    putU32(wav, quint32(rate * channels * 2));
    putU16(wav, quint16(channels * 2));
    putU16(wav, 16);
    wav.append("data");
    putU32(wav, quint32(pcmBytes));
    return wav;
}

qint64 DrmStream::producedPcm() const
{
    QMutexLocker lock(&m_mutex);
    return m_pcm.size();
}

void DrmStream::append(const QByteArray &pcm)
{
    QMutexLocker lock(&m_mutex);
    if (m_finished || m_aborted)
        return;
    const qint64 remaining = m_totalPcm - m_pcm.size();
    if (remaining <= 0)
        return;
    const qint64 n = std::min<qint64>(pcm.size(), remaining);
    if (n > 0)
        m_pcm.append(pcm.constData(), qsizetype(n));
    m_cond.wakeAll();
}

void DrmStream::finish()
{
    QMutexLocker lock(&m_mutex);
    if (m_finished || m_aborted)
        return;
    if (m_pcm.size() < m_totalPcm)
        m_pcm.append(QByteArray(qsizetype(m_totalPcm - m_pcm.size()), '\0'));
    m_finished = true;
    m_cond.wakeAll();
}

void DrmStream::abort(const QString &error)
{
    QMutexLocker lock(&m_mutex);
    if (m_aborted)
        return;
    m_error = error;
    m_aborted = true;
    m_finished = true;
    m_cond.wakeAll();
}

QString DrmStream::error() const
{
    QMutexLocker lock(&m_mutex);
    return m_error;
}

qint64 DrmStream::readAt(qint64 pos, char *data, qint64 maxLen)
{
    if (pos < 0 || maxLen <= 0)
        return 0;
    QMutexLocker lock(&m_mutex);
    for (;;) {
        if (m_aborted)
            return -1;
        const qint64 produced = m_header.size() + m_pcm.size();
        if (pos < produced)
            break;
        if (m_finished)
            return 0;
        m_cond.wait(&m_mutex);
    }

    qint64 copied = 0;
    qint64 remaining = maxLen;
    qint64 at = pos;
    const qint64 headerSize = m_header.size();
    if (at < headerSize) {
        const qint64 n = std::min<qint64>(remaining, headerSize - at);
        std::memcpy(data, m_header.constData() + at, size_t(n));
        data += n;
        at += n;
        remaining -= n;
        copied += n;
    }
    if (remaining > 0) {
        const qint64 pcmPos = at - headerSize;
        if (pcmPos >= 0 && pcmPos < m_pcm.size()) {
            const qint64 n = std::min<qint64>(remaining, m_pcm.size() - pcmPos);
            std::memcpy(data, m_pcm.constData() + pcmPos, size_t(n));
            copied += n;
        }
    }
    return copied;
}

DrmStreamDevice::DrmStreamDevice(std::shared_ptr<DrmStream> stream) : m_stream(std::move(stream))
{
    open(QIODevice::ReadOnly | QIODevice::Unbuffered);
}

qint64 DrmStreamDevice::size() const
{
    return m_stream ? m_stream->totalSize() : 0;
}

qint64 DrmStreamDevice::bytesAvailable() const
{
    return qMax<qint64>(0, size() - pos());
}

bool DrmStreamDevice::seek(qint64 pos)
{
    if (!m_stream || pos < 0 || pos > size())
        return false;
    return QIODevice::seek(pos);
}

qint64 DrmStream::readAvailable(qint64 pos, char *data, qint64 maxLen)
{
    if (pos < 0 || maxLen <= 0)
        return 0;
    QMutexLocker lock(&m_mutex);
    if (m_aborted)
        return -1;
    const qint64 total = m_header.size() + m_totalPcm;
    if (pos >= total)
        return 0;
    const qint64 count = std::min<qint64>(maxLen, total - pos);
    const qint64 produced = m_header.size() + m_pcm.size();
    const qint64 real = pos < produced ? std::min(count, produced - pos) : 0;
    qint64 at = pos;
    qint64 copied = 0;
    if (real > 0) {
        // copy from header / pcm
        if (at < m_header.size()) {
            const qint64 n = std::min(real, m_header.size() - at);
            std::memcpy(data, m_header.constData() + at, size_t(n));
            at += n;
            copied += n;
        }
        const qint64 remainingReal = real - copied;
        if (remainingReal > 0) {
            const qint64 pcmPos = at - m_header.size();
            std::memcpy(data + copied, m_pcm.constData() + pcmPos, size_t(remainingReal));
            at += remainingReal;
            copied += remainingReal;
        }
    }
    if (copied < count)
        std::memset(data + copied, 0, size_t(count - copied));
    return count;
}

qint64 DrmStreamDevice::readData(char *data, qint64 maxLen)
{
    if (!m_stream)
        return -1;
    const qint64 p = pos();
    if (m_probing.load()) {
        // FFmpeg's format probing looks at the start, the middle and the end of the file. Reads near
        // the audio decoded so far wait for the decoder (the probe of the start behaves like normal
        // playback); only far jumps (middle/end) are answered with zeros instead of blocking for the
        // whole track to arrive.
        constexpr qint64 kSlack = qint64(1) << 20;
        if (p > m_stream->producedSize() + kSlack)
            return m_stream->readAvailable(p, data, maxLen);
        return m_stream->readAt(p, data, maxLen);
    }
    // A tail reader runs again right after loading; it must not wait for the end of the track either.
    if (p >= m_stream->totalSize() - 4096)
        return m_stream->readAvailable(p, data, maxLen);
    return m_stream->readAt(p, data, maxLen);
}

qint64 DrmStreamDevice::writeData(const char *, qint64)
{
    return -1;
}
