#include "BakLocalCommands.h"
#include "LocalSqlInstances.h"
#include "LocalToolEndpoint.h"
#include "RestorePreferences.h"
#include "SqlRestoreRouting.h"
#include "logger.h"
#include <QDir>
#include <QJsonArray>
#include <QThread>
#include <QUuid>
#include <QVariant>
#include <algorithm>
#include <memory>

namespace {
constexpr int RetainedJobs = 16;

// IDs belong to the current workbench and never expose staged file paths.
QString newId()
{
    return QUuid::createUuid().toString(QUuid::WithoutBraces);
}

// Lists rows as inspected, including unreadable and unsupported backups.
QJsonArray describeCatalog(const BakBackupBatch &catalog)
{
    QJsonArray rows;
    for (int index = 0; index < catalog.entries.size(); ++index) {
        const auto &entry = catalog.entries.at(index);
        const T3BackupSet set = entry.analysis.sets.value(0);
        rows.append(QJsonObject{{"set", index + 1}, {"position", set.position}, {"backupSetId", set.backupSetId},
            {"input", QDir::toNativeSeparators(entry.sourcePath)}, {"database", set.databaseName}, {"backupDate", set.backupDate},
            {"backupType", entry.backupType}, {"backupTypeDescription", entry.backupTypeDescription},
            {"sourceVersion", BakBackupRestorer::sourceVersionText(entry)}, {"databaseVersion", set.databaseVersion},
            {"compatibilityLevel", entry.compatibilityLevel}, {"restorable", !entry.compatibleInstances.isEmpty()},
            {"recommendedInstance", entry.compatibleInstances.value(0)},
            {"compatibleInstances", QJsonArray::fromStringList(entry.compatibleInstances)},
            {"error", entry.compatibleInstances.isEmpty() ? entry.analysis.error : QString()}});
    }
    return rows;
}

// Exposes discovered local instances without implying they have been selected.
QJsonArray describeInstances(const QStringList &instances)
{
    QJsonArray result;
    for (const auto &instance : instances)
        result.append(QJsonObject{{"instance", instance}, {"version", LocalSqlInstances::cachedVersion(instance)}});
    return result;
}
}

BakLocalCommands::BakLocalCommands(QObject *parent)
    : QObject(parent), m_discover(LocalSqlInstances::discover), m_open(DatabaseCleaner::openLocalSession) {}

void BakLocalCommands::setBusy(bool busy)
{
    m_busy = busy;
    setProperty("sessionBusyBakCli", busy);
    if (busyChanged) busyChanged(busy);
}

void BakLocalCommands::dispatch(const QJsonObject &request, LocalToolServer::Reply reply)
{
    if (request.value("protocolVersion") != QJsonValue(LocalToolEndpoint::ProtocolVersion)) {
        reply(LocalToolServer::error("unsupported_version", QStringLiteral("本机接口版本不匹配。")));
        return;
    }

    const QString action = request.value("action").toString();
    const QStringList common{"action", "protocolVersion"};
    QStringList allowed = common;
    if (action == "inspect") allowed << "input" << "stagingDirectory" << "platform" << "instance";
    else if (action == "restore") allowed << "catalogId" << "set" << "instance" << "database" << "allYears";
    else if (action == "status" || action == "cleanup_status") allowed << "jobId";
    else if (action == "cleanup_apply") allowed << "confirm";
    else if (action == "cleanup_preview") allowed = common;
    else {
        reply(LocalToolServer::error("unsupported_action", QStringLiteral("本机数据库接口不支持该操作。")));
        return;
    }
    for (const auto &key : request.keys()) {
        if (!allowed.contains(key)) {
            reply(LocalToolServer::error("invalid_request", QStringLiteral("请求包含不支持的字段。")));
            return;
        }
    }

    if (action == "cleanup_status") {
        if (m_cleanupJob.isEmpty() || (request.contains("jobId") && request.value("jobId") != m_cleanupJob.value("jobId")))
            return reply(LocalToolServer::error("cleanup_job_not_found", QStringLiteral("没有对应的本地清库任务。")));
        return reply(LocalToolServer::success(m_cleanupJob));
    }
    if (action == "status") {
        const auto jobId = request.value("jobId");
        if (!m_jobs.isEmpty() && jobId.isUndefined()) {
            reply(LocalToolServer::success(m_jobs.last()));
            return;
        }
        for (const auto &job : m_jobs) {
            if (job.value("jobId") != jobId) continue;
            reply(LocalToolServer::success(job));
            return;
        }
        reply(LocalToolServer::error("restore_job_not_found", QStringLiteral("当前工作台没有对应的 BAK 恢复任务。")));
        return;
    }
    if (m_busy) {
        reply(LocalToolServer::error("busy", QStringLiteral("工作助手正在处理本地数据库任务，请稍后重试。")));
        return;
    }
    if (action == "cleanup_preview" || action == "cleanup_apply")
        return cleanup(action == "cleanup_apply", request.value("confirm").toString(), std::move(reply));
    if (action == "inspect") inspect(request, std::move(reply));
    else restore(request, std::move(reply));
}

void BakLocalCommands::inspect(const QJsonObject &request, LocalToolServer::Reply reply)
{
    const QString input = request.value("input").toString();
    const QString requestedPlatform = request.value("platform").toString("bak");
    const QString platform = requestedPlatform == "t6" ? QStringLiteral("t3")
        : requestedPlatform == "a6" ? QStringLiteral("aisino-a6") : requestedPlatform;
    const QString staging = request.contains("stagingDirectory")
        ? request.value("stagingDirectory").toString() : RestorePreferences::stagingDirectory();
    if (!QDir::isAbsolutePath(input) || (request.contains("stagingDirectory") && !QDir::isAbsolutePath(staging))) {
        reply(LocalToolServer::error("invalid_request", QStringLiteral("备份和暂存目录应使用绝对路径。")));
        return;
    }
    const bool generic = platform == "bak";
    const QString requestedInstance = request.value("instance").toString();
    if ((!generic && !PlatformBackupRestore::supports(platform))
        || (generic && request.contains("instance"))) {
        reply(LocalToolServer::error("invalid_platform",
            QStringLiteral("请选择受支持的备份恢复链路。通用 BAK 在 restore 时指定实例。")));
        return;
    }
    if (request.contains("instance") && !LocalSqlInstances::isLocalEndpoint(requestedInstance)) {
        reply(LocalToolServer::error("invalid_sql_instance", QStringLiteral("请指定本机 SQL Server 实例。")));
        return;
    }

    setBusy(true);
    const auto batch = std::make_shared<BakBackupBatch>();
    const auto platformCatalog = std::make_shared<PlatformBackupCatalog>();
    const auto instances = std::make_shared<QStringList>();
    auto *worker = QThread::create([batch, platformCatalog, instances, input, staging, platform, generic, requestedInstance]() {
        try {
            *instances = LocalSqlInstances::discover();
            const auto drivers = T3BackupRestorer::availableDrivers();
            if (drivers.isEmpty()) {
                batch->error = QStringLiteral("未安装可用的 32 位 SQL Server ODBC 驱动。");
                return;
            }
            QVector<T3SqlConnection> candidates;
            for (const auto &instance : *instances) {
                if (!requestedInstance.isEmpty() && requestedInstance.compare(instance, Qt::CaseInsensitive) != 0) continue;
                T3SqlConnection connection;
                connection.server = requestedInstance.isEmpty() ? instance : requestedInstance;
                connection.driver = drivers.first();
                candidates.append(connection);
            }
            if (generic) {
                *batch = BakBackupRestorer::read(candidates, input, staging, {}, &AppLogger::operation);
                return;
            }
            if (candidates.isEmpty()) return;
            if (platform == "jinsui" || platform == "xinzhongda") {
                const auto match = SqlRestoreRouting::matchLogical(candidates);
                if (!match.error.isEmpty()) { batch->error = match.error; return; }
                auto connection = candidates.first();
                connection.server = match.endpoint;
                *platformCatalog = PlatformBackupRestore::inspect(platform, input, staging, connection);
                return;
            }
            // Retry an unreadable header or incompatible engine only during
            // inspection. A submitted restore always stays on its bound target.
            for (const auto& connection : candidates) {
                auto inspected = PlatformBackupRestore::inspect(platform, input, staging, connection);
                const bool usable = inspected.error.isEmpty() && std::any_of(inspected.entries.constBegin(),
                    inspected.entries.constEnd(), [](const QJsonValue& row) { return row.toObject().value("restorable").toBool(); });
                const bool done = usable || !inspected.retryAnotherInstance;
                if (done || platformCatalog->instance.isEmpty()
                    || (platformCatalog->entries.isEmpty() && !inspected.entries.isEmpty()))
                    *platformCatalog = std::move(inspected);
                if (done) break;
            }
        } catch (...) {
            batch->error = QStringLiteral("读取 BAK 时发生异常，请检查备份文件和本机 SQL Server。");
        }
    });
    connect(worker, &QThread::finished, this, [this, batch, platformCatalog, instances, staging, platform, generic, reply]() {
        setBusy(false);
        QString defaultInstance = generic ? instances->value(0) : platformCatalog->instance;
        if (generic && batch->entries.size() == 1 && !batch->entries.first().compatibleInstances.isEmpty())
            defaultInstance = batch->entries.first().compatibleInstances.first();
        QJsonObject details{{"platform", platform}, {"defaultInstance", defaultInstance},
            {"readerInstance", generic ? batch->readerServer : platformCatalog->instance},
            {"localInstances", describeInstances(*instances)},
            {"entries", generic ? describeCatalog(*batch) : platformCatalog->entries}};
        if (!generic && batch->error.isEmpty() && platformCatalog->instance.isEmpty()) {
            reply(LocalToolServer::error("invalid_sql_instance", QStringLiteral("未找到可用的本机实例，请检查安装或指定的实例名称。"), details));
            return;
        }
        const QString error = batch->error.isEmpty() ? platformCatalog->error : batch->error;
        if (!error.isEmpty() || details.value("entries").toArray().isEmpty()) {
            reply(LocalToolServer::error("bak_inspect_failed",
                error.isEmpty() ? QStringLiteral("没有可列出的备份集。") : error, details));
            return;
        }
        m_catalog = std::move(*batch);
        m_platformCatalog = std::move(*platformCatalog);
        m_catalogId = newId();
        m_stagingDirectory = staging;
        details["catalogId"] = m_catalogId;
        if (m_platformCatalog.restoreYears) details["canRestoreAllYears"] = true;
        reply(LocalToolServer::success(details));
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void BakLocalCommands::restore(const QJsonObject &request, LocalToolServer::Reply reply)
{
    if (m_catalogId.isEmpty() || request.value("catalogId").toString() != m_catalogId) {
        reply(LocalToolServer::error("bak_catalog_not_found", QStringLiteral("备份清单已过期，请重新执行 bak inspect。")));
        return;
    }
    const int set = request.value("set").toInt();
    const bool generic = m_platformCatalog.platform.isEmpty();
    const QString platform = generic ? QString("bak") : m_platformCatalog.platform;
    const int count = generic ? m_catalog.entries.size() : m_platformCatalog.entries.size();
    if (set < 1 || set > count) {
        reply(LocalToolServer::error("invalid_backup_set", QStringLiteral("请选择备份清单中的 set 编号。")));
        return;
    }
    const auto row = generic ? QJsonObject{} : m_platformCatalog.entries.at(set - 1).toObject();
    const auto entry = generic ? m_catalog.entries.at(set - 1) : BakBackupEntry{};
    if (generic ? !BakBackupRestorer::isRestorable(entry) : !row.value("restorable").toBool()) {
        const QString error = generic ? entry.analysis.error : row.value("error").toString();
        reply(LocalToolServer::error("invalid_backup_set",
            error.isEmpty() ? QStringLiteral("此备份集不支持单独恢复，请选择清单中标记为可恢复的项目。") : error));
        return;
    }
    const QString instance = request.value("instance").toString();
    if (!LocalSqlInstances::isLocalEndpoint(instance)) {
        reply(LocalToolServer::error("invalid_sql_instance", QStringLiteral("请指定本机 SQL Server 实例。")));
        return;
    }
    if (!generic && instance.compare(m_platformCatalog.instance, Qt::CaseInsensitive) != 0) {
        reply(LocalToolServer::error("instance_mismatch", QStringLiteral("平台备份须在读取清单的本机实例上恢复。请按目标实例重新读取。")));
        return;
    }
    const QString database = request.value("database").toString();
    if (database.trimmed().isEmpty()) {
        reply(LocalToolServer::error("invalid_request", QStringLiteral("请指定新数据库名。")));
        return;
    }

    BakBackupBatch selected;
    if (generic) selected.entries.append(entry);
    const auto platformRestore = m_platformCatalog.restore;
    const bool allYears = request.value("allYears").toBool();
    if (request.contains("allYears") && (!allYears || !m_platformCatalog.restoreYears
        || set != 1 || database != row.value("database").toString())) {
        return reply(LocalToolServer::error("invalid_backup_set",QStringLiteral("仅同一 T3/T6 账套的不同年度可按原库名整体恢复。")));
    }
    const auto restoreYears = m_platformCatalog.restoreYears;
    const QString staging = m_stagingDirectory;
    m_jobs.append(QJsonObject{{"jobId", newId()}, {"catalogId", m_catalogId}, {"set", set},
        {"instance", instance}, {"database", database}, {"platform", platform}, {"status", "running"}, {"finished", false}});
    if (allYears) m_jobs.last()["allYears"] = true;
    if (m_jobs.size() > RetainedJobs) m_jobs.removeFirst();
    setBusy(true);
    const auto result = std::make_shared<T3RestoreResult>();
    const auto accounts = std::make_shared<QJsonArray>();
    auto *worker = QThread::create([selected, result, accounts, staging, instance, database, platformRestore, platform, set, allYears, restoreYears]() {
        try {
            const auto instances = LocalSqlInstances::discover();
            const auto drivers = T3BackupRestorer::availableDrivers();
            if (!instances.contains(instance, Qt::CaseInsensitive) || drivers.isEmpty()) {
                result->error = QStringLiteral("找不到指定的本机实例或没有可用的 32 位 ODBC 驱动。");
                return;
            }
            T3SqlConnection connection;
            connection.server = instance;
            connection.driver = drivers.first();
            if (platformRestore) {
                *result = allYears ? restoreYears() : platformRestore(set - 1, database);
                if (result->error.isEmpty() && !result->stopped && !result->items.isEmpty()
                    && std::all_of(result->items.cbegin(), result->items.cend(), [](const auto &item) { return item.success; })) {
                    const auto registration = result->items.first().sudaRegistration;
                    if (registration.isEmpty()) {
                        *accounts = PlatformBackupRestore::verify(platform, connection, database, &result->error);
                        if (allYears && result->error.isEmpty()) {
                            for (const auto &item : result->items) {
                                bool found = false;
                                for (const auto &entry : *accounts)
                                    if (entry.toObject().value("id").toString().compare(item.database, Qt::CaseInsensitive) == 0)
                                        found = true;
                                if (!found) {
                                    result->error = QStringLiteral("年度库已恢复，账套列表未找到 %1。").arg(item.database);
                                    break;
                                }
                            }
                        }
                    }
                    else if (registration.value("registered").toBool())
                        accounts->append(QJsonObject{{"id",registration.value("controlDatabase").toString() + ',' + registration.value("accountKey").toString()},
                            {"name",registration.value("company")}});
                }
                return;
            }
            const auto validated = BakBackupRestorer::validateTarget(selected, connection, staging, {}, &AppLogger::operation);
            const auto &backup = validated.entries.first();
            if (!validated.error.isEmpty() || !backup.analysis.success) {
                result->error = validated.error.isEmpty() ? backup.analysis.error : validated.error;
                return;
            }
            const auto &server = backup.analysis.server;
            *result = BakBackupRestorer::restore(connection, validated, {{0, database}},
                server.dataDirectory, server.logDirectory, {}, &AppLogger::operation);
        } catch (...) {
            result->error = QStringLiteral("恢复 BAK 时发生异常，请在指定实例核对目标库状态。");
        }
    });
    connect(worker, &QThread::finished, this, [this, result, accounts, generic, platform]() {
        QJsonArray items;
        for (const auto &item : result->items) {
            QJsonObject row{{"database", item.database}, {"databaseRestored", item.databaseRestored},
                {"success", item.success}, {"error", item.error}};
            if (!item.sudaRegistration.isEmpty()) row["sudaRegistration"] = item.sudaRegistration;
            items.append(row);
        }
        const bool success = result->error.isEmpty() && !result->stopped
            && !result->items.isEmpty()
            && std::all_of(result->items.cbegin(), result->items.cend(), [](const auto &item) { return item.success; })
            && (generic || !accounts->isEmpty());
        auto &job = m_jobs.last();
        job["finished"] = true;
        job["status"] = success ? "succeeded" : "failed";
        job["error"] = result->error;
        job["items"] = items;
        if (!generic) {
            job[platform == "jinsui" ? "dataRestoreVerified" : "accountPickerVerified"] = !accounts->isEmpty() && success;
            job["accounts"] = *accounts;
        }
        setBusy(false);
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
    reply(LocalToolServer::success(m_jobs.last()));
}

namespace {
using Catalogs = QVector<DatabaseCleaner::Catalog>;

QJsonObject describeCleanup(const Catalogs &catalogs)
{
    int count = 0, skipped = 0;
    QJsonArray instances;
    for (const auto &catalog : catalogs) {
        QJsonArray databases;
        if (!catalog.error.isEmpty()) ++skipped;
        for (const auto &db : catalog.databases) {
            databases.append(QJsonObject{{"name",db.name},{"state",db.state},{"snapshot",db.sourceId != 0}});
            ++count;
        }
        instances.append(QJsonObject{{"instance",catalog.localInstance},{"server",catalog.server},
            {"databases",databases},{"error",catalog.error}});
    }
    return {{"instances",instances},{"count",count},{"skipped",skipped},
        {"warning",QStringLiteral("仅清理列出的本机非系统数据库和快照。会断开连接、回滚未提交事务，永久删除无法撤销。")}};
}

QJsonObject executeCleanup(const Catalogs &plan, const Catalogs &current, const DatabaseCleaner::OpenLocal &open)
{
    // Recheck every instance before the first drop. removeSelected also verifies
    // each database on the very connection that performs the operation.
    bool matches = !plan.isEmpty() && plan.size() == current.size();
    for (int i = 0; matches && i < plan.size(); ++i) {
        const auto &before = plan.at(i);
        const auto &now = current.at(i);
        matches = before.error.isEmpty() ? DatabaseCleaner::sameCatalog(before, now)
            : before.localInstance == now.localInstance && !now.error.isEmpty();
    }
    if (!matches)
        return {{"status","failed"},{"error",QStringLiteral("实例或数据库清单已变化，未执行删除，请重新预览。")},{"deleted",0}};

    QJsonArray instances;
    int deleted = 0, skipped = 0;
    bool complete = true;
    for (const auto &catalog : plan) {
        const auto endpoint = catalog.localInstance;
        QJsonObject row{{"instance",endpoint},{"server",catalog.server}};
        if (!catalog.error.isEmpty()) {
            ++skipped;
            row["error"] = catalog.error;
        } else if (!catalog.databases.isEmpty()) {
            DatabaseCleaner::Result result;
            try {
                auto session = open(endpoint);
                if (session) result = DatabaseCleaner::removeSelected(*session,catalog);
                else result.error = QStringLiteral("无法建立清理连接。");
            } catch (...) { result.error = QStringLiteral("清理时发生异常，请复核实例状态。"); }
            QJsonArray items;
            for (const auto &item : result.items) {
                items.append(QJsonObject{{"database",item.name},{"success",item.success},{"error",item.error}});
                if (item.success) ++deleted;
                else complete = false;
            }
            row["items"] = items;
            row["remaining"] = QJsonArray::fromStringList(result.remaining);
            row["error"] = result.error;
            if (result.stopped || !result.error.isEmpty() || !result.remaining.isEmpty()
                || items.size() != catalog.databases.size()) complete = false;
        }
        instances.append(row);
    }
    const bool success = complete && !skipped;
    return {{"instances",instances},{"status",success ? "succeeded" : "partial"},{"deleted",deleted},{"skipped",skipped},
        {"error",success ? QString() : QStringLiteral("存在跳过、删除失败、剩余数据库或未能复核的实例，请查看逐项结果。")}};
}
}

void BakLocalCommands::cleanup(bool execute, const QString &token, LocalToolServer::Reply reply)
{
    if (execute && (token.isEmpty() || token != m_confirmation || m_cleanupPlan.isEmpty()
                    || !m_previewAge.isValid() || m_previewAge.hasExpired(300000)))
        return reply(LocalToolServer::error("invalid_confirmation",QStringLiteral("请先预览本机清库范围，确认码五分钟内仅可使用一次。")));

    m_confirmation.clear();
    const auto plan = std::move(m_cleanupPlan);
    m_cleanupPlan.clear();
    setBusy(true);
    const auto catalogs = std::make_shared<Catalogs>();
    const auto result = std::make_shared<QJsonObject>();
    auto *worker = QThread::create([discover=m_discover, open=m_open, execute, plan, catalogs, result]() {
        try {
            *catalogs = DatabaseCleaner::scanLocal(discover(),open);
            *result = execute ? executeCleanup(plan,*catalogs,open) : describeCleanup(*catalogs);
        } catch (...) {
            *result = {{"status","failed"},{"error",QStringLiteral("处理本地实例时发生异常，请重新核对数据库清单。")}};
        }
    });
    connect(worker,&QThread::finished,this,[this,execute,reply,catalogs,result]() {
        setBusy(false);
        if (execute) {
            (*result)["jobId"] = m_cleanupJob.value("jobId");
            (*result)["finished"] = true;
            m_cleanupJob = *result;
            return;
        }
        if (catalogs->isEmpty() || result->contains("error"))
            return reply(LocalToolServer::error("cleanup_scan_failed",result->value("error").toString(
                QStringLiteral("未发现本地 SQL Server 实例。"))));
        (*result)["preview"] = true;
        if (result->value("count").toInt() > 0) {
            m_cleanupPlan = std::move(*catalogs);
            m_confirmation = newId();
            m_previewAge.start();
            (*result)["confirm"] = m_confirmation;
            (*result)["expiresInSeconds"] = 300;
        } else if (result->value("skipped").toInt() > 0)
            return reply(LocalToolServer::error("cleanup_scan_failed",QStringLiteral("部分实例无法读取，无法确认本机已清空。"),*result));
        reply(LocalToolServer::success(*result));
    });
    connect(worker,&QThread::finished,worker,&QObject::deleteLater);
    if (execute) m_cleanupJob = {{"jobId",newId()},{"finished",false},{"status","running"}};
    worker->start();
    if (execute) reply(LocalToolServer::success(m_cleanupJob));
}
