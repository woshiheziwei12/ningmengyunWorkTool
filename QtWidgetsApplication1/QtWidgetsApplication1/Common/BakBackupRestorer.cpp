#include "BakBackupRestorer.h"
#include "SudaBackupUnpacker.h"
#include "QiyouBackupArchive.h"
#include <QTemporaryDir>
#include "LocalSqlInstances.h"
#include "SqlRestoreRouting.h"
#include "SqlBackupCompatibility.h"
#include "SqlServer211.h"
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QMutex>
#include <QRegularExpression>
#include <QSet>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QSqlRecord>
#include <QUuid>
#include <QVariant>
#include <algorithm>

namespace {
using Cancel = BakBackupRestorer::Cancel;
using Progress = BakBackupRestorer::Progress;
bool stopped(const Cancel& cancel) { return cancel && cancel(); }
void report(const Progress& progress, const QString& text) { if (progress) progress(text); }
QString literal(const QString& value) { return T3BackupRestorer::quoteLiteral(value); }
QString identifier(const QString& value) { return T3BackupRestorer::quoteIdentifier(value); }
QString disk(const QString& value) { return literal(QDir::toNativeSeparators(value)); }
QString redact(QString text, const T3SqlConnection& options)
{ if (!options.password.isEmpty()) text.replace(options.password, "***"); return text; }
bool local(const QString& server) { return LocalSqlInstances::isLocalEndpoint(server); }
bool sameHost(const QString& left, const QString& right)
{ return (local(left) && local(right)) || left.compare(right, Qt::CaseInsensitive) == 0; }
bool unc(const QString& path) { return QDir::fromNativeSeparators(path).startsWith("//"); }
QString pathKey(const QString& path)
{
    QFileInfo file(path);
    const QString canonical = file.canonicalFilePath();
    return QDir::cleanPath(canonical.isEmpty() ? file.absoluteFilePath() : canonical).toCaseFolded();
}
bool systemDatabase(const QString& name)
{
    return QStringList{"master", "model", "msdb", "tempdb", "resource", "mssqlsystemresource", "distribution"}
        .contains(name.toCaseFolded());
}
struct Session
{
    QString name = "BakRestore_" + QUuid::createUuid().toString(QUuid::Id128);
    QSqlDatabase db = QSqlDatabase::addDatabase("QODBC", name);
    ~Session() { db.close(); db = QSqlDatabase(); QSqlDatabase::removeDatabase(name); }
    bool open(const T3SqlConnection& options, QString* error)
    {
        if (!local(options.server) && options.server != SqlServer211::endpoint()) {
            *error = QString::fromUtf8(u8"请选择本地实例或 211。"); return false;
        }
        if (options.windowsAuthentication != local(options.server)
            || (!options.windowsAuthentication && (options.user.isEmpty() || options.password.isEmpty()))) {
            *error = QString::fromUtf8(u8"数据库连接凭据未配置，或身份验证方式与实例不一致。"); return false;
        }
        if (!T3BackupRestorer::availableDrivers().contains(options.driver)) {
            *error = QString::fromUtf8(u8"未安装所选的 32 位 SQL Server ODBC 驱动。"); return false;
        }
        db.setConnectOptions("SQL_ATTR_LOGIN_TIMEOUT=8;SQL_ATTR_CONNECTION_TIMEOUT=15");
        db.setDatabaseName(T3BackupRestorer::connectionString(options));
        if (db.open()) return true;
        *error = redact(db.lastError().text(), options); return false;
    }
};
bool execute(QSqlDatabase& db, const QString& sql, QString* error)
{
    QSqlQuery query(db); query.setForwardOnly(true);
    if (!query.exec(sql)) { *error = query.lastError().text(); return false; }
    do { while (query.next()) {} } while (query.nextResult());
    if (query.lastError().isValid()) { *error = query.lastError().text(); return false; }
    return true;
}
QString parentDirectory(const QString& path)
{ return path.left(qMax(path.lastIndexOf('/'), path.lastIndexOf('\\')) + 1); }
bool liveInfo(QSqlDatabase& db, T3ServerInfo* info, QString* error)
{
    QSqlQuery query(db); query.setForwardOnly(true);
    // Query current engine/internal versions; persisted versions never authorize restore.
    if (!query.exec("SELECT CONVERT(nvarchar(128),SERVERPROPERTY('ServerName')),"
        "CONVERT(nvarchar(128),SERVERPROPERTY('ProductVersion')),"
        "CONVERT(int,DATABASEPROPERTYEX(N'master',N'Version')),"
        "CONVERT(nvarchar(4000),SERVERPROPERTY('InstanceDefaultDataPath')),"
        "CONVERT(nvarchar(4000),SERVERPROPERTY('InstanceDefaultLogPath')),"
        "CONVERT(nvarchar(4000),SERVERPROPERTY('InstanceDefaultBackupPath'))") || !query.next()) {
        *error = query.lastError().text(); return false;
    }
    info->name = query.value(0).toString(); info->version = query.value(1).toString();
    info->databaseVersion = query.value(2).toInt(); info->dataDirectory = query.value(3).toString();
    info->logDirectory = query.value(4).toString(); info->backupDirectory = query.value(5).toString();
    query.finish();
    if (info->dataDirectory.isEmpty() || info->logDirectory.isEmpty()) {
        if (!query.exec("SELECT type,physical_name FROM sys.master_files WHERE database_id=1")) {
            *error = query.lastError().text(); return false;
        }
        while (query.next()) {
            if (query.value(0).toInt() == 0 && info->dataDirectory.isEmpty()) info->dataDirectory = parentDirectory(query.value(1).toString());
            if (query.value(0).toInt() == 1 && info->logDirectory.isEmpty()) info->logDirectory = parentDirectory(query.value(1).toString());
        }
        if (query.lastError().isValid()) { *error = query.lastError().text(); return false; }
    }
    return true;
}
bool existsOnServer(QSqlDatabase& db, const QString& path, QString* error)
{
    QSqlQuery query(db); query.setForwardOnly(true);
    if (!query.exec("EXEC master.dbo.xp_fileexist " + disk(path)) || !query.next() || query.value(0).toInt() != 1) {
        *error = query.lastError().isValid() ? query.lastError().text()
            : QString::fromUtf8(u8"SQL Server 服务无法读取文件：%1").arg(path); return false;
    }
    return true;
}
QString eligibility(const BakBackupEntry& entry)
{
    if (!entry.readError.isEmpty()) return entry.readError;
    if (entry.analysis.sets.size() != 1) return QString::fromUtf8(u8"未读取到有效备份集。");
    if (entry.backupType != 1) return QString::fromUtf8(u8"仅支持完整数据库备份；日志、差异和文件备份仅展示信息。");
    if (entry.mediaFamilyCount != 1) return QString::fromUtf8(u8"分卷或多设备备份不能按单个 BAK 恢复，请提供单文件完整备份。");
    if (entry.damaged) return QString::fromUtf8(u8"备份头标记备份已损坏，禁止恢复。");
    const auto& set = entry.analysis.sets.first();
    if (entry.aisinoA6) {
        if (!set.databaseName.startsWith("A6", Qt::CaseInsensitive))
            return QStringLiteral("原库名不以 A6 开头，未识别为航天 A6 业务库。");
        const QString name = entry.a6AccountName();
        if (name.size() > 255 || name.contains(QChar(0)) || name.contains('\r') || name.contains('\n'))
            return QStringLiteral("航天 A6 备份中的账套名称无效。");
    }
    if (set.backupSetId.isEmpty() || set.position <= 0 || set.databaseName.isEmpty()) return QString::fromUtf8(u8"备份身份信息不完整，禁止恢复。");
    if (systemDatabase(set.databaseName)) return QString::fromUtf8(u8"此入口不支持恢复 SQL Server 系统数据库。");
    if (!SqlBackupCompatibility::known(set)) return QString::fromUtf8(u8"无法确认备份来源版本，禁止恢复。");
    return {};
}
QVector<BakBackupEntry> readHeaders(QSqlDatabase& db, const QString& source, const QString& prepared,
    const T3SqlConnection& options, const T3ServerInfo& info, const std::shared_ptr<QString>& lease,
    const Cancel& cancel, QString* error)
{
    QVector<BakBackupEntry> result;
    QSqlQuery label(db); label.setForwardOnly(true);
    int families = 0; QString mediaId;
    if (!label.exec("RESTORE LABELONLY FROM DISK=" + disk(prepared)) || !label.next()) {
        *error = label.lastError().text(); if (error->isEmpty()) *error = QString::fromUtf8(u8"无法读取备份介质信息。"); return result;
    }
    families = label.value(label.record().indexOf("FamilyCount")).toInt();
    mediaId = label.value(label.record().indexOf("MediaSetId")).toString();
    label.finish();
    if (stopped(cancel)) { *error = QString::fromUtf8(u8"已取消读取。"); return result; }
    QSqlQuery query(db); query.setForwardOnly(true);
    if (!query.exec("RESTORE HEADERONLY FROM DISK=" + disk(prepared))) { *error = query.lastError().text(); return result; }
    const auto columns = query.record();
    const QStringList required{"Position", "DatabaseName", "BackupType", "BackupSetGUID", "DatabaseVersion",
        "SoftwareVersionMajor", "SoftwareVersionMinor", "SoftwareVersionBuild", "CompatibilityLevel", "BackupFinishDate"};
    for (const auto& field : required) if (columns.indexOf(field) < 0) {
        *error = QString::fromUtf8(u8"备份头缺少字段：%1；请使用可读取该版本的实例。").arg(field); return {};
    }
    const QFileInfo sourceInfo(source);
    while (query.next()) {
        if (stopped(cancel)) { *error = QString::fromUtf8(u8"已取消读取。"); return {}; }
        BakBackupEntry entry; entry.sourcePath = source;
        entry.sourceSize = sourceInfo.size(); entry.sourceModified = sourceInfo.lastModified().toMSecsSinceEpoch();
        T3BackupSet set;
        const auto value = [&](const char* name) { return query.value(columns.indexOf(name)); };
        set.position = value("Position").toInt(); set.databaseName = value("DatabaseName").toString();
        set.backupDate = value("BackupFinishDate").toDateTime().toString("yyyy-MM-dd HH:mm:ss");
        set.backupSetId = value("BackupSetGUID").toString(); set.databaseVersion = value("DatabaseVersion").toInt();
        set.softwareVersionMajor = value("SoftwareVersionMajor").toInt(); set.softwareVersionMinor = value("SoftwareVersionMinor").toInt();
        entry.softwareVersionBuild = value("SoftwareVersionBuild").toInt(); entry.compatibilityLevel = value("CompatibilityLevel").toInt();
        entry.backupType = value("BackupType").toInt(); entry.backupTypeDescription = value("BackupTypeDescription").toString();
        if (columns.indexOf("BackupDescription") >= 0)
            entry.backupDescription = value("BackupDescription").toString().trimmed();
        entry.damaged = value("IsDamaged").toBool(); entry.mediaFamilyCount = families; entry.mediaSetId = mediaId;
        entry.analysis.sets.append(set); entry.analysis.server = info; entry.analysis.preparedPath = prepared;
        entry.analysis.preparedServer = options.server; entry.analysis.targetServer = options.server; entry.analysis.stagingFile = lease;
        entry.analysis.error = eligibility(entry);
        if (entry.analysis.error.isEmpty()) entry.analysis.error = SqlBackupCompatibility::error(entry.analysis.sets, info);
        entry.analysis.success = entry.analysis.error.isEmpty(); result.append(entry);
    }
    if (query.lastError().isValid()) { *error = query.lastError().text(); return {}; }
    if (result.isEmpty()) *error = QString::fromUtf8(u8"文件中未读取到备份集。");
    return result;
}
RemoteTransferredFile stage(const T3SqlConnection& options, const QString& source, QString directory,
    const Cancel& cancel, const Progress& progress, bool useAgent)
{
    RemoteTransferredFile result;
    directory = SqlServer211::stagingDirectory(options.server, directory);
    if (local(options.server)) {
        if (directory.isEmpty()) directory = SqlServer211::localStagingRoot();
    } else if (!unc(directory)) {
        result.error = QString::fromUtf8(u8"远程恢复需要双方可访问的 UNC 共享暂存目录。"); return result;
    }
    return SqlRestoreRouting::copyPreparedFile(options, source, directory, useAgent, cancel, progress);
}
bool unchanged(const BakBackupEntry& entry)
{
    const QFileInfo current(entry.sourcePath);
    return current.isFile() && current.size() == entry.sourceSize
        && current.lastModified().toMSecsSinceEpoch() == entry.sourceModified;
}
void failTarget(BakBackupEntry& entry, const QString& error)
{ entry.analysis.success = false; entry.analysis.error = error; entry.analysis.targetServer.clear(); }
bool sameBackup(const BakBackupEntry& saved, const BakBackupEntry& actual)
{
    if (!eligibility(actual).isEmpty() || saved.analysis.sets.size() != 1) return false;
    const auto& before = saved.analysis.sets.first(); const auto& now = actual.analysis.sets.first();
    return (!saved.aisinoA6 || actual.backupDescription == saved.backupDescription)
        && actual.mediaSetId == saved.mediaSetId && now.position == before.position
        && now.backupSetId == before.backupSetId && now.databaseName == before.databaseName
        && now.databaseVersion == before.databaseVersion && now.backupDate == before.backupDate
        && now.softwareVersionMajor == before.softwareVersionMajor && now.softwareVersionMinor == before.softwareVersionMinor
        && actual.softwareVersionBuild == saved.softwareVersionBuild && actual.compatibilityLevel == saved.compatibilityLevel;
}
}

QStringList BakBackupRestorer::discoverFiles(const QString& source, QString* error)
{
    error->clear(); const QFileInfo info(source.trimmed()); QStringList files;
    if (info.isFile() && info.suffix().compare("bak", Qt::CaseInsensitive) == 0) files.append(info.absoluteFilePath());
    else if (info.isDir()) {
        QDirIterator iterator(info.absoluteFilePath(), QDir::Files | QDir::NoDotAndDotDot | QDir::NoSymLinks | QDir::Hidden,
            QDirIterator::Subdirectories);
        while (iterator.hasNext()) {
            const QFileInfo file(iterator.next());
            if (file.suffix().compare("bak", Qt::CaseInsensitive) == 0) files.append(file.absoluteFilePath());
        }
    } else *error = QString::fromUtf8(u8"请选择一个 BAK 文件或包含 BAK 文件的目录。");
    files.sort(Qt::CaseInsensitive);
    if (files.isEmpty() && error->isEmpty()) *error = QString::fromUtf8(u8"所选目录及子目录中没有 BAK 文件。");
    return files;
}
QString BakBackupRestorer::sourceVersionText(const BakBackupEntry& entry)
{
    if (entry.analysis.sets.size() != 1) return QString::fromUtf8(u8"版本未知");
    const auto& set = entry.analysis.sets.first();
    if (!SqlBackupCompatibility::known(set)) return QString::fromUtf8(u8"版本未知（%1.%2.%3）")
        .arg(set.softwareVersionMajor).arg(set.softwareVersionMinor).arg(entry.softwareVersionBuild);
    if (set.softwareVersionMajor == 0)
        return SqlBackupCompatibility::versionName(SqlBackupCompatibility::sourceVersion(set))
            + QString::fromUtf8(u8"（依据内部版本识别；备份头未提供完整引擎版本号）");
    return QStringLiteral("%1 / %2.%3.%4").arg(SqlBackupCompatibility::versionName(SqlBackupCompatibility::sourceVersion(set)))
        .arg(set.softwareVersionMajor).arg(set.softwareVersionMinor).arg(entry.softwareVersionBuild);
}
bool BakBackupRestorer::isRestorable(const BakBackupEntry& entry) { return eligibility(entry).isEmpty(); }

bool BakBackupRestorer::isSupportedHeader(const QByteArray& header)
{
    return header.startsWith("TAPE") || header.startsWith("MSSQLBAK");
}

BakBackupBatch BakBackupRestorer::read(const QVector<T3SqlConnection>& candidates, const QString& source,
    const QString& stagingDirectory, const Cancel& cancel, const Progress& progress, bool useAgent)
{
    BakBackupBatch result;
    const auto files = discoverFiles(source, &result.error); if (files.isEmpty()) return result;
    return readFiles(candidates, files, stagingDirectory, cancel, progress, useAgent);
}

BakBackupBatch BakBackupRestorer::readAisinoA6(const QVector<T3SqlConnection>& candidates, const QString& source,
    const QString& stagingDirectory, const Cancel& cancel, const Progress& progress)
{
    BakBackupBatch result;
    const QFileInfo file(source);
    if (!file.isFile() || !QStringList{"dat", "bak"}.contains(file.suffix().toLower())) {
        result.error = QStringLiteral("请选择航天 A6 的 DAT 或 BAK 备份文件。");
        return result;
    }
    QVector<T3SqlConnection> locals;
    for (const auto& candidate : candidates)
        if (local(candidate.server) && candidate.windowsAuthentication) locals.append(candidate);
    if (locals.isEmpty() || unc(file.absoluteFilePath())) {
        result.error = QStringLiteral("航天 A6 仅支持本机 SQL Server 和本地备份。");
        return result;
    }
    result = readFiles(locals, {file.absoluteFilePath()}, stagingDirectory, cancel, progress, false);
    for (auto& entry : result.entries) {
        entry.aisinoA6 = true;
        const auto error = eligibility(entry);
        if (!error.isEmpty()) failTarget(entry, error);
    }
    return result;
}

BakBackupBatch BakBackupRestorer::readFiles(const QVector<T3SqlConnection>& candidates, const QStringList& files,
    const QString& stagingDirectory, const Cancel& cancel, const Progress& progress, bool useAgent)
{
    BakBackupBatch result;
    struct Reader { T3SqlConnection options; T3ServerInfo info; };
    QVector<Reader> readers; QStringList failures;
    // Local readers first; querying a remote instance is unnecessary when a local reader works.
    for (bool remote : {false, true}) {
        for (const auto& options : candidates) {
            if (stopped(cancel)) break;
            if (remote == local(options.server)) continue;
            Reader reader; reader.options = options; Session session; QString error;
            if (!session.open(options, &error) || !liveInfo(session.db, &reader.info, &error)) {
                failures.append(options.server + ": " + redact(error, options)); continue;
            }
            readers.append(reader);
            if (local(options.server)) LocalSqlInstances::cacheVersion(options.server, reader.info.version, reader.info.databaseVersion);
        }
        if (!readers.isEmpty() || stopped(cancel)) break;
    }
    // Prefer the current/default destination, even if a newer server reads the header.
    const auto destinations = readers;
    std::stable_sort(readers.begin(), readers.end(), [](const Reader& a, const Reader& b) {
        return SqlBackupCompatibility::engineVersion(a.info.version) > SqlBackupCompatibility::engineVersion(b.info.version);
    });
    if (!readers.isEmpty()) result.readerServer = readers.first().options.server;
    for (const auto& file : files) {
        BakBackupEntry failed; failed.sourcePath = file;
        if (stopped(cancel)) {
            result.stopped = true; failed.readError = QString::fromUtf8(u8"已取消，尚未读取此文件。");
            failed.analysis.error = failed.readError; result.entries.append(failed); continue;
        }
        report(progress, QString::fromUtf8(u8"读取备份版本：%1").arg(QDir::toNativeSeparators(file)));
        QFile input(file);
        if (!input.open(QIODevice::ReadOnly)) failed.readError = input.errorString();
        else {
            const auto header = input.peek(8); input.close();
            if (!isSupportedHeader(header))
                failed.readError = QString::fromUtf8(u8"不是 SQL Server 原生备份文件。");
        }
        QStringList errors;
        QVector<BakBackupEntry> entries; RemoteTransferredFile staged;
        if (failed.readError.isEmpty()) for (const auto& reader : readers) {
            if (stopped(cancel)) break;
            Session session; QString error;
            if (!session.open(reader.options, &error)) { errors.append(redact(error, reader.options)); continue; }
            QString prepared = file; std::shared_ptr<QString> lease;
            // A local server reads the original only; it never opens a user file for writing.
            const bool canUseOriginal = (local(reader.options.server) || unc(file))
                && existsOnServer(session.db, file, &error);
            if (!canUseOriginal) {
                if (staged.serverPath.isEmpty()) staged = stage(reader.options, file, stagingDirectory, cancel, progress, useAgent);
                if (!staged.error.isEmpty()) { errors.append(redact(staged.error, reader.options)); continue; }
                prepared = staged.serverPath; lease = staged.job;
            }
            error.clear(); entries = readHeaders(session.db, file, prepared, reader.options, reader.info, lease, cancel, &error);
            if (!entries.isEmpty()) break;
            errors.append(reader.options.server + ": " + redact(error, reader.options));
        }
        if (!entries.isEmpty()) {
            for (auto& entry : entries) {
                if (!isRestorable(entry)) continue;
                for (const auto& target : destinations)
                    if (SqlBackupCompatibility::error(entry.analysis.sets, target.info).isEmpty())
                        entry.compatibleInstances.append(target.options.server);
            }
            result.entries += entries;
        }
        else {
            if (failed.readError.isEmpty()) failed.readError = stopped(cancel) ? QString::fromUtf8(u8"已取消读取。"): readers.isEmpty()
                ? QString::fromUtf8(u8"没有可读取备份头的 SQL Server 实例。%1").arg(failures.join("\n")) : errors.join("\n");
            failed.analysis.error = failed.readError; result.entries.append(failed);
        }
    }
    result.stopped = result.stopped || stopped(cancel);
    if (result.stopped) result.error = QString::fromUtf8(u8"读取已取消，已发现的文件及已读取版本保留。");
    else if (readers.isEmpty()) result.error = QString::fromUtf8(u8"没有可用的 SQL Server 实例；文件清单已保留。");
    return result;
}

BakBackupBatch BakBackupRestorer::validateTarget(const BakBackupBatch& batch, const T3SqlConnection& options,
    const QString& stagingDirectory, const Cancel& cancel, const Progress& progress, bool useAgent)
{
    BakBackupBatch result = batch; result.error.clear(); result.stopped = false;
    result.targetEndpoint = options.server;
    result.targetInfo = {};
    if (!local(options.server) || !options.windowsAuthentication) {
        for (const auto& entry : batch.entries) if (entry.needsLocalPicker()) {
            result.error = QStringLiteral("此备份仅支持本机 SQL Server 和 Windows 身份验证。");
            for (auto& row : result.entries) failTarget(row, result.error);
            return result;
        }
    }
    Session session; T3ServerInfo info; QString error;
    if (!session.open(options, &error) || !liveInfo(session.db, &info, &error)) {
        result.error = redact(error, options);
        for (auto& entry : result.entries) failTarget(entry, entry.readError.isEmpty() ? result.error : entry.readError);
        return result;
    }
    result.targetInfo = info;
    if (local(options.server)) LocalSqlInstances::cacheVersion(options.server, info.version, info.databaseVersion);
    QMap<QString, RemoteTransferredFile> copies;
    for (auto& entry : result.entries) {
        entry.analysis.server = info;
        if (stopped(cancel)) { result.stopped = true; failTarget(entry, QString::fromUtf8(u8"目标校验已取消。")); continue; }
        QString problem = eligibility(entry);
        if (problem.isEmpty()) problem = SqlBackupCompatibility::error(entry.analysis.sets, info);
        if (problem.isEmpty() && !unchanged(entry)) problem = QString::fromUtf8(u8"源备份已变更或不存在，请重新读取。");
        if (!problem.isEmpty()) { failTarget(entry, problem); continue; }
        const bool usable = (sameHost(entry.analysis.preparedServer, options.server) || unc(entry.analysis.preparedPath))
            && existsOnServer(session.db, entry.analysis.preparedPath, &problem);
        if (!usable) {
            const QString key = pathKey(entry.sourcePath);
            if (!copies.contains(key)) {
                report(progress, QString::fromUtf8(u8"为目标实例准备备份：%1").arg(QFileInfo(entry.sourcePath).fileName()));
                copies.insert(key, stage(options, entry.sourcePath, stagingDirectory, cancel, progress, useAgent));
            }
            const auto copy = copies.value(key);
            if (!copy.error.isEmpty()) { failTarget(entry, redact(copy.error, options)); continue; }
            entry.analysis.preparedPath = copy.serverPath; entry.analysis.stagingFile = copy.job;
            entry.analysis.preparedServer = options.server;
            if (!existsOnServer(session.db, copy.serverPath, &problem)) { failTarget(entry, redact(problem, options)); continue; }
        }
        entry.analysis.targetServer = options.server; entry.analysis.error.clear(); entry.analysis.success = true;
    }
    if (result.stopped) result.error = QString::fromUtf8(u8"目标校验已取消，备份清单已保留。");
    return result;
}

BakBackupBatch BakBackupRestorer::matchTarget(const BakBackupBatch& batch, const QVector<T3SqlConnection>& candidates,
    const QString& stagingDirectory, const Cancel& cancel, const Progress& progress, bool useAgent)
{
    BakBackupBatch first = batch;
    QVector<T3BackupSet> sets;
    for (const auto& entry : batch.entries)
        if (isRestorable(entry)) sets.append(entry.analysis.sets.first());
    if (sets.isEmpty()) {
        if (first.error.isEmpty()) first.error = QStringLiteral("没有可恢复的完整备份，请检查清单中的原因。");
        return first;
    }
    const auto versions = SqlRestoreRouting::cachedVersions(candidates);
    QStringList failures;
    for (int i = 0; i < candidates.size() && !stopped(cancel); ++i) {
        const auto& options = candidates.at(i);
        const auto version = versions.value(options.server).version;
        if (i > 0 && !SqlBackupCompatibility::versionMaySupport(sets, version)) {
            failures.append(QStringLiteral("%1：版本 %2 不兼容。").arg(options.server, version));
            continue;
        }
        report(progress, QStringLiteral("校验恢复实例 %1……").arg(options.server));
        auto checked = validateTarget(batch, options, stagingDirectory, cancel, progress, useAgent);
        if (i == 0) first = checked;
        if (stopped(cancel)) break;
        QString reason = checked.error;
        if (reason.isEmpty()) reason = SqlBackupCompatibility::error(sets, checked.targetInfo);
        if (reason.isEmpty()) {
            if (std::any_of(checked.entries.cbegin(), checked.entries.cend(),
                    [](const BakBackupEntry& entry) { return entry.analysis.success; })) {
                report(progress, QStringLiteral("已选择可恢复的实例 %1（%2 / %3）。").arg(options.server,
                    SqlBackupCompatibility::versionName(SqlBackupCompatibility::engineVersion(checked.targetInfo.version)),
                    checked.targetInfo.version));
                return checked;
            }
            for (const auto& entry : checked.entries) {
                if (isRestorable(entry)) {
                    failures.append(options.server + QStringLiteral("：") + entry.analysis.error);
                    break;
                }
            }
            break; // The engine is compatible. Surface the file error on this target.
        }
        failures.append(options.server + QStringLiteral("：") + reason);
    }
    first.stopped = stopped(cancel);
    // A directory can mix SQL Server 2000 and recent backups with no common
    // engine. Keep individually usable rows on the current instance.
    if (!first.stopped && std::any_of(first.entries.cbegin(), first.entries.cend(),
            [](const BakBackupEntry& entry) { return entry.analysis.success; }) && !first.targetEndpoint.isEmpty()) {
        report(progress, QStringLiteral("没有同时兼容全部备份的实例，已保留当前实例可恢复的项目，请按版本分批恢复。"));
        return first;
    }
    first.error = first.stopped ? QStringLiteral("已取消匹配恢复实例。")
        : QStringLiteral("未找到可直接恢复此备份的实例。") + SqlBackupCompatibility::summary(sets)
            + QStringLiteral("\n") + failures.join('\n');
    for (auto& entry : first.entries)
        if (entry.analysis.success) failTarget(entry, first.error);
    return first;
}

BakBackupBatch BakBackupRestorer::readQiyou(const QVector<T3SqlConnection>& candidates, const QString& source,
    const QString& stagingDirectory, const Cancel& cancel, const Progress& progress)
{
    BakBackupBatch result;
    QVector<T3SqlConnection> locals;
    for (const auto& candidate : candidates)
        if (local(candidate.server) && candidate.windowsAuthentication) locals.append(candidate);
    if (locals.isEmpty()) {
        result.error = QStringLiteral("企友 3E 仅支持本机 SQL Server 和 Windows 身份验证。");
        return result;
    }
    const QFileInfo input(source);
    const bool zip = input.suffix().toLower() == "zip";
    if (!input.isFile() || (!zip && input.suffix().toLower() != "bak")) {
        result.error = QStringLiteral("请选择企友 3E 的 ZIP 或 BAK 文件。");
        return result;
    }
    std::shared_ptr<QTemporaryDir> temp;
    QMap<QString, QString> labels;
    if (zip) {
        temp = std::make_shared<QTemporaryDir>();
        if (!temp->isValid()) { result.error = temp->errorString(); return result; }
        report(progress, QStringLiteral("正在提取企友 3E 备份并校验 BAK 完整性…"));
        try {
            labels = QiyouBackupArchive::extract(source, QDir(temp->path()), cancel);
        } catch (const QString& error) {
            result.error = error;
            result.stopped = stopped(cancel);
            return result;
        }
    }
    result = read(locals, zip ? temp->path() : source, stagingDirectory, cancel, progress);
    result.unpackedSource = temp;
    for (auto& entry : result.entries) {
        const QString fileName = QFileInfo(entry.sourcePath).fileName();
        entry.qiyouFileName = labels.value(fileName, fileName);
        const auto name = entry.analysis.sets.value(0).databaseName;
        if (entry.readError.isEmpty() && (!name.startsWith("CF3E_", Qt::CaseInsensitive)
            || name.compare("CF3E_Admin", Qt::CaseInsensitive) == 0)) {
            entry.readError = QStringLiteral("未识别为企友 3E 业务库，请用通用 BAK 入口检查。");
            failTarget(entry, entry.readError);
        }
    }
    return result;
}

BakBackupBatch BakBackupRestorer::readSuda(const QVector<T3SqlConnection>& candidates, const QString& source,
    const QString& stagingDirectory, const Cancel& cancel, const Progress& progress, bool useAgent)
{
    BakBackupBatch result;
    QFile input(source);
    if (!QFileInfo(source).isFile() || !input.open(QIODevice::ReadOnly)) {
        result.error = QStringLiteral("请选择可读取的速达备份文件。");
        return result;
    }
    const bool native = isSupportedHeader(input.peek(8));
    input.close();
    if (native && QFileInfo(source).suffix().compare("bak", Qt::CaseInsensitive) == 0)
        return read(candidates, source, stagingDirectory, cancel, progress, useAgent);
    auto temp = std::make_shared<QTemporaryDir>();
    if (!temp->isValid()) { result.error = temp->errorString(); return result; }
    const QString unpacked = temp->filePath(QFileInfo(source).completeBaseName() + ".bak");
    if (native) {
        if (!QFile::copy(source, unpacked)) { result.error = QStringLiteral("无法暂存原生备份。"); return result; }
    } else {
        report(progress, QStringLiteral("正在解包速达备份……"));
        const auto decoded = SudaBackupUnpacker::unpack(source.toStdWString(), unpacked.toStdWString(),
            16ULL * 1024 * 1024 * 1024, cancel);
        if (!decoded.success) { result.error = QString::fromUtf8(decoded.error.c_str()); return result; }
    }
    result = read(candidates, unpacked, stagingDirectory, cancel, progress, useAgent);
    result.unpackedSource = temp;
    return result;
}

// A repeat run may repair the picker without restoring the business database.
// Sibling accounts can have the same family GUID, so require the latest full
// restore for this exact target to match the selected backup set as well.
static bool sameFullRestore(QSqlDatabase& db, const QString& database, const QString& backupId)
{
    QSqlQuery query(db);
    const auto id = QUuid(backupId);
    return !id.isNull() && query.exec(
        "SELECT TOP 1 b.backup_set_uuid, b.family_guid, d.family_guid "
        "FROM msdb.dbo.restorehistory h JOIN msdb.dbo.backupset b ON b.backup_set_id=h.backup_set_id "
        "JOIN sys.database_recovery_status d ON d.database_id=DB_ID(h.destination_database_name) "
        "WHERE h.restore_type='D' AND h.destination_database_name=" + literal(database) +
        " AND DATABASEPROPERTYEX(h.destination_database_name,'Status')='ONLINE' "
        "ORDER BY h.restore_history_id DESC")
        && query.next() && QUuid(query.value(0).toString()) == id && !query.value(1).isNull()
        && query.value(1).toString() == query.value(2).toString();
}

// Only maintain our own minimal account picker. Never change a vendor's
// existing CF3E_Admin database or replace an existing picker entry.
static QString registerQiyou(QSqlDatabase& db, const QString& database)
{
    QSqlQuery query(db);
    const auto business = identifier(database);
    if (!query.exec("SELECT COUNT(*) FROM " + business +
                    ".sys.tables WHERE name IN ('Sys_Cs','zh_kjkm','Sys_Zt') AND schema_id=1")
        || !query.next() || query.value(0).toInt() != 3)
        return QStringLiteral("未确认企友 Sys_Cs、zh_kjkm 和 Sys_Zt 业务表，未登记。") + query.lastError().text();
    query.finish();
    if (!query.exec("SELECT TOP 2 ZtMc,Dwmc FROM " + business + ".dbo.Sys_Zt") || !query.next())
        return QStringLiteral("无法读取企友 Sys_Zt 账套信息。") + query.lastError().text();
    QString company = query.value(0).toString().trimmed();
    if (company.isEmpty()) company = query.value(1).toString().trimmed();
    if (query.next() || query.lastError().isValid() || company.isEmpty() || company.size() > 255
        || company.contains("||") || database.contains("||"))
        return QStringLiteral("Sys_Zt 未提供唯一有效的账套名，或库名含导账分隔符。");
    query.finish();
    if (!query.exec("SELECT DB_ID(N'CF3E_Admin')") || !query.next())
        return QStringLiteral("无法检查 CF3E_Admin。") + query.lastError().text();
    const bool create = query.value(0).isNull();
    query.finish();
    QString error;
    if (create) {
        if (!execute(db, "CREATE DATABASE [CF3E_Admin]", &error)) return error;
        if (!execute(db, "CREATE TABLE CF3E_Admin.dbo.Zt_Gl (Sjkmc nvarchar(128) NOT NULL,"
                     " Ztmc nvarchar(255) NOT NULL, CONSTRAINT PK_LemonWorkTool_Qiyou PRIMARY KEY(Sjkmc))", &error))
            return error;
    }
    if (!query.exec("SELECT 1 FROM CF3E_Admin.sys.key_constraints WHERE name=N'PK_LemonWorkTool_Qiyou' "
                    "AND parent_object_id=OBJECT_ID(N'CF3E_Admin.dbo.Zt_Gl',N'U')") || !query.next())
        return QStringLiteral("已有 CF3E_Admin 非本工具创建或结构不匹配，未写入。");
    query.finish();
    const auto key = literal(database);
    if (!execute(db, "IF NOT EXISTS (SELECT 1 FROM CF3E_Admin.dbo.Zt_Gl WHERE Sjkmc=" + key +
        ") INSERT INTO CF3E_Admin.dbo.Zt_Gl (Sjkmc,Ztmc) VALUES (" + key + "," + literal(company) + ")", &error))
        return error;
    if (!query.exec("SELECT Sjkmc + '||' + Ztmc FROM CF3E_Admin.dbo.Zt_Gl WHERE Sjkmc=" + key)
        || !query.next() || query.value(0).toString() != database + "||" + company)
        return QStringLiteral("控制库回读失败或已有同库不同名的登记，未覆盖原记录。");
    return {};
}

// The importer selects DBNAME, ACCNAME in acc_sys, then reads the GL start
// period from the selected database. A DAT file contains only that business DB.
static QString checkA6Control(QSqlDatabase& db, const QString& database, const QString& account, bool write)
{
    QSqlQuery query(db);
    if (!query.exec("SELECT DB_ID(N'acc_sys')") || !query.next())
        return QStringLiteral("无法检查 acc_sys 控制库。") + query.lastError().text();
    const bool create = query.value(0).isNull();
    query.finish();
    QString error;
    if (create) {
        if (!write) return {};
        if (!execute(db, "CREATE DATABASE [acc_sys]", &error)
            || !execute(db, "CREATE TABLE acc_sys.dbo.accinfo (DBNAME nvarchar(128) NOT NULL,"
                " ACCNAME nvarchar(255) NOT NULL, CONSTRAINT PK_LemonWorkTool_A6 PRIMARY KEY(DBNAME))", &error))
            return error;
    }
    const auto key = literal(database);
    const auto select = "SELECT TOP 2 DBNAME,ACCNAME FROM acc_sys.dbo.accinfo WHERE DBNAME=" + key;
    if (!query.exec(select))
        return QStringLiteral("已有 acc_sys 无法读取账套列表，未修改。") + query.lastError().text();
    if (query.next()) {
        const bool match = query.value(0).toString() == database && query.value(1).toString() == account;
        if (!match || query.next() || query.lastError().isValid())
            return QStringLiteral("acc_sys 已有同库名的不同登记或重复记录，拒绝覆盖。");
        return {};
    }
    if (query.lastError().isValid()) return query.lastError().text();
    query.finish();
    // An existing vendor system may require more columns or other tables.
    if (!query.exec("SELECT 1 FROM acc_sys.sys.key_constraints WHERE name=N'PK_LemonWorkTool_A6'"
                    " AND parent_object_id=OBJECT_ID(N'acc_sys.dbo.accinfo',N'U')") || !query.next())
        return QStringLiteral("已有 acc_sys 非本工具创建或结构不匹配，未写入。");
    query.finish();
    if (!write) return {};
    if (!execute(db, "INSERT INTO acc_sys.dbo.accinfo (DBNAME,ACCNAME) VALUES (" + key + "," + literal(account) + ")", &error))
        return error;
    if (!query.exec(select) || !query.next() || query.value(0).toString() != database || query.value(1).toString() != account)
        return QStringLiteral("航天 A6 账套登记回读失败。") + query.lastError().text();
    return {};
}

static QString registerLocalAccount(QSqlDatabase& db, const BakBackupEntry& entry, const QString& database)
{
    if (!entry.aisinoA6) return registerQiyou(db, database);
    const auto business = identifier(database);
    QSqlQuery query(db);
    if (!query.exec("SELECT COUNT(*) FROM " + business +
                    ".sys.tables WHERE schema_id=1 AND name IN ('CO_SysInit','GL_Account','GL_Voucher','GL_VoucherLine')")
        || !query.next() || query.value(0).toInt() != 4)
        return QStringLiteral("未确认航天 A6 总账初始化表、科目表和凭证表，未登记。") + query.lastError().text();
    query.finish();
    if (!query.exec("SELECT TOP 2 iInitYear,iInitMonth FROM " + business + ".dbo.CO_SysInit WHERE cSubSysCode='GL'")
        || !query.next() || !QDate::isValid(query.value(0).toInt(), query.value(1).toInt(), 1)
        || query.next() || query.lastError().isValid())
        return QStringLiteral("CO_SysInit 未提供唯一有效的总账启用年月，未登记。") + query.lastError().text();
    query.finish();
    return checkA6Control(db, database, entry.a6AccountName(), true);
}

static void registerSudaAccount(QSqlDatabase& db, T3RestoreItem& item, bool suda5000)
{
    QFile script(QStringLiteral(":/QtWidgetsApplication1/Suda3000Registration.sql"));
    QString edition = QStringLiteral("unknown"), control, account, company, problem;
    bool registered = false;
    if (!script.open(QIODevice::ReadOnly)) {
        problem = QStringLiteral("无法载入控制库登记脚本。");
    } else {
        const QString sql = "DECLARE @business sysname=" + literal(item.database) + ";\n"
            + QString("DECLARE @suda5000 bit=%1;\n").arg(suda5000 ? 1 : 0) + QString::fromUtf8(script.readAll());
        QSqlQuery query(db);
        query.setForwardOnly(true);
        if (query.exec(sql)) {
            // ODBC may expose intermediate results before the registration receipt.
            do {
                if (query.record().indexOf("registered") < 0 || !query.next()) continue;
                edition = query.value(0).toString();
                control = query.value(1).toString();
                account = query.value(2).toString();
                company = query.value(3).toString();
                registered = query.value(4).toBool();
                problem = query.value(5).toString();
                break;
            } while (query.nextResult());
        }
        if (!registered && problem.isEmpty()) problem = query.lastError().text().trimmed();
    }
    const QString label = edition == "5000" ? QStringLiteral("速达 5000（AL_SUBJECT / AA_CRED）")
        : edition == "standard" ? QStringLiteral("标准版（AL_SUBJECT / AA_CRED）")
        : edition == "pro" ? QStringLiteral("专业版 / 3000.NET（subject / credence / balance）")
        : edition == "ambiguous" ? QStringLiteral("两种结构同时匹配") : QStringLiteral("未识别");
    QString message = QStringLiteral("业务库 %1 已恢复；识别结果：%2。").arg(item.database, label);
    if (registered)
        message += QStringLiteral("已登记并回读控制库 %1.dbo.ACCSET，账套 %2（%3）。").arg(control, account, company);
    else
        message += QStringLiteral("登记未确认%1：%2").arg(control.isEmpty() ? QString() : QStringLiteral("（%1）").arg(control),
            problem.isEmpty() ? QStringLiteral("未收到控制表回读结果。") : problem);
    item.sudaRegistration = {{"edition",edition},{"controlDatabase",control},{"accountKey",account},
        {"company",company},{"registered",registered},{"message",message}};
    item.success = registered;
    if (!registered) item.error = message;
}

QString BakBackupRestorer::validateSelections(const BakBackupBatch& batch, const QVector<BakRestoreSelection>& selections)
{
    if (selections.isEmpty()) return QString::fromUtf8(u8"请至少选择一个可恢复的完整数据库备份。");
    QSet<QString> names, backups;
    for (const auto& selection : selections) {
        if (selection.entryIndex < 0 || selection.entryIndex >= batch.entries.size()) return QString::fromUtf8(u8"备份选择已失效，请重新读取。");
        const auto& entry = batch.entries.at(selection.entryIndex);
        const QString error = eligibility(entry); if (!error.isEmpty()) return error;
        if (!entry.analysis.success) return entry.analysis.error.isEmpty() ? QString::fromUtf8(u8"请先校验目标实例。") : entry.analysis.error;
        const auto& set = entry.analysis.sets.first();
        const QString versionError = SqlBackupCompatibility::error(entry.analysis.sets, entry.analysis.server);
        if (!versionError.isEmpty()) return versionError;
        const auto& name = selection.targetDatabase;
        if (name.trimmed().isEmpty() || name != name.trimmed() || name.size() > 128
            || name.contains(QChar(0)) || name.contains('\n') || name.contains('\r')) return QString::fromUtf8(u8"目标数据库名为空、过长或包含无效字符。");
        if (systemDatabase(name)) return QString::fromUtf8(u8"不能恢复到 SQL Server 系统数据库。");
        // The A6 exporter interpolates the picker key into its ACCNAME query.
        if (entry.aisinoA6 && (name.compare("acc_sys", Qt::CaseInsensitive) == 0
            || !QRegularExpression(QStringLiteral("^[\\p{L}_][\\p{L}\\p{N}_]*$")).match(name).hasMatch()))
            return QStringLiteral("航天 A6 业务库名须以字母、汉字或下划线开头，仅含字母、汉字、数字和下划线，不能使用 acc_sys。");
        if (!entry.qiyouFileName.isEmpty() && (name.compare("CF3E_Admin", Qt::CaseInsensitive) == 0 || name.contains("||")))
            return QStringLiteral("企友业务库名不能使用 CF3E_Admin 或包含 ||。");
        const QString backupKey = pathKey(entry.sourcePath) + '|' + QString::number(set.position);
        if (backups.contains(backupKey) || names.contains(name.toCaseFolded())) return QString::fromUtf8(u8"不能重复选择同一备份集或使用重复的目标数据库名。");
        backups.insert(backupKey); names.insert(name.toCaseFolded());
    }
    return {};
}

T3RestoreResult BakBackupRestorer::restore(const T3SqlConnection& options, const BakBackupBatch& batch,
    const QVector<BakRestoreSelection>& selections, const QString& dataDirectory, const QString& logDirectory,
    const Cancel& cancel, const Progress& progress, bool registerSuda3000, bool suda5000)
{
    // GUI and CLI can reach this worker together. Finish the earlier write before checking the next target name.
    static QMutex restoreMutex;
    QMutexLocker lock(&restoreMutex);
    T3RestoreResult result;
    const auto perform = [&]() {
        result.error = validateSelections(batch, selections); if (!result.error.isEmpty()) return;
        for (const auto& selection : selections) {
            if (batch.entries.at(selection.entryIndex).needsLocalPicker()
                && (!local(options.server) || !options.windowsAuthentication || unc(dataDirectory) || unc(logDirectory))) {
                result.error = QStringLiteral("此备份仅支持本机 Windows 身份验证和本地目录。");
                return;
            }
        }
        Session session; T3ServerInfo info;
        if (!session.open(options, &result.error) || !liveInfo(session.db, &info, &result.error)) return;
        const QString dataPath = dataDirectory.trimmed().isEmpty() ? info.dataDirectory : dataDirectory.trimmed();
        const QString logPath = logDirectory.trimmed().isEmpty() ? info.logDirectory : logDirectory.trimmed();
        if (dataPath.isEmpty() || logPath.isEmpty()) {
            QStringList missing;
            if (dataPath.isEmpty()) missing.append(QString::fromUtf8(u8"数据目录"));
            if (logPath.isEmpty()) missing.append(QString::fromUtf8(u8"日志目录"));
            result.error = QString::fromUtf8(u8"无法取得目标实例的默认%1，请手动填写后重试。").arg(missing.join(QString::fromUtf8(u8"和")));
            return;
        }
        QVector<QString> commands;
        // Complete preflight for the whole selection before creating the first database.
        for (const auto& selection : selections) {
            if (stopped(cancel)) { result.stopped = true; return; }
            const auto& entry = batch.entries.at(selection.entryIndex);
            if (entry.analysis.targetServer != options.server || entry.analysis.preparedPath.isEmpty()
                || !unchanged(entry)) { result.error = QString::fromUtf8(u8"目标或源备份已变化，请重新读取并校验。"); return; }
            if (entry.analysis.server.name.trimmed().isEmpty() || info.name.trimmed().isEmpty()
                || entry.analysis.server.name.compare(info.name, Qt::CaseInsensitive) != 0) {
                result.error = QString::fromUtf8(u8"目标实例身份与读取校验时不一致，请重新校验目标。"); return;
            }
            result.error = SqlBackupCompatibility::error(entry.analysis.sets, info); if (!result.error.isEmpty()) return;
            QString error;
            const auto current = readHeaders(session.db, entry.sourcePath, entry.analysis.preparedPath,
                options, info, entry.analysis.stagingFile, cancel, &error);
            if (!error.isEmpty()) { result.error = error; return; }
            const auto& saved = entry.analysis.sets.first(); const BakBackupEntry* actual = nullptr;
            for (const auto& candidate : current) if (candidate.analysis.sets.first().position == saved.position) actual = &candidate;
            if (!actual || !sameBackup(entry, *actual)) {
                result.error = QString::fromUtf8(u8"备份集身份或版本已变化，请重新读取。"); return;
            }
            QSqlQuery query(session.db); query.setForwardOnly(true);
            if (!query.exec("SELECT DB_ID(" + literal(selection.targetDatabase) + ')') || !query.next()) {
                result.error = query.lastError().text(); return;
            }
            const bool exists = !query.value(0).isNull();
            query.finish();
            if (exists) {
                if (entry.needsLocalPicker() && sameFullRestore(session.db, selection.targetDatabase, saved.backupSetId)) {
                    commands.append(QString()); // control registration only
                    continue;
                }
                result.error = QString::fromUtf8(u8"目标数据库已存在，拒绝覆盖：%1").arg(selection.targetDatabase);
                return;
            }
            if (entry.aisinoA6) {
                result.error = checkA6Control(session.db, selection.targetDatabase, entry.a6AccountName(), false);
                if (!result.error.isEmpty()) return;
            }
            if (!query.exec(QStringLiteral("RESTORE FILELISTONLY FROM DISK=%1 WITH FILE=%2").arg(disk(entry.analysis.preparedPath)).arg(saved.position))) {
                result.error = query.lastError().text(); return;
            }
            const auto columns = query.record(); QStringList moves; QSet<int> fileIds;
            const QString token = QUuid::createUuid().toString(QUuid::Id128);
            while (query.next()) {
                const QString type = query.value(columns.indexOf("Type")).toString();
                const QString logicalName = query.value(columns.indexOf("LogicalName")).toString();
                const int fileId = query.value(columns.indexOf("FileId")).toInt();
                if ((type != "D" && type != "L") || logicalName.isEmpty() || fileId <= 0 || fileIds.contains(fileId)) {
                    result.error = QString::fromUtf8(u8"备份包含不支持的数据库文件类型或无效文件编号。"); return;
                }
                fileIds.insert(fileId);
                const QString directory = QDir::fromNativeSeparators(type == "L" ? logPath : dataPath);
                const QString filename = QStringLiteral("BAK_%1_%2%3").arg(token).arg(fileId).arg(type == "L" ? ".ldf" : fileId == 1 ? ".mdf" : ".ndf");
                const QString path = QDir::toNativeSeparators(directory + (directory.endsWith('/') ? "" : "/") + filename);
                moves.append("MOVE " + literal(logicalName) + " TO " + literal(path));
            }
            if (query.lastError().isValid() || moves.isEmpty()) { result.error = query.lastError().isValid() ? query.lastError().text() : QString::fromUtf8(u8"备份中没有数据库文件。"); return; }
            query.finish();
            const QString tail = QStringLiteral(" FROM DISK=%1 WITH FILE=%2, %3").arg(disk(entry.analysis.preparedPath)).arg(saved.position).arg(moves.join(", "));
            report(progress, QString::fromUtf8(u8"校验备份及目标文件：%1").arg(selection.targetDatabase));
            if (!execute(session.db, "RESTORE VERIFYONLY" + tail + ';', &result.error)) return;
            commands.append(QStringLiteral("IF DB_ID(%1) IS NOT NULL BEGIN RAISERROR(N'Destination database already exists.',16,1); RETURN; END; RESTORE DATABASE %2%3, RECOVERY;")
                .arg(literal(selection.targetDatabase), identifier(selection.targetDatabase), tail));
        }
        for (int i = 0; i < selections.size(); ++i) {
            if (stopped(cancel)) { result.stopped = true; return; }
            T3RestoreItem item; item.database = selections.at(i).targetDatabase;
            const auto& entry = batch.entries.at(selections.at(i).entryIndex);
            // Earlier VERIFYONLY calls can take time. Recheck identity immediately before each write.
            bool identityMatches = false;
            if (unchanged(entry)) {
                const auto current = readHeaders(session.db, entry.sourcePath, entry.analysis.preparedPath,
                    options, info, entry.analysis.stagingFile, cancel, &item.error);
                for (const auto& actual : current) if (sameBackup(entry, actual)) identityMatches = true;
            }
            if (stopped(cancel)) { result.stopped = true; return; }
            if (!identityMatches) {
                if (item.error.isEmpty()) item.error = QString::fromUtf8(u8"备份在预检后已变化，停止后续恢复。");
                item.error = redact(item.error, options); result.items.append(item); result.error = item.error; return;
            }
            if (commands.at(i).isEmpty()) {
                report(progress, QStringLiteral("已确认 %1 来自同一备份，仅核对或补建控制库。").arg(item.database));
                if (!entry.needsLocalPicker() || !sameFullRestore(session.db, item.database, entry.analysis.sets.first().backupSetId))
                    item.error = QStringLiteral("目标业务库身份已变化，停止登记。");
                else item.error = registerLocalAccount(session.db, entry, item.database);
                item.success = item.error.isEmpty();
                result.items.append(item);
                if (!item.success) { result.error = item.error; return; }
                report(progress, QStringLiteral("控制库登记已核对：%1").arg(item.database));
                continue;
            }
            report(progress, QString::fromUtf8(u8"正在恢复 %1（%2/%3）...").arg(item.database).arg(i + 1).arg(selections.size()));
            const bool executed = execute(session.db, commands.at(i), &item.error);
            if (executed) {
                QSqlQuery state(session.db); state.setForwardOnly(true);
                item.databaseRestored = state.exec("SELECT state_desc FROM sys.databases WHERE name=" + literal(item.database))
                    && state.next() && state.value(0).toString() == "ONLINE";
                item.success = item.databaseRestored;
                if (!item.success) item.error = QString::fromUtf8(u8"恢复命令已执行，但未确认数据库 ONLINE；请检查服务器状态。");
            }
            if (!item.success) {
                QSqlQuery state(session.db); state.setForwardOnly(true);
                if (state.exec("SELECT state_desc FROM sys.databases WHERE name=" + literal(item.database)) && state.next())
                    item.error += QString::fromUtf8(u8"\n目标数据库当前状态：%1；已保留，请检查后处理。").arg(state.value(0).toString());
                else item.error += QString::fromUtf8(u8"\n恢复未完成；请检查目标实例是否留下数据库或文件。");
            }
            if (item.success && entry.needsLocalPicker()) {
                const auto problem = registerLocalAccount(session.db, entry, item.database);
                if (problem.isEmpty()) report(progress, entry.aisinoA6
                    ? QStringLiteral("已登记并回读 acc_sys：%1（%2）").arg(entry.a6AccountName(), item.database)
                    : QStringLiteral("已登记并回读 CF3E_Admin：%1").arg(item.database));
                else {
                    item.success = false;
                    item.error = QStringLiteral("业务库 %1 已恢复并保留，登记失败：%2").arg(item.database, problem);
                }
            } else if (item.success && registerSuda3000) {
                registerSudaAccount(session.db, item, suda5000);
                report(progress, item.sudaRegistration.value("message").toString());
            }
            item.error = redact(item.error, options); result.items.append(item);
            if (!item.success) { result.error = item.error; return; }
            report(progress, QString::fromUtf8(u8"恢复成功：%1").arg(item.database));
        }
    };
    perform(); result.error = redact(result.error, options); return result;
}
