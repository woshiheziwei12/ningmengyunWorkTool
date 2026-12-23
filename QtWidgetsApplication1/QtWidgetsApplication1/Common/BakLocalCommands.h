#pragma once

#include "BakBackupRestorer.h"
#include "LocalToolServer.h"
#include "DatabaseCleaner.h"
#include <QElapsedTimer>
#include "PlatformBackupRestore.h"

// Keeps the latest generic or platform backup catalog and recent jobs in the workbench.
class BakLocalCommands final : public QObject
{
public:
    explicit BakLocalCommands(QObject *parent = nullptr);
    std::function<void(bool)> busyChanged;
    void dispatch(const QJsonObject &request, LocalToolServer::Reply reply);

private:
    void inspect(const QJsonObject &request, LocalToolServer::Reply reply);
    void restore(const QJsonObject &request, LocalToolServer::Reply reply);
    void setBusy(bool busy);
    void cleanup(bool execute, const QString &token, LocalToolServer::Reply reply);
    friend void runDatabaseCleanerTests();
    std::function<QStringList()> m_discover;
    DatabaseCleaner::OpenLocal m_open;
    QVector<DatabaseCleaner::Catalog> m_cleanupPlan;
    QString m_confirmation;
    QElapsedTimer m_previewAge;
    QJsonObject m_cleanupJob;

    BakBackupBatch m_catalog;
    PlatformBackupCatalog m_platformCatalog;
    QString m_catalogId;
    QString m_stagingDirectory;
    QVector<QJsonObject> m_jobs;
    bool m_busy = false;
};
