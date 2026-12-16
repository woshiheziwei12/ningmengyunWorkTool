#pragma once

#include <QObject>
#include <QUrl>

class QNetworkAccessManager;
class QNetworkReply;

// One job keeps the original account context through restore and cleanup.
class CloudBackupRestore : public QObject
{
    Q_OBJECT
public:
    struct Target {
        int asId;
        int serviceId;
        QString appAsId;
        QByteArray cookie;
    };
    CloudBackupRestore(QNetworkAccessManager *network, const Target &target, QObject *parent);
    void start(const QString &path);

signals:
    void progress(const QString &message);
    void finished(bool success, const QString &message);

private:
    enum class Step { Check, Authorize, Upload, Receipt, List, Restore, Delete };
    void send(Step step, const QString &code = {});
    void receive(Step step, QNetworkReply *reply);
    void cleanup(const QString &outcome, bool restored = false);
    void finish(bool success, const QString &message);

    QNetworkAccessManager *const m_network;
    const Target m_target;
    const QString m_api;
    const QString m_disk;
    const QString m_name;
    QString m_path;
    QString m_uploadError;
    QString m_outcome;
    bool m_uploaded = false;
    bool m_restored = false;
    int m_listAttempts = 0;
    int m_cleanupAttempts = 0;
};
