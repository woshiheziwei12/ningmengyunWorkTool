#include "CloudCommands.h"
#include "globaldata.h"
#include "importerhostselector.h"
#include "importpackagehistory.h"
#include "../../LemonWorkToolCli/accountsetservice.h"
#include "../../LemonWorkToolCli/backupservice.h"
#include <QDateTime>
#include <QDir>
#include <QThread>
#include <QUuid>

namespace {
using Server = LocalToolServer;
QJsonObject invalid(const QString &message)
{
    return Server::error("invalid_request", message);
}

QJsonObject serviceResponse(const ServiceResult &result, const QString &env)
{
    if (!result.ok) return Server::error(result.errorCode.toLower(), result.errorMessage, result.details);
    auto data = result.data;
    data["environment"] = env;
    return Server::success(data);
}

QJsonObject runAccounts(const SessionInfo &session, const QJsonObject &request, const QJsonObject &preview)
{
    const auto action = request.value("action").toString();
    if (action != "list" && action != "backup" && action != "delete")
        return invalid(QStringLiteral("无效的账套操作。"));
    const auto env = request.value("environment").toString();
    const AccountSetService service;
    const auto list = service.listAccountSets(session);
    if (!list.ok || action == "list") return serviceResponse(list, env);
    if (!list.data.value("failures").toArray().isEmpty())
        return Server::error("incomplete_list", QStringLiteral("部分套餐的账套清单获取失败，未执行操作。"));

    const auto selection = preview.isEmpty() ? request : preview.value("selection").toObject();
    const auto scope = selection.value("scope").toString();
    if (scope == "last" && selection.value("asId").toInt() <= 0 && selection.value("appAsId").toString().isEmpty())
        return invalid(QStringLiteral("导账结果缺少有效的账套标识。"));
    QJsonArray selected;
    QList<int> ids;
    for (const auto &value : list.data.value("items").toArray()) {
        const auto item = value.toObject();
        const int id = item.value("asId").toInt();
        if (scope == "one" && id != selection.value("asId").toInt()) continue;
        if (scope == "last") {
            if (item.value("serviceId").toInt() != session.serviceId) continue;
            if (selection.contains("appAsId") && selection.value("appAsId") != item.value("appAsId")) continue;
            if (selection.contains("asId") && selection.value("asId") != item.value("asId")) continue;
        }
        if (id <= 0 || ids.contains(id) || item.value("appAsId").toString().isEmpty())
            return Server::error("ambiguous_account", QStringLiteral("账套标识缺失或重复，未执行操作。"));
        selected.append(item);
        ids.append(id);
    }
    if (selected.isEmpty() || (scope != "all" && selected.size() != 1))
        return Server::error("account_not_found", QStringLiteral("未找到符合条件的账套，未执行操作。"));
    if (action == "backup")
        return serviceResponse(BackupService().backupAccountSets(session, ids, request.value("out").toString(),
                                                                3000, 600000, &selected), env);
    if (preview.isEmpty()) {
        QJsonObject data{{"environment",env}, {"userId",session.userId}, {"serviceId",session.serviceId},
            {"selection",selection}, {"items",selected}, {"count",ids.size()}, {"preview",true},
            {"confirm",QUuid::createUuid().toString(QUuid::WithoutBraces)}, {"expiresInSeconds",300}};
        return Server::success(data);
    }
    const auto expected = preview.value("items").toArray();
    if (expected.size() != selected.size())
        return Server::error("selection_changed", QStringLiteral("账套数量已变更，请重新预览。"));
    for (const auto &item : selected)
        if (!expected.contains(item))
            return Server::error("selection_changed", QStringLiteral("账套清单已变更，请重新预览。"));
    return serviceResponse(service.deleteSelected(session, ids, selected), env);
}
}

CloudCommands::CloudCommands(GlobalData *global, LocalToolServer::Handler packages, QObject *parent)
    : QObject(parent), m_global(global), m_packages(std::move(packages))
{
}

void CloudCommands::handle(QJsonObject request, Reply reply)
{
    if (request.value("protocolVersion") != QJsonValue(LocalToolEndpoint::ProtocolVersion))
        return reply(Server::error("unsupported_version", QStringLiteral("接口版本不匹配。")));
    const QString action = request.value("action").toString();
    const bool remove = action == "delete";
    const bool backup = action == "backup";
    QStringList allowed{"action","environment","protocolVersion"};
    if (remove && request.contains("confirm")) allowed << "confirm";
    else if (remove || backup) {
        allowed << "scope" << "asId";
        if (backup) allowed << "out";
        const QString scope = request.value("scope").toString();
        if ((scope != "one" && scope != "all" && scope != "last") || (scope == "one") != request.contains("asId")
            || (scope == "one" && request.value("asId").toInt() <= 0))
            return reply(invalid(QStringLiteral("请选择全部、刚导入或单个有效账套。")));
        if (request.contains("out") && !QDir::isAbsolutePath(request.value("out").toString()))
            return reply(invalid(QStringLiteral("备份目录必须为绝对路径。")));
    } else if (action == "upload") allowed << "input";
    else if (action == "status") allowed << "importId";
    else if (action != "catalog" && action != "list")
        return reply(Server::error("unsupported_action", QStringLiteral("未知云端账套命令。")));
    for (const auto &key : request.keys())
        if (!allowed.contains(key)) return reply(invalid(QStringLiteral("不支持的字段：") + key));
    const auto env = lemoncofighelper::CurrentHttpEnvironment();
    if (request.contains("environment") && request.value("environment") != env)
        return reply(Server::error("environment_mismatch", QStringLiteral("工作台环境与预期不一致。")));
    request["environment"] = env;
    if (!m_global || !m_global->m_bLogin || m_global->m_nUserId <= 0 || m_global->m_strNingMengCookie.isEmpty())
        return reply(Server::error("auth_required", QStringLiteral("请先登录工作助手。")));
    if (property("sessionBusyCloud").toBool())
        return reply(Server::error("busy", QStringLiteral("工作助手正在处理另一条云端账套命令。")));
    setProperty("sessionBusyCloud", true);
    const Reply done = [this, reply](const QJsonObject &result) {
        setProperty("sessionBusyCloud", false);
        reply(result);
    };
    if (action == "list" || remove || backup) {
        if (request.value("scope") == "last") return latestImport(request, done);
        return accounts(request, done);
    }
    return balances(request, done);
}

void CloudCommands::accounts(QJsonObject request, Reply reply)
{
    SessionInfo auth;
    auth.userId = m_global->m_nUserId;
    auth.serviceId = m_global->m_nServiceId;
    auth.authName = m_global->m_strAuthName;
    auth.ningmengCookie = m_global->m_strNingMengCookie;
    auth.jwtToken = m_global->m_userToken.m_strAccessToken;
    QJsonObject preview;
    if (request.contains("confirm")) {
        if (m_preview.isEmpty() || m_preview.value("confirm") != request.value("confirm")
            || m_age.hasExpired(300000) || m_preview.value("userId") != auth.userId
            || m_preview.value("serviceId") != auth.serviceId || m_preview.value("environment") != request.value("environment"))
            return reply(Server::error("invalid_confirmation", QStringLiteral("删除预览已失效或登录信息有变，请重新预览。")));
        preview = m_preview;
        m_preview = {};
        const auto selection = preview.value("selection").toObject();
        if (selection.value("scope") == "last" && latestTask().value("importId") != selection.value("importId"))
            return reply(Server::error("selection_changed", QStringLiteral("最近导账任务已变更，请重新预览。")));
    }
    // The shared CLI services wait for HTTP replies and poll backups. Keep that work off the UI thread.
    const auto result = std::make_shared<QJsonObject>();
    auto *thread = QThread::create([auth, request, preview, result]() {
        *result = runAccounts(auth, request, preview);
    });
    connect(thread, &QThread::finished, this, [this, result, reply]() {
        const auto data = result->value("data").toObject();
        if (data.value("preview").toBool()) {
            m_preview = data;
            m_age.start();
        }
        reply(*result);
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

BalanceImportSession CloudCommands::session() const
{
    BalanceImportSession current;
    current.host = primaryProfessionalImporterHost();
    current.serviceId = m_global->m_nServiceId;
    current.owner = m_global->m_strSN;
    if (current.owner.isEmpty()) current.owner = "user:" + QString::number(m_global->m_nUserId);
    current.token = m_global->m_strNingMengCookie;
    return current;
}

QJsonArray CloudCommands::balanceTasks() const
{
    const auto current = session();
    const auto env = lemoncofighelper::CurrentHttpEnvironment();
    auto records = SubjectBalanceImport::readRecords(SubjectBalanceImport::historyPath());
    for (const auto &record : m_unsaved) records.prepend(record);
    QJsonArray scoped;
    for (const auto &entry : records) {
        const auto record = entry.toObject();
        if (record.value("owner") == current.owner && record.value("serviceId") == current.serviceId
            && record.value("environment") == env && !record.value("importId").toString().isEmpty())
            scoped.append(record);
    }
    return scoped;
}

// Compare submission times, never the order in which old tasks were re-queried.
QJsonObject CloudCommands::latestTask() const
{
    const auto packages = ImportPackageHistory::scopedTasks(lemoncofighelper::CurrentHttpEnvironment(),
        m_global->m_nUserId, m_global->m_nServiceId);
    QJsonObject latest;
    QDateTime newest;
    bool tied = false;
    for (const auto &records : {packages, balanceTasks()}) {
        for (const auto &entry : records) {
            const auto record = entry.toObject();
            const auto time = QDateTime::fromString(record.value(record.contains("uploadTime")
                ? "uploadTime" : "submittedAt").toString(), Qt::ISODateWithMs);
            if (!time.isValid()) continue;
            if (!newest.isValid() || newest < time) {
                newest = time;
                latest = record;
                tied = false;
            } else if (newest == time && record.value("importId") != latest.value("importId")) tied = true;
        }
    }
    const auto age = newest.secsTo(QDateTime::currentDateTime());
    if (tied || age < 0 || age > 3600) return {};
    return latest;
}

void CloudCommands::latestImport(QJsonObject request, Reply reply)
{
    const auto task = latestTask();
    if (task.isEmpty()) return reply(Server::error("import_not_found",
        QStringLiteral("当前环境、账号和套餐下，最近一小时没有唯一的最新导账任务。")));
    const auto id = task.value("importId").toString();
    const Reply resolved = [this, request, reply, id](const QJsonObject &response) mutable {
        if (!response.value("ok").toBool()) return reply(response);
        const auto data = response.value("data").toObject();
        const auto status = data.value("status").toString();
        if (data.value("importId") != id || (status != "succeeded" && status != "partial")
            || latestTask().value("importId") != id)
            return reply(Server::error("import_not_ready", QStringLiteral("最新任务尚未成功导入或任务已变化。"),
                                       {{"importId",id},{"status",status}}));
        const auto result = data.value("result").toObject();
        const auto number = result.value(result.contains("AsId") ? "AsId" : "asId");
        const int asId = number.isString() ? number.toString().toInt() : number.toInt();
        const auto appAsId = data.value("appAsId").toString(result.value("AppAsId").toString(result.value("appAsId").toString()));
        if (asId <= 0 && appAsId.isEmpty())
            return reply(Server::error("account_not_found", QStringLiteral("导账结果未返回账套标识。")));
        if (asId > 0) request["asId"] = asId;
        if (!appAsId.isEmpty()) request["appAsId"] = appAsId;
        request["importId"] = id;
        accounts(request, reply);
    };
    if (task.contains("uploadTime"))
        m_packages({{"protocolVersion",LocalToolEndpoint::ProtocolVersion},{"environment",request.value("environment")},
                    {"action","status"},{"importId",id}}, resolved);
    else queryBalance(task, resolved);
}

void CloudCommands::queryBalance(const QJsonObject &record, Reply reply)
{
    auto current = session();
    QComboBox hosts;
    populateProfessionalImporterHosts(&hosts);
    current.host = record.value("host").toString();
    if (hosts.findData(current.host) < 0)
        return reply(Server::error("importer_unavailable", QStringLiteral("当前环境没有此任务的导账地址。")));
    auto *client = new SubjectBalanceImportClient(this);
    client->setAutoPoll(false);
    connect(client, &SubjectBalanceImportClient::failed, client, [client, reply](const QString &msg, bool) {
        client->deleteLater();
        reply(Server::error("query_failed", msg));
    });
    connect(client, &SubjectBalanceImportClient::outcome, client,
            [client, reply, record](int status, const QString &error, const QString &warnings,
                                    const QString &month, const QString &appAsId) {
        client->deleteLater();
        const QStringList names{"running","succeeded","partial","failed"};
        if (status > 0) {
            auto updated = record;
            updated["status"] = status;
            updated["actualStartMonth"] = month;
            updated["appAsId"] = appAsId;
            SubjectBalanceImport::saveRecord(SubjectBalanceImport::historyPath(), updated);
        }
        reply(Server::success({{"environment",record.value("environment")},{"importId",record.value("importId")},
            {"status",names.value(status)},{"finished",status > 0},{"appAsId",appAsId},
            {"actualStartMonth",month},{"error",error},{"warnings",warnings}}));
    });
    client->query(record.value("importId").toString(), current);
}

void CloudCommands::balances(const QJsonObject &request, Reply reply)
{
    const auto action = request.value("action").toString();
    const auto current = session();
    const auto env = request.value("environment");
    if (action == "status") {
        for (const auto &entry : balanceTasks())
            if (entry.toObject().value("importId") == request.value("importId"))
                return queryBalance(entry.toObject(), reply);
        return reply(Server::error("import_not_found", QStringLiteral("当前环境、账号和套餐没有此余额表任务。")));
    }
    const auto input = request.value("input").toObject();
    BalanceImportInput form;
    if (action == "upload") {
        const QStringList fields{"software","accountName","startMonth","accountingStandard","taxType","importZero","files"};
        for (const auto &key : input.keys())
            if (!fields.contains(key)) return reply(invalid(QStringLiteral("未知上传字段：") + key));
        form.software = input.value("software").toInt(-1);
        form.accountName = input.value("accountName").toString().trimmed();
        const auto month = input.value("startMonth").toString();
        form.startMonth = QDate::fromString(month + "-01", Qt::ISODate);
        if (!form.startMonth.isValid() || form.startMonth.toString("yyyy-MM") != month)
            return reply(invalid(QStringLiteral("startMonth 应为 yyyy-MM 格式的年月。")));
        form.accountingStandard = input.value("accountingStandard").toInt();
        form.taxType = input.value("taxType").toInt();
        if (input.contains("importZero") && !input.value("importZero").isBool())
            return reply(invalid(QStringLiteral("importZero 必须是布尔值。")));
        form.importZero = input.value("importZero").toBool();
        const auto files = input.value("files").toObject();
        if (files.isEmpty()) return reply(invalid(QStringLiteral("缺少 files 附件。")));
        for (auto it = files.begin(); it != files.end(); ++it) {
            const auto path = it.value().toString();
            if (!QDir::isAbsolutePath(path)) return reply(invalid(QStringLiteral("附件需要绝对路径。")));
            form.files.insert(it.key(),path);
        }
    }
    auto *operation = new QObject(this);
    connect(&m_requirements, &BalanceImportRequirements::changed, operation,
            [this, operation, action, current, env, form, reply]() {
        if (m_requirements.loading()) return;
        m_requirements.disconnect(operation);
        operation->deleteLater();
        const auto catalog = m_requirements.catalog();
        if (catalog.isEmpty()) return reply(Server::error("catalog_error", m_requirements.message()));
        QJsonArray items;
        QString name;
        for (const auto &software : catalog) {
            if (software.id == form.software) name = software.name;
            if (action != "catalog") continue;
            QJsonArray files, standards;
            for (const auto &slot : software.files)
                files.append(QJsonObject{{"key",slot.key},{"label",slot.label},{"required",slot.required},
                    {"special",slot.special},{"extensions",QJsonArray::fromStringList(slot.extensions)},{"notes",slot.notes}});
            for (int standard : software.accountingStandards) standards.append(standard);
            items.append(QJsonObject{{"software",software.id},{"name",software.name},{"files",files},
                {"supportsAuxiliaryFiles",software.supportsAuxiliaryFiles},{"accountingStandards",standards},{"notes",software.notes}});
        }
        if (action == "catalog")
            return reply(Server::success({{"environment",env},{"importerAddress",current.host},
                {"items",items},{"message",m_requirements.message()}}));
        const auto error = SubjectBalanceImport::validate(form,current,catalog);
        if (!error.isEmpty()) return reply(invalid(error));
        if (session().serviceId != current.serviceId || session().owner != current.owner)
            return reply(Server::error("auth_required", QStringLiteral("登录账号或套餐已变化。")));
        auto *client = new SubjectBalanceImportClient(this);
        client->setAutoPoll(false);
        connect(client, &SubjectBalanceImportClient::failed, client, [client, reply](const QString &msg, bool uncertain) {
            client->deleteLater();
            reply(Server::error(uncertain ? "upload_state_unknown" : "upload_failed", msg));
        });
        connect(client, &SubjectBalanceImportClient::accepted, client,
                [this, client, reply, env, current, form, name](const QString &id) {
            client->deleteLater();
            const QJsonObject record{{"environment",env},{"owner",current.owner},{"serviceId",current.serviceId},
                {"host",current.host},{"software",form.software},{"softwareName",name},{"accountName",form.accountName},
                {"importId",id},{"status",0},{"submittedAt",QDateTime::currentDateTime().toString(Qt::ISODateWithMs)}};
            const bool saved = SubjectBalanceImport::saveRecord(SubjectBalanceImport::historyPath(),record).isEmpty();
            if (!saved) m_unsaved.append(record);
            reply(Server::success({{"environment",env},{"importId",id},{"status","accepted"},
                {"accountName",form.accountName},{"historySaved",saved},{"importerAddress",current.host}}));
        });
        client->submit(form,current,catalog);
    });
    m_requirements.load(current.host);
}
