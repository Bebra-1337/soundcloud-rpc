#include "drm/WidevineCdm.h"

#include <QFile>
#include <QVector>

// C API of drm/widevine/cdm_shim.cc.
extern "C" {
int ch_open(const char *so_path);
void ch_close();
int ch_challenge(const unsigned char *init_data, unsigned int len, unsigned char **out, unsigned int *out_len);
int ch_update(const unsigned char *license, unsigned int len);
int ch_decrypt(const unsigned char *data, unsigned int data_size, const unsigned char *key_id,
               unsigned int key_id_size, const unsigned char *iv, unsigned int iv_size,
               const unsigned int *subs, unsigned int num_subs, unsigned char **out, unsigned int *out_len);
void ch_free(unsigned char *p);
}

WidevineCdm::~WidevineCdm()
{
    close();
}

void WidevineCdm::close()
{
    if (!m_open)
        return;
    ch_close();
    m_open = false;
}

bool WidevineCdm::open(const QString &libraryPath, QString *error)
{
    close();
    const QByteArray path = QFile::encodeName(libraryPath);
    const int rc = ch_open(path.constData());
    if (rc != 0) {
        if (error) {
            static const char *const reasons[] = {
                "cannot load the library",
                "missing CDM entry points",
                "CreateCdmInstance returned null",
                "the CDM failed to initialize",
            };
            *error = QStringLiteral("Widevine CDM: %1 (%2)")
                         .arg(rc >= 1 && rc <= 4 ? QString::fromLatin1(reasons[rc - 1])
                                                 : QStringLiteral("unknown error"))
                         .arg(rc);
        }
        return false;
    }
    m_open = true;
    return true;
}

QByteArray WidevineCdm::challenge(const QByteArray &initData, QString *error)
{
    if (!m_open) {
        if (error)
            *error = QStringLiteral("Widevine CDM is not loaded");
        return {};
    }
    unsigned char *out = nullptr;
    unsigned int len = 0;
    // The CDM works on the host thread and reports through it; the shim pumps that host while waiting.
    const int rc = ch_challenge(reinterpret_cast<const unsigned char *>(initData.constData()),
                                static_cast<unsigned int>(initData.size()), &out, &len);
    if (rc != 0) {
        if (error)
            *error = QStringLiteral("Widevine CDM: license challenge failed (%1)").arg(rc);
        return {};
    }
    QByteArray result(reinterpret_cast<const char *>(out), static_cast<qsizetype>(len));
    ch_free(out);
    return result;
}

bool WidevineCdm::update(const QByteArray &license, QString *error)
{
    if (!m_open) {
        if (error)
            *error = QStringLiteral("Widevine CDM is not loaded");
        return false;
    }
    const int rc = ch_update(reinterpret_cast<const unsigned char *>(license.constData()),
                             static_cast<unsigned int>(license.size()));
    if (rc != 0) {
        if (error)
            *error = QStringLiteral("Widevine CDM: the license was refused (%1)").arg(rc);
        return false;
    }
    return true;
}

QByteArray WidevineCdm::decrypt(const QByteArray &data, const QByteArray &keyId, const QByteArray &iv,
                                const QList<QPair<quint32, quint32>> &subsamples, QString *error)
{
    if (!m_open) {
        if (error)
            *error = QStringLiteral("Widevine CDM is not loaded");
        return {};
    }
    QVector<quint32> subs;
    subs.reserve(subsamples.size() * 2);
    for (const auto &pair : subsamples) {
        subs.append(pair.first);
        subs.append(pair.second);
    }
    unsigned char *out = nullptr;
    unsigned int len = 0;
    const int rc = ch_decrypt(reinterpret_cast<const unsigned char *>(data.constData()),
                              static_cast<unsigned int>(data.size()),
                              reinterpret_cast<const unsigned char *>(keyId.constData()),
                              static_cast<unsigned int>(keyId.size()),
                              reinterpret_cast<const unsigned char *>(iv.constData()),
                              static_cast<unsigned int>(iv.size()), subs.constData(),
                              static_cast<unsigned int>(subsamples.size()), &out, &len);
    if (rc != 0) {
        if (error)
            *error = QStringLiteral("Widevine CDM: decryption failed (%1)").arg(rc);
        return {};
    }
    QByteArray result(reinterpret_cast<const char *>(out), static_cast<qsizetype>(len));
    ch_free(out);
    return result;
}
