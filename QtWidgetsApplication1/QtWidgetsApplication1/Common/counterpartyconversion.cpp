#include "counterpartyconversion.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QMap>
#include <QProcess>
#include <QProcessEnvironment>
#include <QSet>
#include <QTemporaryDir>
#include <QVector>
#include <QVariant>
#include <algorithm>
#include <stdexcept>

namespace CounterpartyConversion {
namespace {
struct Failure { QString message; };
void require(bool condition, const QString &message) { if (!condition) throw Failure{message}; }
QString text(const QJsonValue &value) { return value.toVariant().toString(); }
QByteArray encode(const QJsonValue &value)
{
    const auto array = QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact);
    return array.mid(1, array.size() - 2);
}

// JSON is validated before indexing. Keep slices rather than reserializing amounts/IDs
// through Qt 5's double representation.
struct Span { int start; int end; };
void whitespace(const QByteArray &s, int &p)
{
    while (p < s.size() && (s[p] == ' ' || s[p] == '\r' || s[p] == '\n' || s[p] == '\t')) ++p;
}
void token(const QByteArray &s, int &p)
{
    const char first = s.at(p++);
    if (first == '"') {
        while (p < s.size()) {
            const char c = s[p++];
            if (c == '\\') ++p;
            else if (c == '"') return;
        }
    } else if (first == '[' || first == '{') {
        const char end = first == '[' ? ']' : '}';
        while (p < s.size()) {
            whitespace(s, p);
            if (s.at(p) == end) { ++p; return; }
            if (s[p] == ',' || s[p] == ':') ++p;
            else token(s, p);
        }
    } else {
        while (p < s.size() && s[p] != ',' && s[p] != '}' && s[p] != ']'
               && s[p] != ' ' && s[p] != '\r' && s[p] != '\n' && s[p] != '\t') ++p;
    }
}
struct Object
{
    QByteArray raw;
    QJsonObject value;
    QMap<QString, Span> fields;
    QMap<QString, QByteArray> changes;
    Object() : Object(QByteArray("{}")) {}
    explicit Object(const QByteArray &bytes) : raw(bytes)
    {
        QJsonParseError error;
        const auto document = QJsonDocument::fromJson(bytes, &error);
        require(error.error == QJsonParseError::NoError && document.isObject(),
                QStringLiteral("无效的 JSON 对象：%1").arg(error.errorString()));
        value = document.object();
        int p = bytes.startsWith("\xEF\xBB\xBF") ? 3 : 0;
        whitespace(raw, p);
        ++p;
        while (p < raw.size()) {
            whitespace(raw, p);
            if (raw.at(p) == '}') break;
            const int begin = p;
            token(raw, p);
            const QString key = QJsonDocument::fromJson("[" + raw.mid(begin, p - begin) + "]").array()[0].toString();
            require(!fields.contains(key), QStringLiteral("JSON 包含重复字段：%1").arg(key));
            whitespace(raw, p);
            ++p;
            whitespace(raw, p);
            const int start = p;
            token(raw, p);
            fields.insert(key, {start, p});
            whitespace(raw, p);
            if (raw.at(p) == ',') ++p;
        }
    }
    QString get(const QString &key) const { return text(value.value(key)); }
    void set(const QString &key, const QJsonValue &v)
    {
        if (value.value(key) == v) return;
        value[key] = v;
        changes[key] = encode(v);
    }
    void setRaw(const QString &key, const QByteArray &bytes) { changes[key] = bytes; }
    QByteArray field(const QString &key) const
    {
        const auto span = fields.value(key, {-1, -1});
        return span.start < 0 ? QByteArray() : raw.mid(span.start, span.end - span.start);
    }
    QByteArray bytes() const
    {
        struct Patch { int start; int end; QByteArray data; };
        QVector<Patch> patches;
        QByteArray added;
        for (auto it = changes.begin(); it != changes.end(); ++it) {
            if (fields.contains(it.key())) {
                const auto span = fields[it.key()];
                patches.append({span.start, span.end, it.value()});
            } else {
                if (!fields.isEmpty() || !added.isEmpty()) added += ',';
                added += encode(it.key()) + ':' + it.value();
            }
        }
        if (!added.isEmpty()) {
            const int end = raw.lastIndexOf('}');
            patches.append({end, end, added});
        }
        std::sort(patches.begin(), patches.end(), [](const Patch &a, const Patch &b) { return a.start < b.start; });
        QByteArray result;
        int p = 0;
        for (const auto &patch : patches) {
            result += raw.mid(p, patch.start - p);
            result += patch.data;
            p = patch.end;
        }
        return result + raw.mid(p);
    }
};
QVector<Object> rows(const Object &root, const QString &key, bool mandatory = false)
{
    const auto v = root.value.value(key);
    require(!mandatory || v.isArray(), QStringLiteral("缺少数组 %1").arg(key));
    if (v.isUndefined() || v.isNull()) return {};
    require(v.isArray(), QStringLiteral("%1 不是数组").arg(key));
    const QByteArray raw = root.field(key);
    QVector<Object> result;
    int p = 1;
    while (p < raw.size()) {
        whitespace(raw, p);
        if (raw.at(p) == ']') break;
        const int start = p;
        token(raw, p);
        result.append(Object(raw.mid(start, p - start)));
        whitespace(raw, p);
        if (raw.at(p) == ',') ++p;
    }
    return result;
}
QByteArray arrayBytes(const QVector<Object> &records)
{
    QByteArray result("[");
    for (const auto &record : records) {
        if (result.size() > 1) result += ',';
        result += record.bytes();
    }
    return result + ']';
}
QString availableCode(const QString &preferred, QSet<QString> &used)
{
    QString candidate = preferred;
    for (int n = 2; used.contains(candidate); ++n) candidate = preferred + '_' + QString::number(n);
    used.insert(candidate);
    return candidate;
}
using ItemKey = QPair<QString, QString>;
using ItemMap = QMap<ItemKey, QString>;
struct AccountPlan
{
    QStringList before;
    QStringList after;
    QString destination;
};

Result convert(const QByteArray &input, QByteArray *output)
{
    require(output != nullptr, QStringLiteral("缺少输出缓冲区"));
    Object root(input);
    Result result;
    auto types = rows(root, "GLProjectTypeList", true);
    auto projects = rows(root, "GLProjectList", true);
    auto accounts = rows(root, "GLAccountList", true);
    QSet<QString> sourceTypes, typeCodes;
    QMap<QString, QString> destinationTypes;
    const QString customer = QStringLiteral("客户"), supplier = QStringLiteral("供应商");
    for (const auto &type : types) {
        const QString code = type.get("ProjTypeCode"), name = type.get("ProjTypeName");
        require(!code.isEmpty() && !typeCodes.contains(code), QStringLiteral("辅助核算类别编码为空或重复：%1").arg(code));
        typeCodes.insert(code);
        if (name == QStringLiteral("往来单位")) sourceTypes.insert(code);
        if (name == customer || name == supplier) {
            require(!destinationTypes.contains(name), QStringLiteral("存在多个“%1”类别，无法确定合并目标").arg(name));
            destinationTypes[name] = code;
        }
    }
    if (sourceTypes.isEmpty()) { result.ok = true; *output = input; return result; }
    QVector<Object> nextTypes;
    for (const auto &type : types) if (!sourceTypes.contains(type.get("ProjTypeCode"))) nextTypes.append(type);
    for (const auto &name : {customer, supplier}) {
        if (!destinationTypes.contains(name)) {
            Object type("{}");
            destinationTypes[name] = availableCode(name == customer ? "003" : "004", typeCodes);
            type.set("ProjTypeCode", destinationTypes[name]);
            type.set("ProjTypeName", name);
            nextTypes.append(type);
        }
    }
    QVector<Object> nextProjects;
    QMap<QString, ItemMap> mappings;
    QMap<ItemKey, Object> originalItems;
    for (const auto &item : projects) {
        const ItemKey key{item.get("ProjTypeCode"), item.get("ProjCode")};
        require(!key.second.isEmpty() && !originalItems.contains(key), QStringLiteral("辅助核算明细编码为空或重复：%1/%2").arg(key.first, key.second));
        originalItems.insert(key, item);
        if (sourceTypes.contains(key.first)) {
            require(!item.get("ProjName").isEmpty(), QStringLiteral("往来单位 %1 名称为空，无法按名称合并").arg(key.second));
            ++result.sourceItems;
        } else if (!destinationTypes.values().contains(key.first)) nextProjects.append(item);
    }
    for (const auto &destination : destinationTypes) {
        QSet<QString> used;
        QMap<QString, QString> byName;
        QVector<Object> merged;
        QVector<ItemKey> origins;
        ItemMap map;
        for (const auto &item : projects)
            if (item.get("ProjTypeCode") == destination) used.insert(item.get("ProjCode"));
        // Existing target entries win; source order never changes their code or metadata.
        for (int pass = 0; pass < 2; ++pass) {
            for (const auto &item : projects) {
                const QString type = item.get("ProjTypeCode"), code = item.get("ProjCode"), name = item.get("ProjName");
                if (pass == 0 ? type != destination : !sourceTypes.contains(type)) continue;
                const ItemKey key{type, code};
                require(!name.isEmpty(), QStringLiteral("目标辅助核算 %1/%2 名称为空").arg(type, code));
                if (byName.contains(name)) {
                    map[key] = byName[name];
                    ++result.mergedItems;
                    continue;
                }
                Object next = item;
                const QString nextCode = pass == 0 ? code : availableCode(code, used);
                next.set("ProjTypeCode", destination);
                next.set("ProjCode", nextCode);
                byName[name] = nextCode;
                map[key] = nextCode;
                merged.append(next);
                origins.append(key);
                if (pass == 1) ++result.createdItems;
            }
        }
        QMap<QString, QString> parents;
        for (int i = 0; i < merged.size(); ++i) {
            const QString parent = merged[i].get("ProjParentCode");
            QString mapped;
            if (!parent.isEmpty()) {
                const ItemKey key{origins[i].first, parent};
                require(map.contains(key), QStringLiteral("辅助核算父级不存在：%1/%2").arg(key.first, parent));
                mapped = map[key];
            }
            parents[merged[i].get("ProjCode")] = mapped;
            if (merged[i].value.contains("ProjParentCode") || !mapped.isEmpty()) merged[i].set("ProjParentCode", mapped);
        }
        const auto parentValues = parents.values();
        for (auto &item : merged) {
            QString code = item.get("ProjCode"), ancestor = code;
            QSet<QString> visited;
            int level = 0;
            while (!ancestor.isEmpty()) {
                require(!visited.contains(ancestor) && parents.contains(ancestor),
                        QStringLiteral("同名合并后辅助核算层级存在循环或无效父级：%1").arg(code));
                visited.insert(ancestor);
                ++level;
                ancestor = parents[ancestor];
            }
            item.set("ProjLevel", level);
            item.set("ProjIsDetail", parentValues.contains(code) ? 0 : 1);
            nextProjects.append(item);
        }
        mappings[destination] = map;
    }

    QMap<ItemKey, AccountPlan> plans;
    QMap<QString, QList<ItemKey>> plansByCode;
    QVector<Object> nextAccounts;
    for (auto account : accounts) {
        const QString code = account.get("AcctCode");
        const ItemKey key{account.get("AccountYear"), code};
        require(!code.isEmpty() && !plans.contains(key), QStringLiteral("科目编码为空或同年度重复：%1/%2").arg(key.first, code));
        AccountPlan plan;
        const QString name = account.get("AcctName");
        plan.destination = destinationTypes[(name.contains(QStringLiteral("预付")) || name.contains(QStringLiteral("应付"))) ? supplier : customer];
        bool affected = false;
        for (int slot = 1; slot <= 6; ++slot) {
            const QString type = account.get(QString("AcctProjTypeCode%1").arg(slot));
            plan.before.append(type);
            affected |= sourceTypes.contains(type);
        }
        plan.after = plan.before;
        if (affected) {
            int targetSlot = plan.before.indexOf(plan.destination);
            for (int i = 0; i < 6; ++i) {
                if (!sourceTypes.contains(plan.before[i])) continue;
                if (targetSlot < 0) targetSlot = i;
                plan.after[i] = i == targetSlot ? plan.destination : QString();
            }
            int count = 0;
            for (int i = 0; i < 6; ++i) {
                if (plan.before[i] != plan.after[i]) account.set(QString("AcctProjTypeCode%1").arg(i + 1), plan.after[i]);
                if (!plan.after[i].isEmpty()) ++count;
            }
            account.set("AcctProjCount", count);
            QStringList allowNull;
            for (QString type : account.get("AllowNullAATypes").split(',', QString::SkipEmptyParts)) {
                type = type.trimmed();
                if (sourceTypes.contains(type)) type = plan.destination;
                if (!allowNull.contains(type)) allowNull.append(type);
            }
            if (account.value.contains("AllowNullAATypes")) account.set("AllowNullAATypes", allowNull.join(','));
            if (plan.destination == destinationTypes[customer]) ++result.customerAccounts;
            else ++result.supplierAccounts;
        }
        plans.insert(key, plan);
        plansByCode[code].append(key);
        nextAccounts.append(account);
    }

    // Use the original account slots to map references in every record list.
    // Patch only changed reference fields; amounts, years and other values retain
    // their original JSON bytes, including precision beyond Qt's double range.
    for (auto it = root.value.constBegin(); it != root.value.constEnd(); ++it) {
        if (!it.value().isArray() || it.key() == "GLProjectList" || it.key() == "GLProjectTypeList" || it.key() == "GLAccountList") continue;
        bool hasReferences = false;
        for (const auto &v : it.value().toArray()) {
            const auto record = v.toObject();
            for (int slot = 1; slot <= 6; ++slot) hasReferences |= record.contains(QString("ProjCode%1").arg(slot));
        }
        if (!hasReferences) continue;
        auto records = rows(root, it.key());
        int changedRows = 0;
        for (int row = 0; row < records.size(); ++row) {
            auto &record = records[row];
            bool populated = false;
            for (int slot = 1; slot <= 6; ++slot) populated |= !record.get(QString("ProjCode%1").arg(slot)).isEmpty();
            if (!populated) continue;
            QString code = record.get("AcctCode");
            if (code.isEmpty()) code = record.get("Code");
            ItemKey key{record.get("IntYear"), code};
            const QString context = QStringLiteral("%1 第 %2 行（科目 %3）").arg(it.key()).arg(row + 1).arg(code);
            if (!plans.contains(key)) {
                const auto candidates = plansByCode.value(code);
                // Packages may carry only the current chart with prior-year opening balances.
                // A unique definition is safe to reuse; multiple years must match explicitly.
                require(candidates.size() == 1,
                        context + QStringLiteral("无法确定对应年度科目"));
                key = candidates[0];
            }
            const auto plan = plans[key];
            QStringList next;
            for (int i = 0; i < 6; ++i) next.append(record.get(QString("ProjCode%1").arg(i + 1)));
            for (int i = 0; i < 6; ++i) {
                const QString oldType = plan.before[i], oldCode = record.get(QString("ProjCode%1").arg(i + 1));
                if (oldCode.isEmpty()) continue;
                const QString destination = sourceTypes.contains(oldType) ? plan.destination : oldType;
                if (!mappings.contains(destination)) continue;
                const auto &map = mappings[destination];
                require(map.contains({oldType, oldCode}), context + QStringLiteral("引用了不存在的辅助核算：%1/%2").arg(oldType, oldCode));
                next[i] = map[{oldType, oldCode}];
            }
            for (int i = 0; i < 6; ++i) {
                if (!sourceTypes.contains(plan.before[i])) continue;
                const int target = plan.after.indexOf(plan.destination);
                require(target >= 0, context + QStringLiteral("缺少目标辅助核算槽位"));
                if (i == target || next[i].isEmpty()) continue;
                require(next[target].isEmpty() || next[target] == next[i], context + QStringLiteral("往来单位与已有客户/供应商指向不同单位，不能合并"));
                next[target] = next[i];
                next[i].clear();
            }
            bool changed = false;
            for (int i = 0; i < 6; ++i) {
                const QString field = QString("ProjCode%1").arg(i + 1);
                if (record.get(field) != next[i]) {
                    record.set(field, next[i]);
                    changed = true;
                }
            }
            if (changed) ++changedRows;
        }
        if (changedRows > 0) {
            root.setRaw(it.key(), arrayBytes(records));
            result.changedReferenceRows += changedRows;
            result.changedReferenceLists[it.key()] = changedRows;
        }
    }
    root.setRaw("GLProjectTypeList", arrayBytes(nextTypes));
    root.setRaw("GLProjectList", arrayBytes(nextProjects));
    root.setRaw("GLAccountList", arrayBytes(nextAccounts));
    *output = root.bytes();
    result.ok = result.changed = true;
    return result;
}

void zipOperation(const QString &path, const QString &json, bool replace)
{
    // Only extract the selected entry to a fixed path; never trust an archive path.
    const QString script = QStringLiteral(
        "$ErrorActionPreference='Stop';[Console]::OutputEncoding=[Text.Encoding]::UTF8;"
        "Add-Type -AssemblyName System.IO.Compression;Add-Type -AssemblyName System.IO.Compression.FileSystem;"
        "$mode=if($env:LEMON_CP_REPLACE -eq '1'){[IO.Compression.ZipArchiveMode]::Update}else{[IO.Compression.ZipArchiveMode]::Read};"
        "$z=[IO.Compression.ZipFile]::Open($env:LEMON_CP_ZIP,$mode);try{"
        "$entries=@($z.Entries|Where-Object{[IO.Path]::GetFileName($_.FullName) -ieq 'AccountSet.json'});"
        "if($entries.Count -ne 1){throw 'ZIP must contain exactly one AccountSet.json (encrypted recovery backups are not supported)'};"
        "$entry=$entries[0];"
        "if($env:LEMON_CP_REPLACE -eq '1'){$name=$entry.FullName;$entry.Delete();"
        "[IO.Compression.ZipFileExtensions]::CreateEntryFromFile($z,$env:LEMON_CP_JSON,$name)|Out-Null}"
        "else{if($entry.Length -gt 268435456){throw 'AccountSet.json exceeds 256 MiB'};"
        "[IO.Compression.ZipFileExtensions]::ExtractToFile($entry,$env:LEMON_CP_JSON)}"
        "}finally{$z.Dispose()}");
    QProcess process;
    auto environment = QProcessEnvironment::systemEnvironment();
    environment.insert("LEMON_CP_ZIP", path);
    environment.insert("LEMON_CP_JSON", json);
    environment.insert("LEMON_CP_REPLACE", replace ? "1" : "0");
    process.setProcessEnvironment(environment);
    process.start("powershell.exe", {"-NoProfile", "-NonInteractive", "-Command", script});
    if (!process.waitForFinished(120000)) {
        process.kill(); process.waitForFinished(3000);
        throw Failure{QStringLiteral("处理 ZIP 失败或超时：%1").arg(process.errorString())};
    }
    require(process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0,
            QStringLiteral("处理 ZIP 失败：%1").arg(QString::fromUtf8(process.readAllStandardError())));
}
}

QJsonObject Result::toJson() const
{
    return {{"changed", changed}, {"output", outputPath}, {"sourceItems", sourceItems},
        {"createdItems", createdItems}, {"mergedItems", mergedItems},
        {"customerAccounts", customerAccounts}, {"supplierAccounts", supplierAccounts},
        {"changedReferenceRows", changedReferenceRows}, {"changedReferenceLists", changedReferenceLists}};
}
Result convertJson(const QByteArray &input, QByteArray *output)
{
    try { return convert(input, output); }
    catch (const Failure &error) { Result result; result.error = error.message; return result; }
    catch (const std::exception &) { Result result; result.error = QStringLiteral("转换失败：内存不足或数据超出处理范围"); return result; }
}
Result convertFile(const QString &inputPath, const QString &outputDirectory)
{
    try {
        const QFileInfo info(inputPath);
        const QString extension = info.suffix().toLower();
        require(info.isFile() && (extension == "zip" || extension == "json"), QStringLiteral("请选择 AccountSet.json 或包含它的导账 ZIP"));
        require(!outputDirectory.trimmed().isEmpty(), QStringLiteral("输出目录不能为空"));
        QTemporaryDir work;
        require(work.isValid(), QStringLiteral("无法创建转换临时目录"));
        const QString jsonPath = work.filePath("AccountSet.json");
        const QString zipPath = work.filePath("package.zip");
        if (extension == "zip") {
            require(QFile::copy(info.absoluteFilePath(), zipPath), QStringLiteral("无法复制输入 ZIP"));
            zipOperation(zipPath, jsonPath, false);
        } else require(QFile::copy(info.absoluteFilePath(), jsonPath), QStringLiteral("无法复制输入 JSON"));
        QFile file(jsonPath);
        require(file.open(QIODevice::ReadOnly) && file.size() <= 268435456, QStringLiteral("无法读取 JSON 或文件超过 256 MiB"));
        const QByteArray original = file.readAll();
        require(file.error() == QFileDevice::NoError, QStringLiteral("读取 JSON 失败"));
        file.close();
        QByteArray converted;
        auto result = convertJson(original, &converted);
        if (!result.ok || !result.changed) return result;
        require(file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(converted) == converted.size()
                && file.flush(), QStringLiteral("无法写入转换结果"));
        file.close();
        if (extension == "zip") zipOperation(zipPath, jsonPath, true);
        require(QDir().mkpath(outputDirectory), QStringLiteral("无法创建输出目录"));
        const QString base = info.completeBaseName() + QStringLiteral("_往来单位转客户供应商");
        for (int n = 1; ; ++n) {
            const QString name = base + (n == 1 ? QString() : "_" + QString::number(n)) + '.' + extension;
            const QString destination = QDir(outputDirectory).absoluteFilePath(name);
            if (QFileInfo::exists(destination)) continue;
            // QFile::copy refuses to overwrite, including concurrent conversions.
            if (QFile::copy(extension == "zip" ? zipPath : jsonPath, destination)) {
                result.outputPath = destination;
                return result;
            }
            require(QFileInfo::exists(destination), QStringLiteral("无法保存输出文件：%1").arg(destination));
        }
    } catch (const Failure &error) { Result result; result.error = error.message; return result; }
    catch (const std::exception &) { Result result; result.error = QStringLiteral("转换失败：内存不足或数据超出处理范围"); return result; }
}
}
