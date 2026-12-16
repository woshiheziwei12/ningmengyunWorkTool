#include "JinsuiBackupRestorer.h"
#include "LocalSqlInstances.h"
#include "../ThirdParty/zlib/zlib.h"
#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QTextCodec>
#include <QUuid>
#include <QVariant>
#include <QtEndian>
#include <stdexcept>

namespace {
constexpr int MaxPacked = 128 * 1024 * 1024;
constexpr int MaxExpanded = 256 * 1024 * 1024;
void require(bool ok, const QString& message) { if (!ok) throw std::runtime_error(message.toUtf8().constData()); }
void checkCancel(const JinsuiBackupRestorer::Cancel& cancel) {
    require(!cancel || !cancel(), QStringLiteral("已取消操作。"));
}
QString id(const QString& value) { return T3BackupRestorer::quoteIdentifier(value); }
QString literal(const QString& value) { return T3BackupRestorer::quoteLiteral(value); }
bool identifier(const QString& value) {
    static const QRegularExpression valid(QStringLiteral("^[\\p{L}_][\\p{L}\\p{N}_]{0,127}$"));
    return valid.match(value).hasMatch();
}
QString decodeText(const QByteArray& bytes) {
    QTextCodec::ConverterState state;
    const QString text = QTextCodec::codecForName("GB18030")->toUnicode(bytes.constData(), bytes.size(), &state);
    require(!state.invalidChars && !text.contains(QChar(0)), QStringLiteral("备份文本编码无效。"));
    return text;
}
QString decimalLiteral(const QString& value) {
    static const QRegularExpression numeric("^([+-]?)([0-9]+)(?:\\.([0-9]+))?(?:[eE]([+-]?[0-9]+))?$");
    const auto match = numeric.match(value);
    require(match.hasMatch(), QStringLiteral("存在不支持的数值或表达式。"));
    if (match.captured(4).isEmpty()) return value;
    bool ok = false;
    const int exponent = match.captured(4).toInt(&ok);
    require(ok && exponent >= -1000 && exponent <= 1000, QStringLiteral("数值指数超出支持范围。"));
    const QString digits = match.captured(2) + match.captured(3);
    const int point = match.captured(2).size() + exponent;
    QString expanded;
    if (point <= 0) expanded = "0." + QString(-point, '0') + digits;
    else if (point >= digits.size()) expanded = digits + QString(point - digits.size(), '0');
    else expanded = digits.left(point) + '.' + digits.mid(point);
    return match.captured(1) + expanded;
}
class Reader {
public:
    const QByteArray& bytes;
    int offset = 0;
    QByteArray take(quint32 size) {
        require(size <= quint32(bytes.size() - offset), QStringLiteral("备份包已截断或长度无效。"));
        const auto result = bytes.mid(offset, int(size)); offset += int(size); return result;
    }
    quint32 number() { const auto data = take(4); return qFromLittleEndian<quint32>(reinterpret_cast<const uchar*>(data.constData())); }
};

// The dump grammar is INSERT INTO <table>(<columns>) VALUES (<literals>).
// Quotes, embedded newlines and escaped apostrophes are parsed, never split by line.
void parseTable(const QString& tableName, const QString& text, JinsuiBackupAnalysis& result,
                const JinsuiBackupRestorer::Cancel& cancel) {
    static const QRegularExpression prefix("\\G\\s*insert\\s+into\\s+([A-Za-z_][A-Za-z0-9_]*)\\s*\\(([^)]+)\\)\\s*values\\s*\\(", QRegularExpression::CaseInsensitiveOption);
    int pos = 0;
    JinsuiTable table;
    while (pos < text.size()) {
        checkCancel(cancel);
        while (pos < text.size() && text.at(pos).isSpace()) ++pos;
        if (pos == text.size()) break;
        const auto match = prefix.match(text, pos);
        require(match.hasMatch() && match.capturedStart() == pos && match.captured(1).compare(tableName, Qt::CaseInsensitive) == 0,
            QStringLiteral("%1 含不支持的语句或表名不匹配（位置 %2）。").arg(tableName).arg(pos));
        const auto names = match.captured(2).split(',');
        require(!names.isEmpty() && names.size() <= 512, QStringLiteral("字段数量无效。"));
        QSet<QString> seen;
        for (int c = 0; c < names.size(); ++c) {
            const QString name = names.at(c).trimmed();
            require(identifier(name) && !seen.contains(name.toCaseFolded()), QStringLiteral("字段名称无效或重复。"));
            seen.insert(name.toCaseFolded());
            if (table.rows.isEmpty()) table.columns.append({name});
            else require(c < table.columns.size() && table.columns.at(c).name.compare(name, Qt::CaseInsensitive) == 0,
                         QStringLiteral("同一张表的字段列表不一致。"));
        }
        require(names.size() == table.columns.size(), QStringLiteral("字段列表长度不一致。"));
        pos = match.capturedEnd();
        QStringList row;
        for (int c = 0; c < names.size(); ++c) {
            while (pos < text.size() && text.at(pos).isSpace()) ++pos;
            require(pos < text.size(), QStringLiteral("数据行已截断。"));
            QString value;
            auto& column = table.columns[c];
            if (text.at(pos) == '\'') {
                ++pos;
                bool closed = false;
                while (pos < text.size()) {
                    const QChar ch = text.at(pos++);
                    if (ch != '\'') { value += ch; continue; }
                    if (pos < text.size() && text.at(pos) == '\'') { value += '\''; ++pos; }
                    else { closed = true; break; }
                }
                require(closed, QStringLiteral("字符串未结束。"));
                if (column.name.compare("ZHTH", Qt::CaseInsensitive) == 0 && value == "ZHTH") value = result.accountCode;
                if (column.name.compare("ND", Qt::CaseInsensitive) == 0
                    && QRegularExpression("^[12][0-9]{3}$").match(value).hasMatch() && !result.years.contains(value)) result.years.append(value);
                column.text = true;
                row.append(literal(value));
            } else {
                const int start = pos;
                while (pos < text.size() && text.at(pos) != ',' && text.at(pos) != ')') ++pos;
                value = text.mid(start, pos - start).trimmed();
                if (value.compare("NULL", Qt::CaseInsensitive) == 0) row.append("NULL");
                else {
                    value = decimalLiteral(value);
                    const QString unsignedValue = (value.startsWith('-') || value.startsWith('+')) ? value.mid(1) : value;
                    const auto parts = unsignedValue.split('.');
                    QString integer = parts.first();
                    while (integer.size() > 1 && integer.startsWith('0')) integer.remove(0, 1);
                    column.integerDigits = qMax(column.integerDigits, integer.size());
                    column.scale = qMax(column.scale, parts.size() == 2 ? parts.last().size() : 0);
                    // Retain oversized decimals as text rather than rounding.
                    if (column.integerDigits + column.scale > 38) column.text = true;
                    row.append(value);
                }
            }
            while (pos < text.size() && text.at(pos).isSpace()) ++pos;
            const QChar expected = c + 1 == names.size() ? ')' : ',';
            require(pos < text.size() && text.at(pos++) == expected, QStringLiteral("字段值数量或分隔符无效。"));
        }
        if (pos < text.size() && text.at(pos) == ';') ++pos;
        table.rows.append(row);
        require(++result.rowCount <= 1000000, QStringLiteral("备份记录超过 100 万条限制。"));
    }
    require(!table.rows.isEmpty(), QStringLiteral("%1 没有可恢复的数据和字段定义。").arg(tableName));
    result.tables.insert(tableName, table);
}
struct Session {
    QString name = QUuid::createUuid().toString();
    QSqlDatabase db = QSqlDatabase::addDatabase("QODBC", name);
    ~Session() { db.close(); db = {}; QSqlDatabase::removeDatabase(name); }
};
void execute(QSqlDatabase& db, const QString& sql) {
    QSqlQuery query(db);
    const bool ok = query.exec(sql);
    require(ok, QStringLiteral("数据库操作失败：%1").arg(query.lastError().text()));
}
}

JinsuiBackupAnalysis JinsuiBackupRestorer::decode(const QByteArray& bytes, const Cancel& cancel) {
    JinsuiBackupAnalysis result;
    try {
        require(!bytes.isEmpty() && bytes.size() <= MaxPacked, QStringLiteral("备份为空或超过 128 MiB。"));
        Reader reader{bytes};
        const auto headerSize = reader.number();
        require(headerSize > 0 && headerSize <= 4096, QStringLiteral("不是支持的航天金穗财税通备份。"));
        const auto header = decodeText(reader.take(headerSize)).split(';');
        require(header.size() == 5 && header.at(4) == "zt" && QRegularExpression("^[A-Za-z0-9_-]{1,32}$").match(header.at(0)).hasMatch()
            && QRegularExpression("^[12][0-9]{3}$").match(header.at(2)).hasMatch(), QStringLiteral("账套备份头无效。"));
        result.accountCode = header.at(0); result.accountName = header.at(1).trimmed();
        result.year = header.at(2).toInt(); result.version = header.at(3);
        require(!result.accountName.isEmpty(), QStringLiteral("备份缺少账套名称。"));
        const auto expandedSize = reader.number(), count = reader.number();
        require(expandedSize > 0 && expandedSize <= MaxExpanded && count > 0 && count <= 2048, QStringLiteral("备份大小或文件数量超限。"));
        quint64 expanded = 0;
        QSet<QString> files;
        for (quint32 f = 0; f < count; ++f) {
            checkCancel(cancel);
            const auto nameSize = reader.number();
            require(nameSize > 0 && nameSize <= 4096, QStringLiteral("备份成员名称长度无效。"));
            // Embedded original paths are metadata only; no paths are extracted to disk.
            const QString name = decodeText(reader.take(nameSize)).replace('\\', '/').section('/', -1).toLower();
            require(!files.contains(name), QStringLiteral("备份成员重名。")); files.insert(name);
            reader.take(4); // DOS timestamp
            require(reader.take(4) == QByteArray("EC2\0", 4), QStringLiteral("不支持的备份压缩格式。"));
            QByteArray decoded;
            while (const quint32 packedSize = reader.number()) {
                checkCancel(cancel);
                require(packedSize <= 65536, QStringLiteral("压缩块长度超限。"));
                const auto packed = reader.take(packedSize);
                QByteArray output(16384, 0);
                z_stream stream{};
                require(inflateInit(&stream) == Z_OK, QStringLiteral("解压初始化失败。"));
                stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(packed.constData()));
                stream.avail_in = uInt(packed.size());
                stream.next_out = reinterpret_cast<Bytef*>(output.data()); stream.avail_out = uInt(output.size());
                const int status = inflate(&stream, Z_FINISH);
                const bool valid = status == Z_STREAM_END && stream.avail_in == 0;
                const int size = int(stream.total_out); inflateEnd(&stream);
                require(valid && size > 0, QStringLiteral("压缩块损坏、校验失败或解压长度超限。"));
                expanded += size;
                require(expanded <= expandedSize, QStringLiteral("实际解压长度超过备份头声明。"));
                decoded.append(output.constData(), size);
            }
            require(name.endsWith(".sql") || name == "gz_gzk.txt", QStringLiteral("备份含不支持的成员：%1").arg(name));
            if (name.endsWith(".sql")) {
                const QString table = name.chopped(4).toUpper();
                require(QRegularExpression("^(ZW|ST|GD|GZ)_[A-Z0-9_]+$").match(table).hasMatch(), QStringLiteral("不支持的数据表名称。"));
                parseTable(table, decodeText(decoded), result, cancel);
            } else result.attachments.insert(name, decodeText(decoded));
        }
        require(expanded == expandedSize && reader.number() == 0 && reader.offset == bytes.size(), QStringLiteral("备份大小、文件数量或结束标记不匹配。"));
        require(result.tables.contains("ZW_ZHT") && result.tables.contains("ZW_KMZD"), QStringLiteral("缺少账套或科目数据。"));
        result.years.sort();
        result.fingerprint = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
        result.success = true;
    } catch (const std::exception& e) { result.error = QString::fromUtf8(e.what()); result.tables.clear(); result.attachments.clear(); }
    return result;
}
JinsuiBackupAnalysis JinsuiBackupRestorer::analyze(const QString& path, const Cancel& cancel) {
    QFile file(path);
    JinsuiBackupAnalysis result;
    if (!file.open(QIODevice::ReadOnly) || file.size() > MaxPacked) {
        result.error = QStringLiteral("无法读取备份或文件超过 128 MiB。"); return result;
    }
    result = decode(file.readAll(), cancel); result.source = QFileInfo(path).absoluteFilePath(); return result;
}
QString JinsuiBackupRestorer::recommendedDatabase(const JinsuiBackupAnalysis& analysis) {
    return QStringLiteral("Jinsui_%1_%2").arg(analysis.accountCode).arg(analysis.year);
}
T3RestoreResult JinsuiBackupRestorer::restore(const T3SqlConnection& connection, const JinsuiBackupAnalysis& analysis,
    const QString& database, const Cancel& cancel, const Progress& progress) {
    T3RestoreResult result;
    T3RestoreItem item; item.database = database;
    Session session;
    bool transaction = false;
    try {
        require(analysis.success && !analysis.source.isEmpty(), QStringLiteral("请先读取备份。"));
        require(LocalSqlInstances::isLocalEndpoint(connection.server), QStringLiteral("此格式仅支持恢复到本地实例。"));
        require(identifier(database) && !QStringList{"master","model","msdb","tempdb"}.contains(database.toLower()), QStringLiteral("目标库名无效。"));
        const auto current = analyze(analysis.source, cancel);
        require(current.success && current.fingerprint == analysis.fingerprint, QStringLiteral("备份已改变或无法重新读取，请重新分析。"));
        checkCancel(cancel);
        session.db.setConnectOptions("SQL_ATTR_LOGIN_TIMEOUT=10;SQL_ATTR_CONNECTION_TIMEOUT=30");
        session.db.setDatabaseName(T3BackupRestorer::connectionString(connection));
        const bool opened = session.db.open();
        require(opened, session.db.lastError().text());
        // CREATE DATABASE is intentionally unconditional: SQL rejects existing names atomically.
        execute(session.db, "CREATE DATABASE " + id(database));
        item.databaseRestored = true;
        execute(session.db, "USE " + id(database));
        const bool started = session.db.transaction();
        require(started, session.db.lastError().text()); transaction = true;
        for (auto it = current.tables.cbegin(); it != current.tables.cend(); ++it) {
            checkCancel(cancel);
            const auto& table = it.value();
            QStringList columns, definitions;
            for (const auto& column : table.columns) {
                columns.append(id(column.name));
                definitions.append(id(column.name) + (column.text ? " nvarchar(max) NULL" : QString(" decimal(38,%1) NULL").arg(column.scale)));
            }
            execute(session.db, "CREATE TABLE dbo." + id(it.key()) + '(' + definitions.join(',') + ')');
            const QString insert = "INSERT INTO dbo." + id(it.key()) + '(' + columns.join(',') + ") VALUES ";
            QStringList batch;
            for (const auto& original : table.rows) {
                checkCancel(cancel);
                QStringList row = original;
                for (int c = 0; c < row.size(); ++c) {
                    if (row.at(c) == "NULL") continue;
                    const auto& column = table.columns.at(c);
                    if (column.text) {
                        if (!row.at(c).startsWith("N'")) row[c] = literal(row.at(c));
                    } else {
                        // Give every VALUES row the same exact type. SQL's implicit
                        // integer/decimal union can otherwise reduce decimal scale.
                        row[c] = "CAST(" + literal(row.at(c)) + QString(" AS decimal(38,%1))").arg(column.scale);
                    }
                }
                batch.append('(' + row.join(',') + ')');
                if (batch.size() == 100) { execute(session.db, insert + batch.join(',')); batch.clear(); }
            }
            if (!batch.isEmpty()) execute(session.db, insert + batch.join(','));
            QSqlQuery check(session.db);
            require(check.exec("SELECT COUNT_BIG(*) FROM dbo." + id(it.key())) && check.next()
                && check.value(0).toLongLong() == table.rows.size(), QStringLiteral("%1 恢复行数校验失败。").arg(it.key()));
            if (progress) progress(QStringLiteral("%1：已恢复并校验 %2 行").arg(it.key()).arg(table.rows.size()));
        }
        execute(session.db, "CREATE TABLE dbo._LemonRecoveryMetadata ([name] nvarchar(128), [value] nvarchar(max))");
        auto metadata = current.attachments;
        metadata.insert("sourceSha256", QString::fromLatin1(current.fingerprint.toHex()));
        metadata.insert("accountName", current.accountName); metadata.insert("sourceVersion", current.version);
        metadata.insert("recoveryMode", QStringLiteral("数据重建；字段类型根据备份字面值推断，未恢复原软件索引、约束、存储过程或空表。ZHTH 占位符替换为备份账套号。"));
        for (auto it = metadata.cbegin(); it != metadata.cend(); ++it)
            execute(session.db, "INSERT INTO dbo._LemonRecoveryMetadata VALUES(" + literal(it.key()) + ',' + literal(it.value()) + ')');
        checkCancel(cancel);
        const bool committed = session.db.commit();
        require(committed, session.db.lastError().text()); transaction = false;
        item.success = true;
    } catch (const std::exception& e) {
        if (transaction) session.db.rollback();
        item.error = QString::fromUtf8(e.what());
        if (item.databaseRestored) item.error += QStringLiteral(" 新建数据库予以保留，请检查状态；未自动删除。 ");
        result.error = item.error; result.stopped = cancel && cancel();
    }
    result.items.append(item); return result;
}
