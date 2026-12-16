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

// Prepares a DRM-protected SoundCloud track WITHOUT any browser: fetches its HLS/fMP4 stream, asks the
// Widevine CDM for a license, decrypts every CENC sample with the CDM, decodes the AAC and concatenates
// the PCM into a WAV image that the normal QMediaPlayer (FFmpeg backend) can then play. The work runs on
// this thread; decoded() and failed() are called from it with the job's generation (marshal them to the
// main thread yourself). Results of cancelled or superseded jobs are dropped silently.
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
    std::function<void(quint64, const QByteArray &)> onDecoded;
    std::function<void(quint64, const QString &)> onFailed;

protected:
    void run() override;

private:
    class Private;
    std::unique_ptr<Private> d;
};
