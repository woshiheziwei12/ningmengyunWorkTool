#pragma once
#include "T3BackupRestorer.h"
#include <QDir>

namespace SqlServer211 {
// Queried read-only on 2026-09-30: SQL Server 2008 R2 Express Edition.
// This is an intentional fixed deployment configuration, not a discovered local instance.
inline QString endpoint() { return QStringLiteral("192.168.1.211"); }
inline QString sharedRoot() { return QStringLiteral("//192.168.1.211/hzw"); }
inline QString localStagingRoot() { return QStringLiteral("D:/Backup"); }
inline QString stagingDirectory(const QString& server, const QString& preference)
{
    const QString path = preference.trimmed();
    if (server == endpoint() && !QDir::fromNativeSeparators(path).startsWith("//"))
        return sharedRoot();
    if (path.isEmpty() && (server == "." || server.startsWith(".\\"))) return localStagingRoot();
    return path;
}
inline T3ServerInfo version()
{
    T3ServerInfo info;
    info.name = endpoint();
    info.version = QStringLiteral("10.50.4000.0");
    info.databaseVersion = 661;
    return info;
}
}
