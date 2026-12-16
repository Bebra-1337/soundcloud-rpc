#pragma once

#include <QByteArray>
#include <QList>
#include <QPair>
#include <QString>

// The Widevine CDM loaded as an ordinary native library (libwidevinecdm.so), driven through Chromium's
// CDM interface by the shim in drm/widevine/cdm_shim.cc (taken from the MIT-licensed cdm-host project).
// The CDM keeps its device key and the content keys to itself: this class only creates a license
// challenge, feeds the license response back and asks the CDM to decrypt CENC samples.
//
// All calls must happen on the one thread that called open(), and this class must only be used while
// that thread is the only one using the shim (which keeps the CDM and its host in globals).
class WidevineCdm
{
public:
    WidevineCdm() = default;
    ~WidevineCdm();
    WidevineCdm(const WidevineCdm &) = delete;
    WidevineCdm &operator=(const WidevineCdm &) = delete;

    // 0 on success; error explains a failure. Loading a CDM is process-wide, so a failed open leaves
    // nothing loaded.
    bool open(const QString &libraryPath, QString *error);
    void close();
    bool isOpen() const { return m_open; }

    // initData is the Widevine PSSH box from the stream's manifest/init segment.
    QByteArray challenge(const QByteArray &initData, QString *error);
    bool update(const QByteArray &license, QString *error);
    // scheme is CENC (AES-CTR). subsamples are (clear bytes, protected bytes) pairs; empty means the
    // whole buffer is protected. Returns the clear sample, empty on failure.
    QByteArray decrypt(const QByteArray &data, const QByteArray &keyId, const QByteArray &iv,
                       const QList<QPair<quint32, quint32>> &subsamples, QString *error);

private:
    bool m_open = false;
};
