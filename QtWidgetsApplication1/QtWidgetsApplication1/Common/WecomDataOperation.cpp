#include "WecomDataOperation.h"
#include "WecomBrowser.h"
#include "WecomDocumentData.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QElapsedTimer>
#include <QPointer>
#include <QSet>
#include <QTimer>
#include <QUrlQuery>
#include <QUuid>
#include <QDebug>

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
        elapsed.start();
        qInfo().noquote() << "[WecomData] start trace=" << trace << "action=" << input.value("action").toString()
            << "browser=" << writer->diagnosticId()
            << "document=" << url.path().section('/', -1) << "tab=" << QUrlQuery(url).queryItemValue("tab")
            << "view=" << QUrlQuery(url).queryItemValue("viewId");
        QTimer::singleShot(60000, this, [this] {
            finish(failure(writeIssued ? "write_state_unknown" : "document_unavailable",
                writeIssued ? QStringLiteral("未能核实服务器保存结果，请读取目标字段后再操作。")
                            : lastStatus + QStringLiteral(" 请用在线读写检查页面；登录失效时重新扫码，无权限时申请访问。")));
        });
        open();
    }
private:
    void setPhase(const QString &next)
    {
        const auto now = elapsed.elapsed();
        if (!phase.isEmpty()) timings[phase] = timings.value(phase).toDouble() + double(now - phaseStarted);
        phase = next;
        phaseStarted = now;
    }
    void navigate()
    {
        reusableUrl.clear();
        if (!verifier) pageReused = false;
        loaded = false;
        setPhase(verifier ? "verificationMs" : "navigationMs");
        active->navigate(url);
    }
    void open()
    {
        qInfo().noquote() << "[WecomData] open trace=" << trace << "browser=" << active->diagnosticId() << "verify=" << bool(verifier);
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
        reusableUrl = verifier ? QUrl() : active->reusableDocumentUrl(url);
        if (!reusableUrl.isEmpty()) {
            // Probe without mutation. A changed view, expired session or offline
            // collaboration channel falls back to navigation before any write.
            loaded = true;
            const auto action = input.value("action").toString();
            if (action == "read" || action == "schema") {
                // The read adapter checks identity, online state and revision before returning cells.
                // A safe read can therefore do the readiness check and query in one round trip.
                reuseReadPending = true;
                poll();
                return;
            }
            inFlight = true;
            setPhase("probeMs");
            const QPointer<Operation> guard(this);
            QJsonObject probe{{"url", reusableUrl.toString()}, {"action", "sync"}};
            if (input.contains("minRevision")) probe["minRevision"] = input.value("minRevision");
            active->runDataRequest(probe, [guard](const QJsonObject &state, const QString &error) {
                if (!guard || !guard->done) return;
                guard->inFlight = false;
                if (error.isEmpty() && state.value("ok").toBool()) {
                    guard->pageReused = true;
                    qInfo().noquote() << "[WecomData] reuse trace=" << guard->trace << "revision=" << state.value("revision").toDouble();
                    guard->poll();
                } else {
                    qInfo().noquote() << "[WecomData] reuse-miss trace=" << guard->trace << "stage=" << state.value("stage").toString();
                    guard->navigate();
                }
            });
            return;
        }
        navigate();
    }
    void poll()
    {
        if (!done || inFlight || retryScheduled) return;
        QJsonObject request = input;
        if (!reusableUrl.isEmpty()) request["url"] = reusableUrl.toString();
        if (verifier) {
            request["url"] = url.toString();
            request["action"] = "verify";
            request["minRevision"] = minimumRevision;
        }
        const bool sendingWrite = request.value("action") == QJsonValue("write");
        if (sendingWrite) writeIssued = true;
        inFlight = true;
        setPhase(verifier ? "verificationMs" : "dataMs");
        const QPointer<Operation> guard(this);
        active->runDataRequest(request, [guard, sendingWrite](const QJsonObject &response, const QString &error) {
            if (!guard || !guard->done) return;
            guard->inFlight = false;
            if (guard->reuseReadPending) {
                guard->reuseReadPending = false;
                if (!error.isEmpty() || response.value("code") == "not_ready") {
                    // This branch is exclusively read/schema: fallback never replays a mutation.
                    qInfo().noquote() << "[WecomData] reuse-miss trace=" << guard->trace
                        << "stage=" << response.value("stage").toString();
                    guard->navigate();
                    return;
                }
                guard->pageReused = true;
            }
            if (!error.isEmpty()) {
                guard->finish(failure(guard->writeIssued ? "write_state_unknown" : "adapter_error", error)); return;
            }
            const auto code = response.value("code").toString();
            const auto state = response.value("ok").toBool() ? QStringLiteral("ready") : response.value("stage").toString(code);
            if (state != guard->lastState) {
                guard->lastState = state;
                qInfo().noquote() << "[WecomData] state trace=" << guard->trace << "stage=" << state << "elapsedMs=" << guard->elapsed.elapsed();
            }
            if (code == "login_required") {
                if (sendingWrite) guard->writeIssued = false; // Adapter detected login before any mutation.
                auto failed = response;
                if (guard->verifier) failed["code"] = "write_state_unknown";
                guard->finish(failed); return;
            }
            if (code == "permission_pending") {
                guard->writeIssued = false;
                if (!guard->permissionWait.isValid()) guard->permissionWait.start();
                if (guard->permissionWait.elapsed() < 15000) {
                    guard->setPhase("waitMs");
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
                guard->setPhase(guard->verifier ? "verificationMs" : "waitMs");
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
            if (!guard->reusableUrl.isEmpty()) guard->url = guard->reusableUrl;
            guard->minimumRevision = response.value("revision").toDouble() + (guard->changed ? 1 : 0);
            // Keep the writer alive so its collaboration channel can flush. Independently load
            // the same target in another controller; retries only read and never replay edits.
            QObject::disconnect(guard->writer, nullptr, guard, nullptr);
            guard->syncWait.start();
            guard->setPhase("syncMs");
            guard->waitForSync();
        });
    }
    void waitForSync()
    {
        if (!done) return;
        const QPointer<Operation> guard(this);
        writer->runDataRequest({{"url",reusableUrl.isEmpty() ? input.value("url") : QJsonValue(reusableUrl.toString())},{"action","sync"}}, [guard](const QJsonObject &state, const QString &) {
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
            navigate();
        });
        return true;
    }
    void finish(const QJsonObject &result)
    {
        if (!done) return;
        setPhase({});
        auto reply = std::move(done);
        done = {};
        writer->setDataRendering(false);
        if (verifier) verifier->deleteLater();
        qInfo().noquote() << "[WecomData] finish trace=" << trace << "ok=" << result.value("ok").toBool()
            << "code=" << result.value("code").toString() << "stage=" << lastState << "elapsedMs=" << elapsed.elapsed();
        auto response = result;
        auto details = response.value("details").toObject();
        details["traceId"] = trace;
        details["stage"] = lastState;
        details["elapsedMs"] = double(elapsed.elapsed());
        details["operationMs"] = double(elapsed.elapsed());
        details["timings"] = timings;
        details["pageReused"] = pageReused;
        response["details"] = details;
        const QPointer<Operation> guard(this);
        if (result.value("ok").toBool()) {
            // Persist rotated cookies before reporting success, including CLI standalone mode.
            QElapsedTimer saving; saving.start();
            const auto total = elapsed;
            writer->saveSession([guard, reply, response, saving, total](const QString &error) mutable {
                auto details = response.value("details").toObject();
                auto timings = details.value("timings").toObject();
                timings["sessionSaveMs"] = double(saving.elapsed());
                details["timings"] = timings;
                details["elapsedMs"] = double(total.elapsed());
                response["details"] = details;
                qInfo().noquote() << "[WecomData] timings trace=" << details.value("traceId").toString()
                    << "totalMs=" << details.value("elapsedMs").toDouble()
                    << QString::fromUtf8(QJsonDocument(timings).toJson(QJsonDocument::Compact));
                response["sessionSaved"] = error.isEmpty();
                if (!error.isEmpty()) response["sessionWarning"] = error;
                if (guard) guard->deleteLater();
                reply(response);
            });
        } else {
            qInfo().noquote() << "[WecomData] timings trace=" << trace << "totalMs=" << elapsed.elapsed()
                << QString::fromUtf8(QJsonDocument(timings).toJson(QJsonDocument::Compact));
            deleteLater(); reply(response);
        }
    }
    WecomBrowser *writer;
    WecomBrowser *active;
    QPointer<WecomBrowser> verifier;
    QJsonObject input;
    WecomData::Reply done;
    QUrl url;
    QUrl reusableUrl;
    QString lastStatus = QStringLiteral("等待企业微信页面完成导航。");
    QString trace = QUuid::createUuid().toString(QUuid::WithoutBraces);
    QString lastState = QStringLiteral("navigation");
    QElapsedTimer elapsed;
    QString phase;
    qint64 phaseStarted = 0;
    QJsonObject timings{{"navigationMs",0}, {"probeMs",0}, {"dataMs",0}, {"waitMs",0},
        {"syncMs",0}, {"verificationMs",0}, {"sessionSaveMs",0}};
    QElapsedTimer permissionWait;
    QElapsedTimer syncWait, catchUp;
    double minimumRevision = 0;
    int changed = 0, readbacks = 0;
    bool writeIssued = false, inFlight = false, loaded = false, retryScheduled = false;
    bool pageReused = false;
    bool reuseReadPending = false;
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
        keys << "recordIds" << "fieldIds" << "offset" << "limit" << "match";
        if (r.contains("match")) {
            const auto match = r.value("match").toObject();
            if (!onlyKeys(match, {"fieldId", "text"}) || !validId(match.value("fieldId"))
                || !match.value("text").isString() || match.value("text").toString().size() > 4096 || r.contains("recordIds"))
                return QStringLiteral("match 需指定 fieldId 和精确匹配的 text，且不能与 recordIds 同时使用。");
        }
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
