#pragma once

#include <QByteArray>
#include <QIODevice>
#include <QMutex>
#include <QString>
#include <QWaitCondition>
#include <atomic>
#include <memory>

// The thread-safe store behind a WAV that is still being decoded. The DRM decoder knows the exact
// size of the finished PCM before it starts (the sum of the AAC frames in the HLS segments), so the
// WAV header is final from the first byte; QMediaPlayer reads the file while the decoder appends to
// it. Reads block until the requested bytes exist, which is what lets the player start after the
// first segment instead of after the whole track.
class DrmStream
{
public:
    DrmStream(QByteArray header, qint64 totalPcmBytes);

    // A 44-byte PCM WAV header for the given format; empty when the sizes are invalid.
    static QByteArray wavHeader(int rate, int channels, qint64 pcmBytes);

    qint64 totalSize() const { return m_header.size() + m_totalPcm; }
    qint64 producedPcm() const;
    qint64 producedSize() const { return m_header.size() + producedPcm(); }

    // Called from the decoder thread. Bytes beyond the announced total are dropped.
    void append(const QByteArray &pcm);
    // End of the track: pads with silence if the decoder produced fewer bytes than announced.
    void finish();
    // Stops readers now (with an error); used for failures, cancellation and source replacement.
    void abort(const QString &error);
    QString error() const;

    // Blocks until pos has data (or the stream ends). Returns bytes copied, 0 at the end, -1 when
    // aborted.
    qint64 readAt(qint64 pos, char *data, qint64 maxLen);
    // Never blocks: real bytes where they exist, zeros for the rest of the file. FFmpeg's format
    // probing may look at the end or the middle of the file before anything plays; those reads must
    // not wait for the decoder to reach that part.
    qint64 readAvailable(qint64 pos, char *data, qint64 maxLen);

private:
    QByteArray m_header;
    qint64 m_totalPcm;
    QByteArray m_pcm;
    mutable QMutex m_mutex;
    mutable QWaitCondition m_cond;
    bool m_finished = false;
    bool m_aborted = false;
    QString m_error;
};

// QMediaPlayer's view of a DrmStream. QMediaPlayer does not take ownership of a source device; the
// owner deletes this (deleteLater) after pointing the player at another source.
class DrmStreamDevice : public QIODevice
{
public:
    explicit DrmStreamDevice(std::shared_ptr<DrmStream> stream);

    bool isSequential() const override { return false; }
    qint64 size() const override;
    qint64 bytesAvailable() const override;
    bool seek(qint64 pos) override;

    // While probing (the default, until the player reports the media loaded), reads beyond the
    // already decoded data return zeros instead of blocking. FFmpeg's loader looks at the end of the
    // file to probe the format; with the whole track still arriving, that would wait for decoding.
    void setProbing(bool on) { m_probing.store(on); }
    bool isProbing() const { return m_probing.load(); }

protected:
    qint64 readData(char *data, qint64 maxLen) override;
    qint64 writeData(const char *data, qint64 len) override;

private:
    std::shared_ptr<DrmStream> m_stream;
    std::atomic<bool> m_probing{true};
};
