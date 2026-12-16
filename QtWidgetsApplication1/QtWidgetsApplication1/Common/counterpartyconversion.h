#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QString>

namespace CounterpartyConversion
{
struct Result
{
    bool ok = false;
    bool changed = false;
    QString error;
    QString outputPath;
    int sourceItems = 0;
    int createdItems = 0;
    int mergedItems = 0;
    int customerAccounts = 0;
    int supplierAccounts = 0;
    int changedReferenceRows = 0;
    QJsonObject changedReferenceLists;
    QJsonObject toJson() const;
};

// Publishes output only on success. Unmodified JSON values retain their exact bytes.
Result convertJson(const QByteArray &input, QByteArray *output);
// Writes a new file, preserving the input and every other ZIP entry. No login/network required.
Result convertFile(const QString &inputPath, const QString &outputDirectory);
}
