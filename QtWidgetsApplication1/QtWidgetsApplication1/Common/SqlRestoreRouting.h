#pragma once
#include "SqlServerCredentials.h"
#include "LocalSqlInstances.h"
#include "RemoteFileTransfer.h"
#include "SqlBackupCompatibility.h"
#include "SqlServer211.h"
#include <QFileInfo>

namespace SqlRestoreRouting {
inline RemoteTransferredFile copyPreparedFile(const T3SqlConnection& options, const QString& source,
    const QString& directory, bool useRemoteAgent, const T3BackupRestorer::Cancel& cancel, const T3BackupRestorer::Progress& progress)
{
    RemoteTransferredFile transfer;
    if (!T3BackupRestorer::connectConfiguredShare(options, directory, &transfer.error)) return transfer;
    if (LocalSqlInstances::isLocalEndpoint(options.server) && !QDir().mkpath(directory)) {
        transfer.error = QString::fromUtf8(u8"无法创建备份暂存目录：%1").arg(directory);
        return transfer;
    }
    if (progress) progress(QString::fromUtf8(u8"正在为目标实例准备备份，暂存目录为 %1 ...").arg(QDir::toNativeSeparators(directory)));
    if (useRemoteAgent && options.server == SqlServer211::endpoint() && RemoteFileTransfer::hasLiveAgent(directory, cancel, progress))
        return RemoteFileTransfer::upload(source, directory, RemoteFileTransfer::InputEncoding::RawFile, cancel, progress);
    return RemoteFileTransfer::stageCopy(source, directory, cancel, progress);
}

// Reuse the unpacked bytes and backup metadata. Publish a new lease only after SQL can see the copy.
inline T3BackupAnalysis validateTarget(const T3BackupAnalysis& original, const T3SqlConnection& options,
    const QString& stagingDirectory, bool useRemoteAgent, const T3BackupRestorer::Cancel& cancel = {}, const T3BackupRestorer::Progress& progress = {},
    const std::function<bool(const T3SqlConnection&, T3ServerInfo*, QString*)>& probe = T3BackupRestorer::testConnection,
    const std::function<bool(const T3SqlConnection&, const QString&, QString*)>& fileExists = T3BackupRestorer::preparedFileExists,
    const std::function<decltype(copyPreparedFile)>& copy = copyPreparedFile)
{
    T3BackupAnalysis result = original;
    result.success = false; result.targetServer.clear(); result.server = T3ServerInfo(); result.error.clear();
    result.compatibilityMessage = SqlBackupCompatibility::summary(result.sets);
    const auto fail = [&](const QString& error) { result.error = error; result.compatibilityMessage += "\n" + error; return result; };
    if (cancel && cancel()) return fail(QString::fromUtf8(u8"已取消目标校验，备份清单已保留。"));
    if (options.server.isEmpty()) return fail(QString::fromUtf8(u8"请选择恢复实例，已读取的备份信息保留。"));
    if (result.preparedPath.isEmpty() || result.sets.isEmpty()) return fail(QString::fromUtf8(u8"请先读取备份包。"));
    if (!probe(options, &result.server, &result.error)) return fail(result.error);
    if (LocalSqlInstances::isLocalEndpoint(options.server)) LocalSqlInstances::cacheVersion(options.server, result.server.version, result.server.databaseVersion);
    const QString versionError = SqlBackupCompatibility::error(result.sets, result.server);
    if (!versionError.isEmpty()) return fail(versionError);
    const QString origin = result.preparedServer.isEmpty() ? original.targetServer : result.preparedServer;
    const bool sameHost = (LocalSqlInstances::isLocalEndpoint(origin) && LocalSqlInstances::isLocalEndpoint(options.server))
        || origin.compare(options.server, Qt::CaseInsensitive) == 0;
    if (cancel && cancel()) return fail(QString::fromUtf8(u8"已取消目标校验，备份清单已保留。"));
    const QString clientPath = result.preparedClientPath.isEmpty() ? result.preparedPath : result.preparedClientPath;
    const bool shared = QDir::fromNativeSeparators(clientPath).startsWith("//");
    QString path = sameHost ? result.preparedPath : shared ? clientPath : QString();
    RemoteTransferredFile transfer;
    QString accessError;
    if (path.isEmpty() || !fileExists(options, path, &accessError)) {
        if (sameHost) return fail(accessError);
        if (!shared && !LocalSqlInstances::isLocalEndpoint(origin))
            return fail(QString::fromUtf8(u8"无法从本机访问已暂存的远端文件，请在目标实例重新读取备份。"));
        QString directory = SqlServer211::stagingDirectory(options.server, stagingDirectory);
        if (directory.isEmpty()) directory = result.server.backupDirectory;
        if (shared && QDir(directory) == QFileInfo(clientPath).dir()) return fail(accessError);
        if (cancel && cancel()) return fail(QString::fromUtf8(u8"已取消目标校验，备份清单已保留。"));
        transfer = copy(options, clientPath, directory, useRemoteAgent, cancel, progress);
        if (!transfer.error.isEmpty()) return fail(transfer.error);
        path = transfer.serverPath;
        if (!fileExists(options, path, &accessError)) return fail(accessError);
    }
    if (cancel && cancel()) return fail(QString::fromUtf8(u8"已取消目标校验，备份清单已保留。"));
    if (transfer.job) {
        result.stagingFile = transfer.job;
        result.preparedClientPath = transfer.sharedPath;
        result.preparedServer = options.server;
    }
    result.preparedPath = path;
    result.success = true; result.targetServer = options.server;
    result.compatibilityMessage += QString::fromUtf8(u8"\n已选择兼容实例：%1（%2）。已复用备份信息，无需重新读取备份包。").arg(options.server, result.server.version);
    return result;
}
inline QMap<QString, T3ServerInfo> cachedVersions(const QVector<T3SqlConnection>& candidates)
{
    QMap<QString, T3ServerInfo> versions;
    for (const auto& candidate : candidates) {
        T3ServerInfo info;
        info.name = candidate.server;
        if (candidate.server == SqlServer211::endpoint()) info = SqlServer211::version();
        else {
            info.version = LocalSqlInstances::cachedVersion(candidate.server);
            info.databaseVersion = LocalSqlInstances::cachedDatabaseVersion(candidate.server);
        }
        versions.insert(candidate.server, info);
    }
    return versions;
}
inline QVector<T3SqlConnection> candidates(const T3SqlConnection& current, const QStringList& availableEndpoints)
{
    QStringList endpoints;
    if (LocalSqlInstances::isLocalEndpoint(current.server) || current.server == QStringLiteral("192.168.1.211"))
        endpoints.append(current.server);
    for (const auto& server : availableEndpoints)
        if (LocalSqlInstances::isLocalEndpoint(server) && !endpoints.contains(server, Qt::CaseInsensitive)) endpoints.append(server);
    if (availableEndpoints.contains(SqlServer211::endpoint()) && !endpoints.contains(SqlServer211::endpoint())) endpoints.append(SqlServer211::endpoint());
    QVector<T3SqlConnection> result;
    for (const auto& server : endpoints) {
        auto options = current;
        options.server = server;
        options.windowsAuthentication = LocalSqlInstances::isLocalEndpoint(server);
        if (options.windowsAuthentication) { options.user.clear(); options.password.clear(); }
        else SqlServerCredentials::apply211(options);
        result.append(options);
    }
    return result;
}

// Logical imports build tables with multi-row INSERTs. They have no native
// backup header and only need a reachable SQL Server 2008 or later.
struct LogicalMatch {
    QString endpoint;
    QString version;
    QString error;
};
inline LogicalMatch matchLogical(const QVector<T3SqlConnection>& candidates,
    const T3BackupRestorer::Cancel& cancel = {},
    const std::function<bool(const T3SqlConnection&, T3ServerInfo*, QString*)>& probe = T3BackupRestorer::testConnection)
{
    QStringList failures;
    for (const auto& candidate : candidates) {
        if (cancel && cancel()) break;
        T3ServerInfo info;
        QString reason;
        if (probe(candidate, &info, &reason)) {
            if (cancel && cancel()) break;
            if (SqlBackupCompatibility::engineVersion(info.version) >= 1000)
                return {candidate.server, info.version, {}};
            reason = QStringLiteral("版本 %1 不满足要求").arg(info.version);
        }
        failures.append(candidate.server + QStringLiteral("：") + reason);
    }
    return {{}, {}, cancel && cancel() ? QStringLiteral("已取消实例匹配。")
        : QStringLiteral("未找到可连接的 SQL Server 2008 或更高版本实例。") + failures.join('\n')};
}

// Only probes and reads headers/packages. There is deliberately no restore,
// backup or upgrade callback. The user starts the eventual restore separately.
template<class Analysis>
Analysis read(const QVector<T3SqlConnection>& candidates, const QString& source,
    const QMap<QString, QString>& staging, bool preferRemoteAgent,
    const std::function<Analysis(const T3SqlConnection&, const QString&, const QString&,
        const T3BackupRestorer::Cancel&, const T3BackupRestorer::Progress&, bool)>& analyze,
    const T3BackupRestorer::Cancel& cancel, const T3BackupRestorer::Progress& progress,
    const std::function<bool(const T3SqlConnection&, T3ServerInfo*, QString*)>& probe = T3BackupRestorer::testConnection,
    const QMap<QString, T3ServerInfo>& cachedVersions = {})
{
    Analysis result;
    QVector<T3BackupSet> knownSets;
    QStringList failures;
    const auto stopped = [&]() { return cancel && cancel(); };
    const auto report = [&](const QString& text) { if (progress) progress(text); };
    for (const auto& options : candidates) {
        if (stopped()) break;
        T3ServerInfo info; QString error;
        const auto cached = cachedVersions.value(options.server);
        if (!SqlBackupCompatibility::versionMaySupport(knownSets, cached.version)) {
            failures.append(QString::fromUtf8(u8"%1：扫描记录的版本 %2 不兼容，已跳过。").arg(options.server, cached.version));
            continue;
        }
        if (!cached.version.isEmpty() && cached.databaseVersion > 0
            && (LocalSqlInstances::isLocalEndpoint(options.server) || options.server == SqlServer211::endpoint())) info = cached;
        else {
            report(QString::fromUtf8(u8"检查实例 %1 的 SQL Server 版本...").arg(options.server));
            if (!probe(options, &info, &error)) {
                failures.append(options.server + QStringLiteral(": ") + error); continue;
            }
            if (LocalSqlInstances::isLocalEndpoint(options.server))
                LocalSqlInstances::cacheVersion(options.server, info.version, info.databaseVersion);
        }
        if (stopped()) break;
        if (!knownSets.isEmpty()) {
            error = SqlBackupCompatibility::error(knownSets, info);
            if (!error.isEmpty()) { failures.append(options.server + QStringLiteral(": ") + error); continue; }
        }
        result = analyze(options, source, staging.value(options.server), cancel, progress,
            preferRemoteAgent && options.server == SqlServer211::endpoint());
        if (stopped()) break;
        if (!result.server.version.isEmpty() && result.server.databaseVersion > 0) info = result.server;
        if (!result.sets.isEmpty()) knownSets = result.sets;
        result.compatibilityMessage = SqlBackupCompatibility::summary(knownSets);
        report(result.compatibilityMessage);
        const QString versionError = SqlBackupCompatibility::error(knownSets, info);
        if (result.success && versionError.isEmpty()) {
            result.targetServer = options.server;
            result.preparedServer = options.server;
            result.compatibilityMessage += QString::fromUtf8(u8"\n已选择兼容实例：%1（%2 / %3）。请核对后点击恢复。").arg(
                options.server, SqlBackupCompatibility::versionName(SqlBackupCompatibility::engineVersion(info.version)), info.version);
            report(result.compatibilityMessage);
            return result;
        }
        // A successfully read, compatible header with another error means a
        // package/permission error, not an invitation to try a different target.
        if (!knownSets.isEmpty() && versionError.isEmpty()) {
            result.success = false;
            return result;
        }
        failures.append(options.server + QStringLiteral(": ") + (versionError.isEmpty() ? result.error
            : result.error.isEmpty() ? versionError : result.error));
        result.stagingFile.reset(); result.preparedPath.clear();
    }
    result.success = false;
    result.targetServer.clear(); result.stagingFile.reset(); result.preparedPath.clear();
    result.compatibilityMessage = SqlBackupCompatibility::summary(knownSets);
    result.error = stopped() ? QString::fromUtf8(u8"已取消读取和实例匹配。")
        : QString::fromUtf8(u8"没有找到可读取并直接恢复此备份的兼容实例。%1\n%2")
            .arg(result.compatibilityMessage, failures.join('\n'));
    return result;
}
}
