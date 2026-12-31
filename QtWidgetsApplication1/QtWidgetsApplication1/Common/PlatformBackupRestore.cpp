#include "PlatformBackupRestore.h"
#include "BakBackupRestorer.h"
#include "SqlBackupCompatibility.h"
#include "InspurBackupRestorer.h"
#include "KisProBackupRestorer.h"
#include "TPlusBackupRestorer.h"
#include "U8BackupRestorer.h"
#include "XinZhongDaBackupRestorer.h"
#include "JinsuiBackupRestorer.h"
#include "logger.h"
#include <QFileInfo>
#include <QJsonObject>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QUuid>
#include <QVariant>
#include <algorithm>

namespace {
// Picker names match the corresponding export handlers in the import client.
struct SudaPicker
{
    QString platform;
    QString databasePattern;
    QString select;
};

const SudaPicker SudaPickers[] = {
    {"suda-3000", {}, {}},
    {"suda-5000", "%SDAccset", "SELECT NAME,CORPNAME FROM %1.dbo.ACCSET"},
    {"suda-3000-pro", "%CWACCSET|%SDAccset", "SELECT ACCSETNAME,CORPNAME FROM %1.dbo.ACCSET"},
    {"suda-3000-std", "%CWACCSET|%SDAccset", "SELECT NAME,CORPNAME FROM %1.dbo.ACCSET WHERE NOT EXISTS "
        "(SELECT 1 FROM %1.INFORMATION_SCHEMA.COLUMNS WHERE TABLE_SCHEMA='dbo' AND TABLE_NAME='ACCSET' AND COLUMN_NAME='ACCSETNAME')"},
    {"suda-v3-industrial", "SD31802N%", "SELECT MAX(CASE WHEN optionname='ACCSETNAME' THEN optionvalue END),"
        "MAX(CASE WHEN optionname='COMPANYNAME' THEN optionvalue END) FROM %1.dbo.accoptions"},
    {"suda-v3", "SDCW%", "SELECT ACCSETNAME,CORPNAME FROM %1.dbo.ACCSET"},
    {"suda-v5", "%SDAccset", "SELECT NAME,CORPNAME FROM %1.dbo.ACCSET"},
    {"suda-v7", "%SDAccset", "SELECT NAME,CORPNAME FROM %1.dbo.ACCSET"},
    {"suda-5000-pro", "%SDAccset", "SELECT NAME,CORPNAME FROM %1.dbo.ACCSET"},
    {"suda-7000", "%SDAccset", "SELECT NAME,CORPNAME FROM %1.dbo.ACCSET"}
};

const SudaPicker *sudaPicker(const QString &platform)
{
    for (const auto &picker : SudaPickers)
        if (picker.platform == platform) return &picker;
    return nullptr;
}

// Checks the importer's initial name filter before SQL touches any target.
bool matchesPickerName(const SudaPicker &picker, const QString &database)
{
    for (const auto &pattern : picker.databasePattern.split('|')) {
        if (pattern.startsWith('%') && database.endsWith(pattern.mid(1), Qt::CaseInsensitive)) return true;
        if (pattern.endsWith('%') && database.startsWith(pattern.chopped(1), Qt::CaseInsensitive)) return true;
    }
    return false;
}

T3RestoreResult restoreError(const QString &message)
{
    T3RestoreResult result;
    result.error = message;
    return result;
}

QJsonObject describe(const T3BackupSet &set, int row)
{
    return {{"set", row}, {"position", set.position}, {"backupSetId", set.backupSetId},
        {"database", set.databaseName}, {"recommendedDatabase", set.databaseName},
        {"backupDate", set.backupDate}, {"databaseVersion", set.databaseVersion}, {"restorable", true}};
}

// Reuse each desktop adapter, preserving its backup metadata and naming rules.
template <class Restorer>
void readRegisteredBackup(PlatformBackupCatalog &catalog, const T3SqlConnection &connection,
                          const QString &source, const QString &staging, bool groupU8 = false)
{
    const auto analysis = Restorer::analyze(connection, source, staging, {}, &AppLogger::operation);
    if (!analysis.success) {
        catalog.error = analysis.error;
        catalog.retryAnotherInstance = analysis.sets.isEmpty()
            || !SqlBackupCompatibility::error(analysis.sets, analysis.server).isEmpty();
        return;
    }
    const auto mainSet = std::min_element(analysis.sets.cbegin(), analysis.sets.cend(), [](const auto &left, const auto &right) {
        const bool leftIsData = left.databaseName.startsWith("UFDATA_", Qt::CaseInsensitive);
        const bool rightIsData = right.databaseName.startsWith("UFDATA_", Qt::CaseInsensitive);
        return leftIsData != rightIsData ? leftIsData : left.databaseName.right(4) < right.databaseName.right(4);
    });
    for (int row = 0; row < analysis.sets.size(); ++row) {
        auto item = describe(analysis.sets.at(row), row + 1);
        if (groupU8) {
            item["restorable"] = analysis.sets.cbegin() + row == mainSet;
            item["includesAllSets"] = item.value("restorable");
        }
        catalog.entries.append(item);
    }
    if (catalog.platform == "t3" && PlatformBackupRestore::canGroupT3Years(analysis.sets)) {
        catalog.restoreYears = [analysis, connection]() {
            QVector<T3RestoreSelection> selections;
            for (const auto &set : analysis.sets) selections.append({set, set.databaseName});
            return Restorer::restore(connection, analysis, selections, analysis.server.dataDirectory,
                analysis.server.logDirectory, {}, &AppLogger::operation);
        };
    }
    catalog.restore = [analysis, connection, groupU8](int row, const QString &database) {
        const auto &set = analysis.sets.at(row);
        QVector<T3RestoreSelection> selections{{set, database}};
        if (groupU8) {
            const QString targetAccount = database.section('_', 1, 1);
            for (const auto &companion : analysis.sets) {
                if (companion.position == set.position) continue;
                auto name = companion.databaseName.split('_');
                name[1] = targetAccount;
                selections.append({companion, name.join('_')});
            }
        }
        return Restorer::restore(connection, analysis, selections, analysis.server.dataDirectory,
            analysis.server.logDirectory, {}, &AppLogger::operation);
    };
}

bool needsAnotherReader(const BakBackupBatch& batch)
{
    return std::any_of(batch.entries.cbegin(), batch.entries.cend(), [](const BakBackupEntry& entry) {
        return entry.analysis.sets.isEmpty() || (BakBackupRestorer::isRestorable(entry)
            && !SqlBackupCompatibility::error(entry.analysis.sets, entry.analysis.server).isEmpty());
    });
}

// Explicit legacy platforms can still restore a control backup itself.
void readSuda(PlatformBackupCatalog &catalog, const T3SqlConnection &connection,
              const QString &source, const QString &staging, const SudaPicker &picker)
{
    const auto batch = BakBackupRestorer::readSuda({connection}, source, staging, {}, &AppLogger::operation);
    catalog.retryAnotherInstance = needsAnotherReader(batch);
    const auto autoRegister = [picker](const BakBackupEntry& entry) {
        return picker.platform == "suda-3000" || picker.platform == "suda-5000" || ((picker.platform == "suda-3000-pro" || picker.platform == "suda-3000-std" || picker.platform == "suda-5000-pro")
            && !matchesPickerName(picker, entry.analysis.sets.value(0).databaseName));
    };
    catalog.error = batch.error;
    for (int index = 0; index < batch.entries.size(); ++index) {
        const auto &entry = batch.entries.at(index);
        auto row = describe(entry.analysis.sets.value(0), index + 1);
        row["restorable"] = entry.analysis.success && BakBackupRestorer::isRestorable(entry);
        row["error"] = entry.analysis.error;
        if (autoRegister(entry)) row["automaticEdition"] = true;
        else {
            row["databaseNamePattern"] = picker.databasePattern;
            if (!matchesPickerName(picker, row.value("database").toString())) row.remove("recommendedDatabase");
        }
        catalog.entries.append(row);
    }
    catalog.restore = [batch, staging, connection, picker, autoRegister](int row, const QString &database) {
        const bool automatic = autoRegister(batch.entries.at(row));
        if (!automatic && !matchesPickerName(picker, database))
            return restoreError(QStringLiteral("目标库名不符合该速达版本的账套筛选规则（%1）。").arg(picker.databasePattern));
        BakBackupBatch selected;
        selected.entries.append(batch.entries.at(row));
        const auto validated = BakBackupRestorer::validateTarget(selected, connection, staging, {}, &AppLogger::operation);
        const auto &backup = validated.entries.first();
        if (!validated.error.isEmpty() || !backup.analysis.success)
            return restoreError(validated.error.isEmpty() ? backup.analysis.error : validated.error);
        return BakBackupRestorer::restore(connection, validated, {{0, database}}, backup.analysis.server.dataDirectory,
            backup.analysis.server.logDirectory, {}, &AppLogger::operation, automatic,
            picker.platform == "suda-5000" || picker.platform == "suda-5000-pro");
    };
}

void readXinZhongDa(PlatformBackupCatalog &catalog, const T3SqlConnection &connection, const QString &source)
{
    T3ServerInfo server;
    if (!T3BackupRestorer::testConnection(connection, &server, &catalog.error)) return;
    const auto analyses = XinZhongDaBackupRestorer::discover(source, &catalog.error, {}, &AppLogger::operation);
    for (const auto &analysis : analyses) {
        const QString database = XinZhongDaBackupRestorer::targetDatabase(analysis.accountCode, analysis.year);
        catalog.entries.append(QJsonObject{{"set", catalog.entries.size() + 1}, {"database", database},
            {"recommendedDatabase", database}, {"accountName", analysis.accountName}, {"year", analysis.year},
            {"subjectColumns", analysis.subjectColumns}, {"departmentBalanceRows", analysis.departmentBalanceRows},
            {"voucherRows", analysis.voucherRows}, {"approvedVoucherRows", analysis.approvedVoucherRows},
            {"lastVoucherDate", analysis.lastVoucherDate},
            {"input", analysis.directory}, {"restorable", analysis.success}, {"error", analysis.error}});
    }
    catalog.restore = [analyses, connection](int row, const QString &database) {
        const auto &analysis = analyses.at(row);
        const QString code = database.mid(4, database.size() - 8);
        const QString expected = XinZhongDaBackupRestorer::targetDatabase(code, analysis.year);
        if (expected.isEmpty() || database != expected)
            return restoreError(QStringLiteral("新中大目标库名必须是 USER 加单位编号和备份年度。"));
        const auto restored = XinZhongDaBackupRestorer::restore(connection, analysis, code, {}, &AppLogger::operation);
        T3RestoreResult result = restoreError(restored.error);
        result.stopped = restored.cancelled;
        result.items.append({database, restored.success, restored.success, restored.error});
        return result;
    };
}

// Use the same registration keys and source columns as the importer's picker.
QString pickerQuery(const QString &platform, const QString &database)
{
    const auto key = T3BackupRestorer::quoteLiteral(database);
    const auto id = T3BackupRestorer::quoteLiteral(database.section('_', 1, 1));
    if (platform == "t3")
        return QStringLiteral("SELECT 'UFData_'+cAcc_Id+'_'+CAST(iYear AS varchar),cAcc_Name FROM UFSystem.dbo.UA_Account "
            "WHERE cAcc_Id=%1 AND HAS_DBACCESS('UFData_'+cAcc_Id+'_'+CAST(iYear AS varchar))=1").arg(id);
    if (platform == "u8")
        return QStringLiteral("SELECT a.cAcc_Id,a.cUnitName FROM UFSystem.dbo.UA_Account a WHERE a.cAcc_Id=%1 "
            "AND EXISTS(SELECT 1 FROM UFSystem.dbo.UA_AccountDatabase m WHERE m.cAcc_Id=a.cAcc_Id AND m.cDatabase=%2) "
            "AND HAS_DBACCESS((SELECT TOP 1 cDatabase FROM UFSystem.dbo.UA_AccountDatabase "
            "WHERE cAcc_Id=a.cAcc_Id ORDER BY iBeginYear))=1").arg(id, key);
    if (platform == "tplus")
        return QStringLiteral("SELECT DsName,cAcc_Name FROM UFTSystem.dbo.EAP_Account WHERE DsName=%1").arg(key);
    if (platform == "kis-pro")
        return QStringLiteral("SELECT FDBName,FAcctName FROM AcctCtl.dbo.t_ad_kdAccount_gl WHERE FDBName=%1").arg(key);
    if (platform == "inspur")
        return QStringLiteral("SELECT LTRIM(RTRIM(gsdbztxx_owner))+','+gsdbztxx_base,gsdbztxx_ztmc "
            "FROM cwmaster.dbo.gsdbztxx WHERE gsdbztxx_base=%1").arg(key);
    if (platform == "qiyou3e")
        return QStringLiteral("SELECT Sjkmc+'||'+Ztmc,Ztmc FROM CF3E_Admin.dbo.Zt_Gl WHERE Sjkmc=%1").arg(key);
    if (platform == "aisino-a6")
        return QStringLiteral("SELECT DBNAME,ACCNAME FROM acc_sys.dbo.accinfo WHERE DBNAME=%1").arg(key);
    if (platform == "xinzhongda")
        return QStringLiteral("SELECT dwdm,dwmc FROM PUBDATA.dbo.unit WHERE dwdm=%1")
            .arg(T3BackupRestorer::quoteLiteral(database.mid(4, database.size() - 8)));
    if (platform == "jinsui")
        return QStringLiteral("SELECT ZHTH+','+ND,ZHTMCH FROM %1.dbo.ZW_ZHT ORDER BY ND")
            .arg(T3BackupRestorer::quoteIdentifier(database));
    return {};
}

class PickerSession
{
public:
    QString name = QUuid::createUuid().toString(QUuid::WithoutBraces);
    QSqlDatabase database = QSqlDatabase::addDatabase("QODBC", name);
    ~PickerSession()
    {
        database.close();
        database = QSqlDatabase();
        QSqlDatabase::removeDatabase(name);
    }
};
}

bool PlatformBackupRestore::canGroupT3Years(const QVector<T3BackupSet> &sets)
{
    if (sets.size() < 2) return false;
    QVector<T3RestoreSelection> selections;
    const auto account = sets.first().databaseName.section('_', 1, 1);
    for (const auto &set : sets) {
        if (set.databaseName.section('_', 1, 1) != account) return false;
        selections.append({set, set.databaseName});
    }
    return T3BackupRestorer::validateCollectionSelections(selections).isEmpty();
}

bool PlatformBackupRestore::supports(const QString &platform)
{
    return QStringList{"t3", "u8", "tplus", "kis-pro", "inspur", "xinzhongda", "jinsui", "qiyou3e", "aisino-a6"}.contains(platform) || sudaPicker(platform);
}

PlatformBackupCatalog PlatformBackupRestore::inspect(const QString &platform, const QString &source,
                                                     const QString &staging, const T3SqlConnection &connection)
{
    PlatformBackupCatalog catalog;
    catalog.platform = platform;
    catalog.instance = connection.server;
    if (platform == "t3") readRegisteredBackup<T3BackupRestorer>(catalog, connection, source, staging);
    else if (platform == "u8") readRegisteredBackup<U8BackupRestorer>(catalog, connection, source, staging, true);
    else if (platform == "tplus") readRegisteredBackup<TPlusBackupRestorer>(catalog, connection, source, staging);
    else if (platform == "kis-pro") readRegisteredBackup<KisProBackupRestorer>(catalog, connection, source, staging);
    else if (platform == "inspur") readRegisteredBackup<InspurBackupRestorer>(catalog, connection, source, staging);
    else if (platform == "xinzhongda") readXinZhongDa(catalog, connection, source);
    else if (platform == "qiyou3e" || platform == "aisino-a6") {
        const bool a6 = platform == "aisino-a6";
        const auto batch = a6 ? BakBackupRestorer::readAisinoA6({connection}, source, staging, {}, &AppLogger::operation)
                              : BakBackupRestorer::readQiyou({connection}, source, staging, {}, &AppLogger::operation);
        catalog.retryAnotherInstance = needsAnotherReader(batch);
        catalog.error = batch.error;
        for (const auto& entry : batch.entries) {
            auto row = describe(entry.analysis.sets.value(0), catalog.entries.size() + 1);
            row["file"] = a6 ? QFileInfo(entry.sourcePath).fileName() : entry.qiyouFileName;
            row["controlDatabase"] = a6 ? "acc_sys" : "CF3E_Admin";
            if (a6 && BakBackupRestorer::isRestorable(entry)) row["accountName"] = entry.a6AccountName();
            row["restorable"] = entry.analysis.success && BakBackupRestorer::isRestorable(entry);
            row["error"] = entry.analysis.error;
            catalog.entries.append(row);
        }
        catalog.restore = [batch, staging, connection](int index, const QString& database) {
            auto selected = batch;
            selected.entries = {batch.entries.at(index)};
            const auto validated = BakBackupRestorer::validateTarget(selected, connection, staging, {}, &AppLogger::operation);
            if (!validated.error.isEmpty()) return restoreError(validated.error);
            return BakBackupRestorer::restore(connection, validated, {{0, database}},
                validated.targetInfo.dataDirectory, validated.targetInfo.logDirectory, {}, &AppLogger::operation);
        };
    }
    else if (platform == "jinsui") {
        const auto analysis = JinsuiBackupRestorer::analyze(source);
        catalog.error = analysis.error;
        if (analysis.success) {
            catalog.entries.append(QJsonObject{{"set", 1}, {"restorable", true},
                {"recommendedDatabase", JinsuiBackupRestorer::recommendedDatabase(analysis)},
                {"accountName", analysis.accountName}, {"accountCode", analysis.accountCode},
                {"years", QJsonArray::fromStringList(analysis.years)}, {"tables", analysis.tables.size()},
                {"rows", double(analysis.rowCount)}, {"sourceVersion", analysis.version},
                {"recoveryMode", "data-reconstruction"},
                {"warning", QStringLiteral("按数据重建表，不含原软件索引、约束、存储过程及空表；不保证可在原软件直接打开。")}});
            catalog.restore = [analysis, connection](int, const QString& database) {
                return JinsuiBackupRestorer::restore(connection, analysis, database, {}, &AppLogger::operation);
            };
        }
    }
    else if (const auto *picker = sudaPicker(platform)) readSuda(catalog, connection, source, staging, *picker);
    return catalog;
}

QJsonArray PlatformBackupRestore::verify(const QString &platform, const T3SqlConnection &connection,
                                        const QString &database, QString *error)
{
    PickerSession session;
    session.database.setConnectOptions("SQL_ATTR_LOGIN_TIMEOUT=10;SQL_ATTR_CONNECTION_TIMEOUT=15");
    session.database.setDatabaseName(T3BackupRestorer::connectionString(connection));
    if (!session.database.open()) {
        *error = session.database.lastError().text();
        return {};
    }
    QSqlQuery query(session.database);
    const auto literal = T3BackupRestorer::quoteLiteral(database);
    if (!query.exec(QStringLiteral("SELECT 1 FROM sys.databases WHERE name=%1 AND state=0 AND HAS_DBACCESS(name)=1").arg(literal))
        || !query.next()) {
        *error = QStringLiteral("目标数据库未确认在线且可连接。");
        return {};
    }
    query.finish();
    const auto *suda = sudaPicker(platform);
    if (suda) {
        QStringList filters;
        for (const auto &pattern : suda->databasePattern.split('|'))
            filters.append("name LIKE " + T3BackupRestorer::quoteLiteral(pattern));
        if (!query.exec(QStringLiteral("SELECT 1 FROM master.dbo.SysDatabases WHERE name=%1 AND (%2)")
                .arg(literal, filters.join(" OR "))) || !query.next()) {
            *error = QStringLiteral("目标库名没有通过该速达版本的账套初筛。");
            return {};
        }
        query.finish();
    }
    const QString sql = suda ? suda->select.arg(T3BackupRestorer::quoteIdentifier(database)) : pickerQuery(platform, database);
    if (sql.isEmpty() || !query.exec(sql)) {
        *error = QStringLiteral("导账工具账套列表查询失败。%1").arg(query.lastError().text());
        return {};
    }
    QJsonArray accounts;
    while (query.next()) {
        const QString id = query.value(0).toString().trimmed();
        const QString name = query.value(1).toString().trimmed();
        if (!id.isEmpty() && !name.isEmpty())
            accounts.append(QJsonObject{{"id", suda ? database + ',' + id : id}, {"name", name}});
    }
    if (query.lastError().isValid() || accounts.isEmpty()) {
        *error = QStringLiteral("该平台的账套列表没有返回可选账套。");
        return {};
    }
    return accounts;
}
