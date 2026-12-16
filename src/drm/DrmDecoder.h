#pragma once

#include <QByteArray>
#include <QString>
#include <QThread>
#include <functional>
#include <memory>

// One track to prepare for the player: the resolved encrypted HLS manifest and the license token that
// came back with it from the transcoding resolve.
struct DrmJob {
    quint64 generation = 0;
    QString manifestUrl;
    QString licenseAuthToken;
};

class DrmStream;

// Plays a DRM-protected SoundCloud track WITHOUT any browser: fetches its HLS/fMP4 stream, asks the
// Widevine CDM for a license, decrypts every CENC sample with the CDM and decodes the AAC while the
// track plays. As soon as the format and the exact total size are known (after the first decoded
// frames), onStreamReady() hands out a DrmStream the player can start reading at once; the decoder
// keeps appending PCM to it and calls finish() at the end. The work runs on this thread; the callbacks
// are invoked from it with the job's generation (marshal them to the main thread yourself). Results of
// cancelled or superseded jobs are dropped silently.
class DrmDecoder : public QThread
{
public:
    explicit DrmDecoder(QString cdmPath, QObject *parent = nullptr);
    ~DrmDecoder() override;

    // Replaces anything queued and cancels the running job.
    void submit(const DrmJob &job);
    void cancelPending();
    void shutdown();

    // Set before submitting; they stay valid for the life of the thread.
    std::function<void(quint64, const std::shared_ptr<DrmStream> &)> onStreamReady;
    std::function<void(quint64, const QString &)> onFailed;

protected:
    void run() override;

private:
    class Private;
    std::unique_ptr<Private> d;
};
