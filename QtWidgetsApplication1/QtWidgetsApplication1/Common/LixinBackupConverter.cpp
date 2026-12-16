#define NOMINMAX
#include <windows.h>
#include <comdef.h>
#import "msado15.dll" rename("EOF","EndOfFile") rename("BOF","BeginOfFile") rename_namespace("Ado")
#import "msadox.dll" rename_namespace("Adox")
#include "LixinBackupConverter.h"
#include "../ThirdParty/zlib/zlib.h"
#include <QDate>
#include <QDir>
#include <QFile>
#include <QRegularExpression>
#include <QSet>
#include <QTemporaryDir>
#include <QVector>
#include <QtEndian>

namespace LixinBackup {
namespace {
void check(bool ok, const QString& message)
{
    if (!ok) throw message;
}

struct Part {
    QString name;
    bool main;
    qint64 offset;
    int length;
};

QVector<Part> directory(QFile& file)
{
    const auto header = file.read(8);
    check(header.size() == 8 && header.startsWith("zlx\x01"), QStringLiteral("不是支持的利信 LBK 备份（zlx 版本 1）。"));
    const auto size = qFromLittleEndian<quint32>(header.constData() + 4);
    check(size && size <= 1024 * 1024, QStringLiteral("备份目录长度无效。"));
    const auto data = file.read(size);
    check(data.size() == int(size) && data.endsWith('\n'), QStringLiteral("备份目录不完整。"));
    QRegularExpression pattern(QStringLiteral("\\A([A-Za-z_][A-Za-z0-9_]{0,63})\\.(TBL|SET)\\|([0-9]{1,9})\\r?\\z"),
                               QRegularExpression::CaseInsensitiveOption);
    qint64 offset = file.pos();
    QSet<QString> names;
    QVector<Part> parts;
    for (const auto& line : data.left(data.size()-1).split('\n')) {
        auto match = pattern.match(QString::fromLatin1(line));
        const auto name = match.captured(1).toUpper();
        const bool main = match.captured(2).toUpper() == "SET";
        const int length = match.captured(3).toInt();
        check(match.hasMatch() && length && offset + length <= file.size() && parts.size() < 4096
              && !names.contains(name) && !name.startsWith("MSYS"), QStringLiteral("备份目录含无效表名、重复表或错误长度。"));
        names.insert(name);
        parts.append(Part{name, main, offset, length});
        offset += length;
    }
    check(offset == file.size(), QStringLiteral("备份总长度与目录不符。"));
    for (int i = 0; i < parts.size(); ++i) {
        if (parts[i].name == "ZTGL" && parts[i].main) {
            parts.move(i, 0);
            return parts;
        }
    }
    throw QStringLiteral("缺少账套信息 ZTGL.SET。");
}

_bstr_t wide(const QString& s) { return _bstr_t(reinterpret_cast<const wchar_t*>(s.utf16())); }
QString stringValue(const _variant_t& value)
{
    return value.vt == VT_BSTR ? QString::fromWCharArray(value.bstrVal, SysStringLen(value.bstrVal)) : QString();
}

Ado::_RecordsetPtr unpack(QFile& file, const Part& part, qint64& total)
{
    check(file.seek(part.offset), file.errorString());
    Ado::_StreamPtr stream(__uuidof(Ado::Stream));
    stream->Type = Ado::adTypeBinary;
    stream->Open(vtMissing, Ado::adModeUnknown, Ado::adOpenStreamUnspecified, L"", L"");
    struct Decoder {
        z_stream z = {};
        ~Decoder() { inflateEnd(&z); }
    } decoder;
    auto& z = decoder.z;
    check(inflateInit(&z) == Z_OK, QStringLiteral("无法初始化解压器。"));
    int left = part.length;
    QByteArray input;
    QByteArray output(65536, Qt::Uninitialized);
    for (;;) {
        if (!z.avail_in && left) {
            input = file.read(qMin(left, 65536));
            check(!input.isEmpty(), QStringLiteral("压缩数据截断。"));
            left -= input.size();
            z.next_in = reinterpret_cast<Bytef*>(input.data());
            z.avail_in = input.size();
        }
        z.next_out = reinterpret_cast<Bytef*>(output.data());
        z.avail_out = output.size();
        const int status = inflate(&z, Z_NO_FLUSH);
        const int count = output.size() - int(z.avail_out);
        total += count;
        check(status == Z_OK || status == Z_STREAM_END, QStringLiteral("表压缩数据损坏。"));
        check(z.total_out <= 128 * 1024 * 1024 && total <= 1024LL * 1024 * 1024, QStringLiteral("表数据超出解压限制。"));
        if (count) {
            if (z.total_out == unsigned(count))
                check(output.startsWith("\x01\x07TG"), QStringLiteral("不是 ADO 二进制记录集。"));
            _variant_t bytes;
            bytes.parray = SafeArrayCreateVector(VT_UI1, 0, count);
            check(bytes.parray != nullptr, QStringLiteral("内存不足。"));
            bytes.vt = VT_ARRAY | VT_UI1;
            memcpy(bytes.parray->pvData, output.constData(), count);
            stream->Write(bytes);
        }
        if (status == Z_STREAM_END) break;
    }
    check(!left && !z.avail_in && z.total_out >= 4, QStringLiteral("表数据长度不符。"));
    stream->Position = 0;
    Ado::_RecordsetPtr rows(__uuidof(Ado::Recordset));
    rows->Open(_variant_t(static_cast<IDispatch*>(stream.GetInterfacePtr())), vtMissing,
               Ado::adOpenUnspecified, Ado::adLockUnspecified, Ado::adCmdFile);
    return rows;
}

Ado::_ConnectionPtr createDatabase(const QString& path)
{
    // Both files must open with the importer's Lexsen Access profile.
    const auto connection = wide(QStringLiteral("Provider=Microsoft.Jet.OLEDB.4.0;Data Source=\"%1\";"
        "Jet OLEDB:Engine Type=5;Jet OLEDB:Database Password=7801172004lexsen;")
        .arg(QDir::toNativeSeparators(path)));
    Adox::_CatalogPtr catalog(__uuidof(Adox::Catalog));
    catalog->Create(connection);
    Ado::_ConnectionPtr db = catalog->GetActiveConnection();
    return db;
}

QString sqlType(const Ado::FieldPtr& field)
{
    switch (field->Type) {
    case Ado::adTinyInt: case Ado::adSmallInt: return "SMALLINT";
    case Ado::adUnsignedTinyInt: return "BYTE";
    case Ado::adInteger: return "LONG";
    case Ado::adSingle: return "SINGLE";
    case Ado::adDouble: return "DOUBLE";
    case Ado::adCurrency: return "CURRENCY";
    case Ado::adBoolean: return "BIT";
    case Ado::adDate: case Ado::adDBTimeStamp: return "DATETIME";
    case Ado::adBinary: case Ado::adVarBinary: case Ado::adLongVarBinary: return "LONGBINARY";
    case Ado::adLongVarWChar: case Ado::adLongVarChar: return "MEMO";
    case Ado::adChar: case Ado::adVarChar: case Ado::adWChar: case Ado::adVarWChar:
        if (field->DefinedSize > 0 && field->DefinedSize <= 255)
            return QStringLiteral("TEXT(%1)").arg(field->DefinedSize);
        return "MEMO";
    default: throw QStringLiteral("不支持的 ADO 字段类型 %1。").arg(int(field->Type));
    }
}

void execute(const Ado::_ConnectionPtr& db, const QString& sql)
{
    db->Execute(wide(sql), nullptr, Ado::adCmdText | Ado::adExecuteNoRecords);
}

int scalar(const Ado::_ConnectionPtr& db, const QString& sql)
{
    auto rows = db->Execute(wide(sql), nullptr, Ado::adCmdText);
    return int(rows->Fields->GetItem(0L)->Value);
}

// The source represents dates as yyyy.MM.dd. QDateTime in the importer
// needs a typed start date; voucher dates are consumed as strings.
_variant_t startDate(const _variant_t& value)
{
    if (value.vt == VT_DATE) return value;
    auto date = QDate::fromString(stringValue(value).trimmed().replace('.', '-').replace('/', '-'), Qt::ISODate);
    check(date.isValid(), QStringLiteral("账套启用日期无效。"));
    return _variant_t(double(QDate(1899, 12, 30).daysTo(date)), VT_DATE);
}

int copyTable(const Ado::_ConnectionPtr& db, const QString& name, const Ado::_RecordsetPtr& rows)
{
    const auto fields = rows->Fields;
    QVector<Ado::FieldPtr> from, to;
    QStringList columns;
    int dateIndex = -1, projectIndex = -1;
    static const QRegularExpression valid(QStringLiteral("\\A[A-Za-z_][A-Za-z0-9_]{0,63}\\z"));
    check(fields->Count > 0 && fields->Count <= 255, QStringLiteral("字段数量无效。"));
    for (long i = 0; i < fields->Count; ++i) {
        auto field = fields->GetItem(i);
        const auto key = QString::fromWCharArray(field->Name);
        check(valid.match(key).hasMatch(), QStringLiteral("不支持的字段名称。"));
        if (name == "ZTGL" && key.toUpper() == "QYRQ") dateIndex = i;
        if (name.endsWith("_PZGL_D") && key.toUpper() == "XMBH") projectIndex = i;
        columns << QStringLiteral("[%1] %2").arg(key, dateIndex == i ? QStringLiteral("DATETIME") : sqlType(field));
        from.append(field);
    }
    check(name != "ZTGL" || dateIndex >= 0, QStringLiteral("缺少启用日期字段。"));
    execute(db, QStringLiteral("CREATE TABLE [%1] (%2)").arg(name, columns.join(',')));
    Ado::_RecordsetPtr dest(__uuidof(Ado::Recordset));
    dest->Open(_variant_t(wide(name)), _variant_t(static_cast<IDispatch*>(db.GetInterfacePtr())),
               Ado::adOpenKeyset, Ado::adLockOptimistic, Ado::adCmdTableDirect);
    for (long i = 0; i < from.size(); ++i) to.append(dest->Fields->GetItem(i));
    db->BeginTrans();
    int count = 0;
    while (!rows->EndOfFile) {
        dest->AddNew();
        for (int i = 0; i < from.size(); ++i) {
            const auto value = from[i]->Value;
            if (i == dateIndex) to[i]->Value = startDate(value);
            // Jet evaluates the importer's Mid/Instr expression even for NULL project codes.
            else if (i == projectIndex && value.vt == VT_NULL) to[i]->Value = _variant_t(L"");
            else if (value.vt != VT_NULL) to[i]->Value = value;
        }
        dest->Update();
        rows->MoveNext();
        ++count;
    }
    dest->Close();
    db->CommitTrans();
    check(count == rows->RecordCount && count == scalar(db, QStringLiteral("SELECT Count(*) FROM [%1]").arg(name)),
          QStringLiteral("写入后行数不符。"));
    return count;
}

void completeSchema(const Ado::_ConnectionPtr& db, const QSet<QString>& tables, Result& result)
{
    const QString prefix = result.accountId + "_";
    for (const auto& name : QStringList{prefix+"YE", prefix+"PZGL_M", prefix+"PZGL_D", "MONEYTYPE"})
        check(tables.contains(name), QStringLiteral("缺少采集必需表 %1。").arg(name));

    auto addEmpty = [&](const QString& suffix, const QString& sql) {
        const auto name = prefix + suffix;
        if (tables.contains(name)) return;
        execute(db, sql.arg(name));
        result.emptyTables << name;
    };
    addEmpty("ITEMCLASS", "CREATE TABLE [%1] (f_ItemClassBH TEXT(20), f_ItemClassMC TEXT(255))");
    addEmpty("ITEM", "CREATE TABLE [%1] (f_ItemBH TEXT(255), f_ItemMC TEXT(255), f_ItemClassBH TEXT(20))");
    addEmpty("XMYE", "SELECT * INTO [%1] FROM [" + prefix + "YE] WHERE 1=0");
    execute(db, "CREATE INDEX ix_period ON [" + prefix + "YE] (KJN,KJY,KMDM)");
    execute(db, "CREATE INDEX ix_voucher ON [" + prefix + "PZGL_M] (KJN,KJY,PZH)");
}

void writeFiles(QFile& file, const QVector<Part>& parts, const QDir& dir,
                Result& result, const Progress& progress, QString& stage)
{
    qint64 total = 0;
    QSet<QString> tables;
    Ado::_ConnectionPtr mainDb, accountDb;
    for (const auto& part : parts) {
        stage = part.name;
        if (progress) progress(result.tables, parts.size(), stage);
        auto rows = unpack(file, part, total);
        if (part.name == "ZTGL") {
            check(rows->RecordCount == 1, QStringLiteral("只支持单账套备份。"));
            result.accountId = stringValue(rows->Fields->GetItem(L"ZTID")->Value).trimmed().toUpper();
            result.accountName = stringValue(rows->Fields->GetItem(L"ZTMC")->Value).trimmed();
            check(QRegularExpression(QStringLiteral("\\A[A-Z]{2}[0-9]{4}\\z")).match(result.accountId).hasMatch()
                  && !result.accountName.isEmpty(), QStringLiteral("账套编号或名称无效。"));
            stage = QStringLiteral("创建 Jet 4.0 数据库");
            mainDb = createDatabase(dir.filePath("LexsenMain.mdb"));
            accountDb = createDatabase(dir.filePath("LX" + result.accountId.right(4) + ".mdb"));
            stage = part.name;
        }
        const int count = copyTable(part.main ? mainDb : accountDb, part.name, rows);
        if (!part.main) tables.insert(part.name);
        if (part.name == result.accountId + "_YE") result.balances = count;
        if (part.name == result.accountId + "_PZGL_M") result.vouchers = count;
        if (part.name == result.accountId + "_PZGL_D") result.entries = count;
        ++result.tables;
    }
    stage = QStringLiteral("检查导账表");
    completeSchema(accountDb, tables, result);
    mainDb->Close();
    accountDb->Close();
}
}

Result convert(const QString& source, const QString& outputParent, const Progress& progress)
{
    Result result;
    QString stage = QStringLiteral("读取备份");
    const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    struct ComScope { HRESULT hr; ~ComScope() { if (SUCCEEDED(hr)) CoUninitialize(); } } com{hr};
    try {
        check(SUCCEEDED(hr) || hr == RPC_E_CHANGED_MODE, QStringLiteral("COM 初始化失败。"));
        QFile file(source);
        check(QFileInfo(source).suffix().toLower() == "lbk" && file.open(QIODevice::ReadOnly),
              QStringLiteral("请选择可读的 .LBK 文件。"));
        const auto parts = directory(file);
        check(!outputParent.trimmed().isEmpty() && QDir().mkpath(outputParent), QStringLiteral("无法创建输出目录。"));
        QDir parent(outputParent);
        const auto target = parent.absoluteFilePath(QFileInfo(source).completeBaseName() + "_MDB");
        check(!QFileInfo::exists(target), QStringLiteral("目标已存在，请更换输出目录：%1").arg(target));
        QTemporaryDir temp(parent.absoluteFilePath(".lixin-XXXXXX"));
        check(temp.isValid(), QStringLiteral("无法创建临时目录。"));
        writeFiles(file, parts, QDir(temp.path()), result, progress, stage);
        stage = QStringLiteral("保存文件");
        check(QDir().rename(temp.path(), target), QStringLiteral("无法保存到 %1，请检查目录权限或同名文件。").arg(target));
        temp.setAutoRemove(false);
        result.mainFile = target + "/LexsenMain.mdb";
        result.accountFile = target + "/LX" + result.accountId.right(4) + ".mdb";
    } catch (const _com_error& error) {
        const auto description = error.Description();
        const auto reason = error.Error() == REGDB_E_CLASSNOTREG
            ? QStringLiteral("缺少 32 位 ADO、ADOX 或 Jet 4.0 组件。")
            : QString::fromWCharArray(description.length() ? static_cast<const wchar_t*>(description) : error.ErrorMessage());
        result.error = QStringLiteral("%1：%2 (0x%3)").arg(stage, reason).arg(quint32(error.Error()), 8, 16, QChar('0'));
    } catch (const QString& error) {
        result.error = stage + QStringLiteral("：") + error;
    } catch (const std::exception&) {
        result.error = stage + QStringLiteral("：处理失败，请检查文件大小与可用内存。");
    }
    return result;
}
}
