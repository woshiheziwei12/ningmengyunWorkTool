#pragma once

#include <QString>
#include <functional>
#include <atomic>

namespace RunHengBackup
{
struct Result {
    QString error, accountId, accountName, startDate, directory, database;
    int subjects = 0, balances = 0, vouchers = 0, entries = 0;
    int statusTwo = 0, statusZero = 0;
};

using Progress = std::function<void(int, int, const QString&)>;
Result convert(const QString& source, const QString& outputParent, const Progress& progress = {},
    const std::atomic_bool* cancel = nullptr);
}
