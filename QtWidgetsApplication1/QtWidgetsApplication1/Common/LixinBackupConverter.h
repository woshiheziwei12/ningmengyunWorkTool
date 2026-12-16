#pragma once

#include <QStringList>
#include <functional>

namespace LixinBackup {
struct Result {
    QString error;
    QString accountId, accountName;
    QString mainFile, accountFile;
    QStringList emptyTables;
    int tables = 0, balances = 0, vouchers = 0, entries = 0;
};

using Progress = std::function<void(int, int, const QString&)>;
Result convert(const QString& source, const QString& outputParent, const Progress& progress = {});
}
