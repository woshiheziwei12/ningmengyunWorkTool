#define NOMINMAX
#include "RunHengBackupConverter.h"
#include "../ThirdParty/zlib/zlib.h"
#include <QCoreApplication>
#include <QVector>
#include <QCryptographicHash>
#include <QDate>
#include <QDir>
#include <QFile>
#include <QHash>
#include <QLibrary>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QTemporaryDir>
#include <QTextCodec>
#include <QProcessEnvironment>
#include <QUuid>
#include <QtEndian>
#include <cmath>
#include <windows.h>
#include <sql.h>
#include <sqlext.h>

namespace RunHengBackup
{
namespace
{
void checkCanceled(const std::atomic_bool* cancel)
{
    if (cancel && cancel->load())
        throw QStringLiteral("已取消，未发布数据库。");
}

void require(bool ok, const QString& message)
{
    if (!ok)
        throw message;
}

// Only these tables are read by the RunHeng account collector. Even a table
// with zero rows must be present in the backup, otherwise fail the conversion.
const QStringList names = { "xt", "kmbm", "nc", "dwnc", "xmk", "dwk", "bmk", "grk", "pzlx", "pzdj", "pz" };
const QStringList requiredColumns = { "mc nr", "kmbm km_mc yefx dws xms bms grs sls dw fbs bz",
    "kmbm nf bz nc_jf nc_df jq_jf jq_df jq_jf_b jq_df_b", "kmbm nf bz nc_jf nc_df jq_jf jq_df jq_jf_b jq_df_b dwbm",
    "xmbm xm_mc", "dwbm dw_mc", "bmbm bm_mc", "grbm gr_mc", "pzlx pzlx_jc",
    "nf yf pzlx pzbh pzdj_fds pzdj_zdr pzdj_rq pzdj_bz",
    "nf yf pzlx pzbh kmbm dwbm xmbm bmbm grbm pz_zy pz_jf pz_df pz_sl pz_hl dw pz_dj pz_wb bz pzdj_bz" };

QByteArray digest(QFile& file)
{
    QCryptographicHash hash(QCryptographicHash::Sha256);
    require(file.seek(0) && hash.addData(&file) && file.seek(0), QStringLiteral("读取备份校验值失败。"));
    return hash.result();
}

using Archive = QHash<QString, QByteArray>;
Archive unpack(QFile& file, const std::atomic_bool* cancel)
{
    Archive result;
    QSet<QString> seen;
    const QRegularExpression path(R"(^rhsj/([a-z0-9_]+)\.(txt|vts)$)");
    qint64 total = 0, kept = 0;
    constexpr int mb = 1024 * 1024;
    while (file.pos() < file.size()) {
        checkCanceled(cancel);
        const auto head = file.read(44);
        require(head.size() == 44 && seen.size() < 4096, QStringLiteral("ACD 文件头不完整或文件数过多。"));
        auto name = head.left(32);
        const int zero = name.indexOf('\0');
        if (zero >= 0)
            name.truncate(zero);
        const auto key = QString::fromLatin1(name.trimmed().toLower().replace('\\', '/'));
        const auto match = path.match(key);
        const auto flag = qFromLittleEndian<quint32>(head.constData() + 32);
        const auto length = qFromLittleEndian<quint32>(head.constData() + 36);
        const auto size = qFromLittleEndian<quint32>(head.constData() + 40);
        total += length;
        require(match.hasMatch() && !seen.contains(key) && flag == 1 && length <= 96 * mb && size
                && size <= 100 * mb && size <= file.size() - file.pos() && total <= 512 * mb,
            QStringLiteral("ACD 条目路径、标记、长度异常，或存在重复文件。"));
        seen.insert(key);
        const auto input = file.read(size);
        require(input.size() == int(size), QStringLiteral("备份数据读取不完整。"));
        QByteArray data(int(length) + 1, Qt::Uninitialized);
        z_stream z = {};
        z.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(input.constData()));
        z.avail_in = input.size();
        z.next_out = reinterpret_cast<Bytef*>(data.data());
        z.avail_out = data.size();
        require(inflateInit(&z) == Z_OK, QStringLiteral("解压初始化失败。"));
        const int rc = inflate(&z, Z_FINISH);
        inflateEnd(&z);
        require(rc == Z_STREAM_END && z.total_in == size && z.total_out == length,
            QStringLiteral("压缩流或长度校验失败：%1").arg(key));
        const QString table = match.captured(1);
        if (match.captured(2) == "txt" && (table == "data_stru" || names.contains(table))) {
            kept += length;
            data.truncate(int(length));
            require(kept <= 192 * mb && !data.contains('\0'), QStringLiteral("文本表过大或存在二进制内容。"));
            result.insert(table, data);
        }
    }
    for (const auto& name : names + QStringList { "data_stru" })
        require(result.contains(name), QStringLiteral("备份缺少 %1.txt。").arg(name));
    return result;
}

enum class Kind { Text, Integer, Number, Date };
struct Column {
    QString name, ddl;
    Kind kind = Kind::Text;
    int width = 0;
};
struct Table {
    QString name;
    QVector<Column> columns;
    QByteArray data;
    int index(const QString& field) const
    {
        for (int i = 0; i < columns.size(); ++i)
            if (columns.at(i).name == field)
                return i;
        throw QStringLiteral("%1 缺少采集字段 %2。").arg(name, field);
    }
};

QVector<Table> parse(const Archive& files)
{
    // Never execute DDL from the archive. Rebuild columns from identifiers,
    // a fixed type vocabulary and bounded lengths, retaining source order.
    const QRegularExpression create(R"(^create\s+table\s+([a-z0-9_]+)\s*\((.*)\)\s*$)");
    const QRegularExpression column(
        R"col(^("[a-z_][a-z0-9_]{0,62}"|[a-z_][a-z0-9_]{0,62})\s+(integer|smallint|double|date|(?:var)?char\(([0-9]{1,4})\))$)col");
    QHash<QString, QString> definitions;
    const auto schema = files.value("data_stru");
    require(schema.size() <= 4 * 1024 * 1024, QStringLiteral("结构文件过大。"));
    for (const auto& raw : schema.split('\n')) {
        const auto m = create.match(QString::fromLatin1(raw).trimmed().toLower());
        const auto key = m.captured(1);
        if (!names.contains(key))
            continue;
        require(!definitions.contains(key), QStringLiteral("重复定义表 %1。").arg(key));
        definitions.insert(key, m.captured(2));
    }
    QVector<Table> tables;
    for (int i = 0; i < names.size(); ++i) {
        Table table;
        table.name = names.at(i);
        table.data = files.value(table.name);
        QSet<QString> fields;
        require(definitions.contains(table.name) && definitions.value(table.name).size() < 32768,
            QStringLiteral("找不到支持的 %1 表定义。").arg(table.name));
        for (const auto& part : definitions.value(table.name).split(',')) {
            const auto m = column.match(part.trimmed());
            Column c;
            c.name = m.captured(1).remove('"');
            const auto type = m.captured(2);
            c.width = m.captured(3).toInt();
            require(m.hasMatch() && !fields.contains(c.name) && fields.size() < 256
                    && (!type.contains("char") || (c.width > 0 && c.width <= 8000)),
                QStringLiteral("不支持的字段类型或重复字段：%1。").arg(table.name));
            fields.insert(c.name);
            c.ddl = "\"" + c.name + "\" " + type;
            if (type == "double")
                c.kind = Kind::Number;
            else if (type == "date")
                c.kind = Kind::Date;
            else if (type.endsWith("int") || type == "integer")
                c.kind = Kind::Integer;
            table.columns.append(c);
        }
        for (const auto& field : requiredColumns.at(i).split(' '))
            table.index(field);
        tables.append(table);
    }
    return tables;
}

template <class Visit> int eachRow(const Table& table, Visit visit)
{
    int row = 0;
    for (int pos = 0; pos < table.data.size();) {
        int end = table.data.indexOf('\n', pos);
        if (end < 0)
            end = table.data.size();
        require(
            end - pos <= 1024 * 1024 && ++row <= 1000000, QStringLiteral("%1 行过长或行数超限。").arg(table.name));
        auto line = table.data.mid(pos, end - pos);
        if (line.endsWith('\r'))
            line.chop(1);
        const auto fields = line.split('\t');
        require(fields.size() == table.columns.size(),
            QStringLiteral("%1 第 %2 行列数不符。").arg(table.name).arg(row));
        visit(fields, row);
        pos = end + 1;
    }
    return row;
}

QString decode(const QByteArray& bytes)
{
    static auto* codec = QTextCodec::codecForName("GBK");
    require(codec != nullptr, QStringLiteral("缺少 GBK 编码支持。"));
    const auto text = codec->toUnicode(bytes);
    require(codec->fromUnicode(text) == bytes, QStringLiteral("无法按 GBK 无损读取文本。"));
    return text;
}

// Load only the private, 32-bit driver. Never register a driver, touch PATH
// in the parent or connect to an engine by a customer-supplied name.
class Database
{
    QLibrary driver;
    QProcess engine;
    SQLHENV env = nullptr;
    SQLHDBC db = nullptr;
    SQLHSTMT statement = nullptr;
    bool connected = false;
    template <class T> T resolve(const char* name)
    {
        auto fn = reinterpret_cast<T>(driver.resolve(name));
        if (!fn)
            throw QStringLiteral("SQL Anywhere 驱动不完整：%1。").arg(QString::fromLatin1(name));
        return fn;
    }
#define RH_ODBC(fn) decltype(&::fn) fn##Ptr = resolve<decltype(&::fn)>(#fn)
    RH_ODBC(SQLAllocHandle);
    RH_ODBC(SQLFreeHandle);
    RH_ODBC(SQLSetEnvAttr);
    RH_ODBC(SQLDriverConnectW);
    RH_ODBC(SQLDisconnect);
    RH_ODBC(SQLGetDiagRecW);
    RH_ODBC(SQLExecDirectW);
    RH_ODBC(SQLPrepareW);
    RH_ODBC(SQLBindParameter);
    RH_ODBC(SQLExecute);
    RH_ODBC(SQLFetch);
    RH_ODBC(SQLGetData);
    RH_ODBC(SQLSetConnectAttrW);
    RH_ODBC(SQLEndTran);
#undef RH_ODBC

    void check(SQLRETURN rc, SQLSMALLINT type = SQL_HANDLE_STMT)
    {
        if (rc == SQL_SUCCESS)
            return;
        SQLWCHAR state[6] = {}, msg[512] = {};
        SQLINTEGER code = 0;
        SQLSMALLINT len = 0;
        const auto handle = type == SQL_HANDLE_STMT ? statement : type == SQL_HANDLE_DBC ? db : env;
        SQLGetDiagRecWPtr(type, handle, 1, state, &code, msg, 512, &len);
        // Driver messages may include a field value or connection string.
        throw QStringLiteral("SQL Anywhere 操作失败（%1，%2）。")
            .arg(QString::fromWCharArray(reinterpret_cast<const wchar_t*>(state)))
            .arg(code);
    }
    void reset()
    {
        if (statement)
            SQLFreeHandlePtr(SQL_HANDLE_STMT, statement);
        statement = nullptr;
        check(SQLAllocHandlePtr(SQL_HANDLE_STMT, db, &statement), SQL_HANDLE_DBC);
    }
    static SQLWCHAR* text(const QString& s)
    {
        return reinterpret_cast<SQLWCHAR*>(const_cast<ushort*>(s.utf16()));
    }
    void close()
    {
        if (statement)
            SQLFreeHandlePtr(SQL_HANDLE_STMT, statement);
        statement = nullptr;
        if (connected) {
            SQLEndTranPtr(SQL_HANDLE_DBC, db, SQL_ROLLBACK);
            SQLDisconnectPtr(db);
            connected = false;
        }
        if (db)
            SQLFreeHandlePtr(SQL_HANDLE_DBC, db);
        if (env)
            SQLFreeHandlePtr(SQL_HANDLE_ENV, env);
        db = nullptr;
        env = nullptr;
    }

public:
    explicit Database(const QDir& runtime)
        : driver(runtime.absoluteFilePath("dbodbc9.dll"))
    {
    }
    ~Database()
    {
        close();
        if (engine.state() != QProcess::NotRunning && !engine.waitForFinished(3000)) {
            engine.kill();
            engine.waitForFinished(3000);
        }
    }
    void open(const QDir& runtime, const QString& file, const QString& login, bool readOnly)
    {
        const auto id = "rh" + QUuid::createUuid().toString(QUuid::Id128).left(24);
        engine.setWorkingDirectory(runtime.absolutePath());
        auto environment = QProcessEnvironment::systemEnvironment();
        environment.insert("PATH",
            QDir::toNativeSeparators(runtime.absolutePath()) + ";" + qEnvironmentVariable("SystemRoot")
                + "\\System32");
        environment.remove("ASANY9");
        engine.setProcessEnvironment(environment);
        QStringList args = { "-qi", "-x", "none", "-ga", "-n", id };
        if (readOnly)
            args << "-r";
        args << QDir::toNativeSeparators(file) << "-n" << "Rhzw01";
        engine.start(runtime.absoluteFilePath("dbeng9.exe"), args);
        require(engine.waitForStarted(5000), QStringLiteral("无法启动随包的 SQL Anywhere 引擎。"));
        require(SQL_SUCCEEDED(SQLAllocHandlePtr(SQL_HANDLE_ENV, SQL_NULL_HANDLE, &env)),
            QStringLiteral("无法创建数据库环境。"));
        check(SQLSetEnvAttrPtr(env, SQL_ATTR_ODBC_VERSION, reinterpret_cast<SQLPOINTER>(SQL_OV_ODBC3), 0),
            SQL_HANDLE_ENV);
        check(SQLAllocHandlePtr(SQL_HANDLE_DBC, env, &db), SQL_HANDLE_ENV);
        const auto connection = "ENG=" + id + ";DBN=Rhzw01;ASTART=NO;LINKS=SharedMemory;" + login;
        SQLRETURN rc = SQL_ERROR;
        for (int i = 0; i < 100; ++i) {
            require(!engine.waitForFinished(100), QStringLiteral("独立引擎启动失败，请检查组件和输出路径。"));
            rc = SQLDriverConnectWPtr(
                db, nullptr, text(connection), SQL_NTS, nullptr, 0, nullptr, SQL_DRIVER_NOPROMPT);
            if (SQL_SUCCEEDED(rc))
                break;
        }
        connected = SQL_SUCCEEDED(rc);
        if (!connected)
            check(rc, SQL_HANDLE_DBC);
        check(SQLSetConnectAttrWPtr(db, SQL_ATTR_AUTOCOMMIT, reinterpret_cast<SQLPOINTER>(SQL_AUTOCOMMIT_OFF), 0),
            SQL_HANDLE_DBC);
    }
    void finish()
    {
        close();
        require((engine.state() == QProcess::NotRunning || engine.waitForFinished(15000))
                && engine.exitStatus() == QProcess::NormalExit && engine.exitCode() == 0,
            QStringLiteral("独立引擎未正常关闭。"));
    }
    void commit()
    {
        check(SQLEndTranPtr(SQL_HANDLE_DBC, db, SQL_COMMIT), SQL_HANDLE_DBC);
    }
    void execute(const QString& sql)
    {
        reset();
        check(SQLExecDirectWPtr(statement, text(sql), SQL_NTS));
    }
    bool next()
    {
        const auto rc = SQLFetchPtr(statement);
        if (rc == SQL_NO_DATA)
            return false;
        check(rc);
        return true;
    }
    struct Value {
        int integer = 0;
        double number = 0;
        SQL_DATE_STRUCT date = {};
        QVector<wchar_t> string;
        SQLLEN length = 0;
        SQLSMALLINT ctype = 0, type = 0;
        SQLLEN capacity = 0;
        SQLULEN width = 0;
        SQLPOINTER address = nullptr;
        void init(const Column& col)
        {
            switch (col.kind) {
            case Kind::Text:
                string.resize(col.width + 1);
                ctype = SQL_C_WCHAR;
                type = SQL_VARCHAR;
                width = col.width;
                capacity = string.size() * sizeof(wchar_t);
                address = string.data();
                break;
            case Kind::Number:
                ctype = SQL_C_DOUBLE;
                type = SQL_DOUBLE;
                width = 15;
                capacity = sizeof(number);
                address = &number;
                break;
            case Kind::Integer:
                ctype = SQL_C_SLONG;
                type = SQL_INTEGER;
                width = 10;
                capacity = sizeof(integer);
                address = &integer;
                break;
            case Kind::Date:
                ctype = SQL_C_TYPE_DATE;
                type = SQL_TYPE_DATE;
                width = 10;
                capacity = sizeof(date);
                address = &date;
                break;
            }
        }
        bool set(const QByteArray& source)
        {
            if (source.isEmpty() && type != SQL_VARCHAR) {
                length = SQL_NULL_DATA;
                return true;
            }
            length = capacity;
            bool ok = false;
            if (type == SQL_VARCHAR) {
                if (source.size() > int(width))
                    return false;
                const auto s = decode(source);
                if (s.size() > int(width))
                    return false;
                string[s.toWCharArray(string.data())] = 0;
                length = s.size() * sizeof(wchar_t);
                return true;
            }
            if (type == SQL_DOUBLE) {
                number = source.toDouble(&ok);
                return ok && std::isfinite(number);
            }
            if (type == SQL_INTEGER) {
                integer = source.toInt(&ok);
                return ok;
            }
            const auto d = QDate::fromString(QString::fromLatin1(source), "yyyy-MM-dd");
            if (!d.isValid())
                return false;
            date.year = SQLSMALLINT(d.year());
            date.month = SQLUSMALLINT(d.month());
            date.day = SQLUSMALLINT(d.day());
            return true;
        }
        void hash(QCryptographicHash& h) const
        {
            h.addData(reinterpret_cast<const char*>(&length), sizeof(length));
            if (length > 0)
                h.addData(static_cast<const char*>(address), int(length));
        }
    };
    void prepare(const QString& sql, QVector<Value>& values)
    {
        reset();
        check(SQLPrepareWPtr(statement, text(sql), SQL_NTS));
        for (int i = 0; i < values.size(); ++i) {
            auto& v = values[i];
            check(SQLBindParameterPtr(statement, SQLUSMALLINT(i + 1), SQL_PARAM_INPUT, v.ctype, v.type, v.width, 0,
                v.address, v.capacity, &v.length));
        }
    }
    void insert()
    {
        check(SQLExecutePtr(statement));
    }
    void get(int i, Value& v)
    {
        check(SQLGetDataPtr(statement, SQLUSMALLINT(i + 1), v.ctype, v.address, v.capacity, &v.length));
        require(v.length == SQL_NULL_DATA || (v.length >= 0 && v.length <= v.capacity),
            QStringLiteral("回读字段长度异常。"));
    }
};

using Fingerprints = QHash<QByteArray, int>;

void transfer(Database& db, const Table& table, const QString& owner, Fingerprints& expected, bool verify,
    QString& stage, const std::atomic_bool* cancel)
{
    const QString target = owner + "\"" + table.name + "\"";
    stage = (verify ? QStringLiteral("回读 ") : QStringLiteral("写入 ")) + target;
    const QString operation = stage;
    QStringList cols, params;
    QVector<Database::Value> values(table.columns.size());
    for (int i = 0; i < values.size(); ++i) {
        cols.append(table.columns.at(i).ddl);
        params.append("?");
        values[i].init(table.columns.at(i));
    }
    if (!verify) {
        db.execute("create table " + target + "(" + cols.join(',') + ")");
        db.prepare("insert into " + target + " values(" + params.join(',') + ")", values);
        eachRow(table, [&](const QList<QByteArray>& row, int line) {
            if (line % 128 == 1)
                checkCanceled(cancel);
            stage = operation + QStringLiteral(" 第 %1 行").arg(line);
            QCryptographicHash h(QCryptographicHash::Sha256);
            for (int i = 0; i < values.size(); ++i) {
                require(values[i].set(row.at(i)),
                    QStringLiteral("字段 %1 超长或类型不匹配。").arg(table.columns.at(i).name));
                values.at(i).hash(h);
            }
            db.insert();
            ++expected[h.result()];
        });
        db.commit();
        return;
    }
    db.execute("select * from " + target);
    int n = 0;
    while (db.next()) {
        if (n % 128 == 0)
            checkCanceled(cancel);
        QCryptographicHash h(QCryptographicHash::Sha256);
        for (int i = 0; i < values.size(); ++i) {
            db.get(i, values[i]);
            values.at(i).hash(h);
        }
        auto it = expected.find(h.result());
        require(it != expected.end(), QStringLiteral("第 %1 条记录与原始字段不符，未发布。").arg(n + 1));
        if (--it.value() == 0)
            expected.erase(it);
        ++n;
    }
    require(expected.isEmpty(), QStringLiteral("回读缺少原始记录。"));
}

Table inspect(const QVector<Table>& tables, Result& result, const std::atomic_bool* cancel)
{
    const auto& xt = tables.at(0);
    const auto mc = xt.index("mc"), nr = xt.index("nr");
    QByteArray company;
    eachRow(xt, [&](const QList<QByteArray>& row, int) {
        if (row.at(mc) == "xt_dwmc") {
            require(company.isEmpty(), QStringLiteral("账套名称重复。"));
            company = row.at(nr);
        } else if (row.at(mc) == "xt_kzrq") {
            require(result.startDate.isEmpty(), QStringLiteral("启用日期重复。"));
            result.startDate = QString::fromLatin1(row.at(nr));
        }
    });
    result.accountName = decode(company);
    require(!result.accountName.trimmed().isEmpty() && QDate::fromString(result.startDate, "yyyy.MM.dd").isValid(),
        QStringLiteral("无法确认账套名称或启用日期。"));
    qint64 cells = 0;
    for (const auto& table : tables) {
        const int flag = table.name == "pzdj" ? table.index("pzdj_bz") : -1;
        const int count = eachRow(table, [&](const QList<QByteArray>& fields, int line) {
            if (line % 128 == 1)
                checkCanceled(cancel);
            cells += fields.size();
            require(cells <= 8000000, QStringLiteral("业务字段总数超过 800 万。"));
            if (flag >= 0) {
                if (fields.at(flag) == "2")
                    ++result.statusTwo;
                if (fields.at(flag) == "0")
                    ++result.statusZero;
            }
        });
        if (table.name == "kmbm")
            result.subjects = count;
        if (table.name == "nc")
            result.balances = count;
        if (table.name == "pzdj")
            result.vouchers = count;
        if (table.name == "pz")
            result.entries = count;
    }
    Table registry;
    registry.name = "xttz";
    registry.columns
        = { { "dm", "dm char(2)", Kind::Text, 2 }, { "tz_name", "tz_name varchar(255)", Kind::Text, 255 } };
    registry.data = result.accountId.toLatin1() + "\t" + company;
    return registry;
}

QString prepare(const QDir& runtime, const QString& path)
{
    // Load the tested engine, driver and blank catalog as a matched set.
    static const struct {
        const char* name;
        const char* sha;
    } assets[] = {
        { "blank.dat", "84c4a393adae9f50192342ca9737bbd930852994c5c77826b91f82abda03b12a" },
        { "dbctrs9.dll", "99e4f3bca806dee4a53a3d01e8ec144010978cfb5e0a4d7ffba62fdb29c2cc83" },
        { "dbeng9.exe", "b9d9aaa88d6c42f3e583b2ee72fea7d83b7642094b6daf97fc68bfaa563da9b5" },
        { "dblgen9.dll", "9136b7c0e85c4e3c782281c8c5aa1bd8b1ed84cfbc9dbf3f73f64e5761f7273c" },
        { "dblgzh9.dll", "0efb1bfaecf935ae4fbb6312a4da9a4fc067e6485debbf7113fcad88e874b2ce" },
        { "dbodbc9.dll", "1bafff2b052b9546d5274158f99ce2bfcff1be95454f5ccf9035a3a10e5169cd" },
        { "dbserv9.dll", "ca1641ddae09b725a8e6d6676a43888a5fc71befe24ae0eb5110f9c76aee52df" },
    };
    QByteArray packed;
    for (const auto& item : assets) {
        const auto name = QString::fromLatin1(item.name);
        QFile file(runtime.filePath(name));
        require(file.open(QIODevice::ReadOnly) && file.size() > 0 && file.size() <= 4096 * 1024,
            QStringLiteral("缺少或无法读取 RunHeng/%1，请重新部署完整工具包。").arg(name));
        require(digest(file).toHex() == item.sha,
            QStringLiteral("RunHeng/%1 损坏或版本不匹配，请重新部署完整工具包。").arg(name));
        if (name == "blank.dat")
            packed = file.readAll();
    }
    // Template and its fixed local format profile are provisioned together.
    const auto data = qUncompress(packed);
    const int offset = data.indexOf('\n');
    require(offset > 0 && offset < 256 && data.size() > offset + 1, QStringLiteral("空库模板不完整。"));
    QFile db(path);
    require(db.open(QIODevice::WriteOnly | QIODevice::NewOnly)
            && db.write(data.constData() + offset + 1, data.size() - offset - 1) == data.size() - offset - 1
            && db.flush(),
        QStringLiteral("无法创建数据库副本。"));
    return QString::fromLatin1(data.left(offset));
}
}

Result convert(
    const QString& source, const QString& outputParent, const Progress& progress, const std::atomic_bool* cancel)
{
    Result result;
    QString stage = QStringLiteral("读取备份");
    try {
        const QFileInfo info(source);
        QFile file(source);
        require(info.isFile() && info.suffix().toLower() == "acd" && file.open(QIODevice::ReadOnly),
            QStringLiteral("请选择可读的单账套 ACD 文件。"));
        const auto id = QRegularExpression("^ZW([0-9]{2})", QRegularExpression::CaseInsensitiveOption)
                            .match(info.completeBaseName());
        require(
            id.hasMatch(), QStringLiteral("无法从文件名确认账套编号，请使用原始 ZW 加两位数字开头的备份文件名。"));
        result.accountId = id.captured(1);
        require(
            file.size() > 44 && file.size() <= 256 * 1024 * 1024, QStringLiteral("备份为空、过短或超过 256 MiB。"));
        const auto original = digest(file);
        auto tables = parse(unpack(file, cancel));
        tables.append(inspect(tables, result, cancel));
        checkCanceled(cancel);
        stage = QStringLiteral("准备恢复");
        require(
            !outputParent.trimmed().isEmpty() && QDir().mkpath(outputParent), QStringLiteral("无法创建输出目录。"));
        const QDir parent(outputParent);
        const QString target = parent.absoluteFilePath(info.completeBaseName() + "_RunHeng");
        require(!QFileInfo::exists(target), QStringLiteral("结果目录已存在，请更换输出目录：%1").arg(target));
        QTemporaryDir temp(parent.absoluteFilePath(".runheng-XXXXXX"));
        require(temp.isValid() && QDir(temp.path()).mkdir("rhsj"), QStringLiteral("无法创建独立恢复目录。"));
        const QString dbfile = temp.path() + "/rhsj/Rhzw01.db";
        const QDir runtime(QCoreApplication::applicationDirPath() + "/RunHeng");
        const auto login = prepare(runtime, dbfile);
        QVector<Fingerprints> expected(tables.size());
        const QString owner = "zw" + result.accountId;
        for (int pass = 0; pass < 2; ++pass) {
            stage = pass ? QStringLiteral("重新打开数据库") : QStringLiteral("启动独立引擎");
            Database db(runtime);
            db.open(runtime, dbfile, login, pass == 1);
            if (!pass)
                db.execute("grant connect to " + owner);
            for (int i = 0; i < tables.size(); ++i) {
                checkCanceled(cancel);
                const auto& table = tables.at(i);
                if (progress)
                    progress(pass * tables.size() + i, 2 * tables.size(),
                        (pass ? QStringLiteral("回读 ") : QStringLiteral("写入 ")) + table.name);
                transfer(db, table, table.name == "xttz" ? QString() : owner + ".", expected[i], pass == 1, stage,
                    cancel);
            }
            if (!pass)
                db.execute("checkpoint");
            stage = QStringLiteral("关闭独立引擎");
            db.finish();
        }
        stage = QStringLiteral("发布结果");
        require(original == digest(file), QStringLiteral("恢复期间源文件发生变化。"));
        require(QDir(temp.path() + "/rhsj").entryList(QDir::Files) == QStringList { "Rhzw01.db" },
            QStringLiteral("结果目录存在意外的数据库附属文件。"));
        checkCanceled(cancel);
        require(QDir().rename(temp.path(), target), QStringLiteral("无法发布结果，请检查同名目录或权限。"));
        temp.setAutoRemove(false);
        result.directory = target;
        result.database = target + "/rhsj/Rhzw01.db";
    } catch (const QString& error) {
        result.error = stage + QStringLiteral("：") + error;
    } catch (const std::exception&) {
        result.error = stage + QStringLiteral("失败，请检查文件大小和可用内存。");
    }
    return result;
}
}
