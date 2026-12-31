#pragma once
#include "T3BackupRestorer.h"
class QTemporaryDir;

// One row per backup set; an unreadable file is retained as a row with readError.
struct BakBackupEntry
{
    QString sourcePath;
    QString qiyouFileName;
    QString backupDescription;
    QStringList compatibleInstances;
    bool aisinoA6 = false;
    T3BackupAnalysis analysis;
    int softwareVersionBuild = 0;
    int compatibilityLevel = 0;
    int backupType = 0;
    QString backupTypeDescription;
    QString readError;
    int mediaFamilyCount = 0;
    bool damaged = false;
    QString mediaSetId;
    qint64 sourceSize = -1;
    qint64 sourceModified = 0;

    bool needsLocalPicker() const { return aisinoA6 || !qiyouFileName.isEmpty(); }
    QString a6AccountName() const
    { return backupDescription.isEmpty() ? analysis.sets.value(0).databaseName : backupDescription; }
};
struct BakBackupBatch
{
    QVector<BakBackupEntry> entries;
    QString readerServer;
    QString targetEndpoint;
    T3ServerInfo targetInfo;
    QString error;
    bool stopped = false;
    std::shared_ptr<QTemporaryDir> unpackedSource;
};
struct BakRestoreSelection
{
    int entryIndex = -1;
    QString targetDatabase;
};
class BakBackupRestorer
{
public:
    using Cancel = T3BackupRestorer::Cancel;
    using Progress = T3BackupRestorer::Progress;
    // Directory scans include subdirectories, without following symbolic links.
    static QStringList discoverFiles(const QString& source, QString* error);
    // Identifies the native SQL Server backup headers used by the BAK reader.
    static bool isSupportedHeader(const QByteArray& header);
    static QString sourceVersionText(const BakBackupEntry& entry);
    static bool isRestorable(const BakBackupEntry& entry);
    static BakBackupBatch read(const QVector<T3SqlConnection>& candidates, const QString& source,
        const QString& stagingDirectory, const Cancel& cancel = {}, const Progress& progress = {}, bool useAgent = true);
    static BakBackupBatch readSuda(const QVector<T3SqlConnection>& candidates, const QString& source,
        const QString& stagingDirectory, const Cancel& cancel = {}, const Progress& progress = {}, bool useAgent = true);
    static BakBackupBatch readQiyou(const QVector<T3SqlConnection>& candidates, const QString& source,
        const QString& stagingDirectory, const Cancel& cancel = {}, const Progress& progress = {});
    static BakBackupBatch readAisinoA6(const QVector<T3SqlConnection>& candidates, const QString& source,
        const QString& stagingDirectory, const Cancel& cancel = {}, const Progress& progress = {});
    // Keeps metadata and per-row failures; only compatible rows prepare a target-visible file.
    static BakBackupBatch validateTarget(const BakBackupBatch& batch, const T3SqlConnection& options,
        const QString& stagingDirectory, const Cancel& cancel = {}, const Progress& progress = {}, bool useAgent = true);
    static BakBackupBatch matchTarget(const BakBackupBatch& batch, const QVector<T3SqlConnection>& candidates,
        const QString& stagingDirectory, const Cancel& cancel = {}, const Progress& progress = {}, bool useAgent = true);
    static QString validateSelections(const BakBackupBatch& batch, const QVector<BakRestoreSelection>& selections);
    static T3RestoreResult restore(const T3SqlConnection& options, const BakBackupBatch& batch,
        const QVector<BakRestoreSelection>& selections, const QString& dataDirectory,
        const QString& logDirectory, const Cancel& cancel = {}, const Progress& progress = {},
        bool registerSuda3000 = false, bool suda5000 = false);
private:
    static BakBackupBatch readFiles(const QVector<T3SqlConnection>& candidates, const QStringList& files,
        const QString& stagingDirectory, const Cancel& cancel, const Progress& progress, bool useAgent);
};
