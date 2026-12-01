#include "WecomDataOperation.h"
#include "WecomBrowser.h"
#include "WecomDocumentData.h"
#include <QJsonArray>
#include <QElapsedTimer>
#include <QPointer>
#include <QSet>
#include <QTimer>
#include <QUrlQuery>

namespace {
bool onlyKeys(const QJsonObject &object, const QStringList &allowed)
{
    for (const auto &key : object.keys()) if (!allowed.contains(key)) return false;
    return true;
}
bool validId(const QJsonValue &value)
{
    const auto id = value.toString();
    return !id.isEmpty() && id.size() <= 128 && id.trimmed() == id;
}
QJsonObject failure(const QString &code, const QString &message)
{
    return {{"ok",false},{"code",code},{"message",message}};
}

class Operation final : public QObject
{
public:
    Operation(WecomBrowser *browser, const QJsonObject &request, WecomData::Reply reply)
        : QObject(browser), writer(browser), active(browser), input(request), done(std::move(reply)),
          url(request.value("url").toString()) {}
    void start()
    {
        QTimer::singleShot(60000, this, [this] {
            finish(failure(writeIssued ? "write_state_unknown" : "document_unavailable",
                writeIssued ? QStringLiteral("未能核实服务器保存结果，请读取目标字段后再操作。")
                            : lastStatus + QStringLiteral(" 请用在线读写检查账号登录及访问权限。")));
        });
        open();
    }
private:
    void open()
    {
        loaded = false;
        active->setDataRendering(true);
        connect(active, &WecomBrowser::browserError, this, [this](const QString &message) {
            if (verifier && retryReadback()) return;
            finish(failure(writeIssued ? "write_state_unknown" : "document_unavailable", message));
        });
        connect(active, &WecomBrowser::navigationFinished, this, [this](bool ok) {
            if (ok && !loaded) { loaded = true; poll(); }
        });
        connect(active, &WecomBrowser::documentDomLoaded, this, [this] {
            if (!loaded) { loaded = true; poll(); }
        });
        active->navigate(url);
    }
    void poll()
    {
        if (!done || inFlight || retryScheduled) return;
        QJsonObject request = input;
        if (verifier) {
            request["action"] = "verify";
            request["minRevision"] = minimumRevision;
        }
        const bool sendingWrite = request.value("action") == QJsonValue("write");
        if (sendingWrite) writeIssued = true;
        inFlight = true;
        const QPointer<Operation> guard(this);
        active->runDataRequest(request, [guard, sendingWrite](const QJsonObject &response, const QString &error) {
            if (!guard || !guard->done) return;
            guard->inFlight = false;
            if (!error.isEmpty()) {
                guard->finish(failure(guard->writeIssued ? "write_state_unknown" : "adapter_error", error)); return;
            }
            const auto code = response.value("code").toString();
            if (code == "permission_pending") {
                guard->writeIssued = false;
                if (!guard->permissionWait.isValid()) guard->permissionWait.start();
                if (guard->permissionWait.elapsed() < 15000) {
                    QTimer::singleShot(300, guard, [guard] { if (guard) guard->poll(); });
                } else {
                    guard->finish(failure("access_denied", QStringLiteral("企微未授予当前会话此文档的编辑权限。")));
                }
                return;
            }
            if (code == "not_ready") {
                guard->lastStatus = response.value("message").toString(QStringLiteral("等待企业微信页面初始化。"));
                // The adapter checks identity and readiness before it can issue an edit.
                if (sendingWrite) guard->writeIssued = false;
                QTimer::singleShot(250, guard, [guard] { if (guard) guard->poll(); }); return;
            }
            if (guard->verifier && (code == "verification_failed" || code == "record_not_loaded" || code == "record_not_in_view")) {
                // An initial snapshot can precede the live collaboration deltas.
                if (!guard->catchUp.isValid()) guard->catchUp.start();
                if (guard->catchUp.elapsed() < 15000) {
                    QTimer::singleShot(400, guard, [guard] { if (guard) guard->poll(); }); return;
                }
            }
            if (!response.value("ok").toBool()) { guard->finish(response); return; }
            if (!sendingWrite) {
                auto result = response;
                if (guard->verifier) result["changed"] = guard->changed;
                guard->finish(result); return;
            }
            guard->changed = response.value("changed").toInt();
            guard->minimumRevision = response.value("revision").toDouble() + (guard->changed ? 1 : 0);
            // Keep the writer alive so its collaboration channel can flush. Independently load
            // the same target in another controller; retries only read and never replay edits.
            QObject::disconnect(guard->writer, nullptr, guard, nullptr);
            guard->syncWait.start();
            guard->waitForSync();
        });
    }
    void waitForSync()
    {
        if (!done) return;
        const QPointer<Operation> guard(this);
        writer->runDataRequest({{"url",input.value("url")},{"action","sync"}}, [guard](const QJsonObject &state, const QString &) {
            if (!guard || !guard->done) return;
            if (state.value("revision").toDouble(-1) < guard->minimumRevision && guard->syncWait.elapsed() < 12000) {
                QTimer::singleShot(400, guard, [guard] { if (guard) guard->waitForSync(); }); return;
            }
            guard->verifier = guard->writer->createVerificationBrowser();
            guard->active = guard->verifier;
            guard->open();
        });
    }
    bool retryReadback()
    {
        if (retryScheduled) return true;
        if (!done || ++readbacks >= 5) return false;
        retryScheduled = true;
        QTimer::singleShot(1500, this, [this] {
            if (!done) return;
            retryScheduled = false;
            loaded = false;
            active->navigate(url);
        });
        return true;
    }
    void finish(const QJsonObject &result)
    {
        if (!done) return;
        auto reply = std::move(done);
        done = {};
        writer->setDataRendering(false);
        if (verifier) verifier->deleteLater();
        deleteLater();
        reply(result);
    }
    WecomBrowser *writer;
    WecomBrowser *active;
    QPointer<WecomBrowser> verifier;
    QJsonObject input;
    WecomData::Reply done;
    QUrl url;
    QString lastStatus = QStringLiteral("等待企业微信页面完成导航。");
    QElapsedTimer permissionWait;
    QElapsedTimer syncWait, catchUp;
    double minimumRevision = 0;
    int changed = 0, readbacks = 0;
    bool writeIssued = false, inFlight = false, loaded = false, retryScheduled = false;
};
}

QString WecomData::validate(const QJsonObject &r)
{
    const QUrl url(r.value("url").toString(), QUrl::StrictMode);
    if (!WecomDocument::isEditorUrl(url) || url.host() != "doc.weixin.qq.com" || !url.path().startsWith("/smartsheet/"))
        return QStringLiteral("此记录接口需要完整的企业微信智能表格链接。");
    const QString action = r.value("action").toString();
    QStringList keys{"url","action","minRevision"};
    if (r.contains("minRevision") && r.value("minRevision").toInt(-1) < 0)
        return QStringLiteral("minRevision 须为非负整数。");
    if (action == "read") {
        keys << "recordIds" << "fieldIds" << "offset" << "limit";
        for (const auto &key : {"recordIds","fieldIds"}) {
            if (!r.contains(key)) continue;
            if (!r.value(key).isArray() || r.value(key).toArray().size() > 200)
                return QStringLiteral("recordIds 和 fieldIds 须为最多 200 项的 ID 数组。");
            for (const auto &id : r.value(key).toArray()) if (!validId(id)) return QStringLiteral("读取目标 ID 无效。");
        }
        if ((r.contains("limit") && (r["limit"].toInt() < 1 || r["limit"].toInt() > 200)) ||
            (r.contains("offset") && r["offset"].toInt(-1) < 0) ||
            (r.contains("recordIds") && (r.contains("offset") || r.contains("limit"))))
            return QStringLiteral("按记录 ID 或按 offset、limit 分页读取，limit 为 1 至 200。");
    } else if (action == "write") {
        keys << "changes";
        const auto changes = r.value("changes").toArray();
        if (changes.isEmpty() || changes.size() > 1000) return QStringLiteral("changes 须包含 1 至 1000 项修改。");
        QSet<QPair<QString,QString>> targets;
        for (const auto &item : changes) {
            const auto c = item.toObject();
            const auto key = qMakePair(c.value("recordId").toString(),c.value("fieldId").toString());
            if (!validId(c.value("recordId")) || !validId(c.value("fieldId")) || targets.contains(key) ||
                !onlyKeys(c, {"recordId","fieldId","text","value","expected"}) ||
                c.contains("text") == c.contains("value") || (c.contains("text") && !c.value("text").isString()))
                return QStringLiteral("每项需指定唯一的 recordId 和 fieldId，及 text 或 value，可选 expected 原值。");
            targets.insert(key);
        }
    } else if (action != "schema") return QStringLiteral("action 支持 schema、read 和 write。");
    return onlyKeys(r, keys) ? QString() : QStringLiteral("请求包含不支持的字段。");
}

void WecomData::run(WecomBrowser *browser, const QJsonObject &request, Reply reply)
{
    const auto error = validate(request);
    if (!error.isEmpty()) { reply(failure("invalid_request", error)); return; }
    (new Operation(browser, request, std::move(reply)))->start();
}
