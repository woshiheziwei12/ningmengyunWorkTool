#pragma once
#include "T3BackupRestorer.h"
#include <QByteArray>

struct JinsuiColumn {
    QString name;
    bool text = false;
    int integerDigits = 1;
    int scale = 0;
};
struct JinsuiTable {
    QVector<JinsuiColumn> columns;
    // Validated literals only; never execute SQL from a backup directly.
    QVector<QStringList> rows;
};
struct JinsuiBackupAnalysis {
    bool success = false;
    QString error, source, accountCode, accountName, version;
    int year = 0;
    QByteArray fingerprint;
    QMap<QString, JinsuiTable> tables;
    QMap<QString, QString> attachments;
    QStringList years;
    qint64 rowCount = 0;
};
class JinsuiBackupRestorer {
public:
    using Cancel = T3BackupRestorer::Cancel;
    using Progress = T3BackupRestorer::Progress;
    static JinsuiBackupAnalysis analyze(const QString& path, const Cancel& cancel = {});
    static JinsuiBackupAnalysis decode(const QByteArray& bytes, const Cancel& cancel = {});
    static QString recommendedDatabase(const JinsuiBackupAnalysis& analysis);
    static T3RestoreResult restore(const T3SqlConnection& connection, const JinsuiBackupAnalysis& analysis,
        const QString& database, const Cancel& cancel = {}, const Progress& progress = {});
};
