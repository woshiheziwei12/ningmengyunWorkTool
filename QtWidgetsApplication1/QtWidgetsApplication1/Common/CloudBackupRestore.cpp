#include "CloudBackupRestore.h"
#include "../httprequesthelper.h"
#include "../lemoncofighelper.h"

#include <QFile>
#include <QFileInfo>
#include <QHttpMultiPart>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QTimer>
#include <QUuid>
#include <QUrlQuery>

namespace {
QString diskHost(const QString &api)
{
    // Never fall back to production for an unknown API environment.
    if (api == "https://jproapi.ningmengyun.com")
        return QStringLiteral("https://prolemondisk.ningmengyun.com");
    if (api == "https://jproapigr.ningmengyun.com")
        return QStringLiteral("https://prolemondiskgr.ningmengyun.com");
    if (api == "https://jproapitest2.ningmengyun.com")
        return QStringLiteral("https://prolemondisktesta.ningmengyun.com:4446");
    return {};
}

QString errorDetail(const QJsonObject &root)
{
    const auto msg = root.value("msg").toString().trimmed();
    if (msg == "Overflow") return QStringLiteral("可创建的账套数量已达上限");
    return msg.isEmpty() ? QStringLiteral("服务返回异常") : msg.left(200);
}
}

CloudBackupRestore::CloudBackupRestore(QNetworkAccessManager *network, const Target &target, QObject *parent)
    : QObject(parent), m_network(network), m_target(target), m_api(lemoncofighelper::JproApiHost()),
      m_disk(diskHost(m_api)), m_name("restore_" + QUuid::createUuid().toString(QUuid::Id128) + ".zip")
{
}

void CloudBackupRestore::start(const QString &path)
{
    if (!m_path.isEmpty()) return;
    if (m_disk.isEmpty() || m_target.asId <= 0 || m_target.serviceId <= 0
        || m_target.appAsId.isEmpty() || m_target.cookie.isEmpty())
        return finish(false, QStringLiteral("账套信息不完整或当前环境未配置备份上传地址。"));
    const QFileInfo file(path);
    if (!file.isFile() || !file.isReadable() || file.size() == 0 || file.suffix().toLower() != "zip")
        return finish(false, QStringLiteral("请选择可读取的柠檬云 ZIP 备份包。"));
    m_path = file.absoluteFilePath();
    send(Step::Check);
}

void CloudBackupRestore::send(Step step, const QString &code)
{
    QUrlQuery query;
    QString action;
    QString status;
    switch (step) {
    case Step::Check:
        action = "HasTemporaryFile";
        query.addQueryItem("fileType", "zip");
        status = QStringLiteral("正在检查云端临时备份…");
        break;
    case Step::Authorize:
        action = "UploadFile";
        status = QStringLiteral("正在获取上传授权…");
        break;
    case Step::Upload:
        query.addQueryItem("accesscode", code);
        status = QStringLiteral("正在上传备份包…");
        break;
    case Step::Receipt:
        action = "GetBackupMsg";
        status = QStringLiteral("正在核对上传结果…");
        break;
    case Step::List:
        action = "BackupList";
        ++m_listAttempts;
        status = QStringLiteral("正在核对云端副本…");
        break;
    case Step::Restore:
        action = "ProcessRestoreV2";
        query.addQueryItem("fileName", m_name);
        query.addQueryItem("dontCover", "true");
        query.addQueryItem("asId", QString::number(m_target.asId));
        query.addQueryItem("serviceid", QString::number(m_target.serviceId));
        status = QStringLiteral("正在恢复为新账套，请勿退出工具…");
        break;
    case Step::Delete:
        action = "ProcessDelete";
        ++m_cleanupAttempts;
        query.addQueryItem("fileName", m_name);
        status = QStringLiteral("正在清理本次上传的云端副本…");
        break;
    }
    emit progress(status);
    QUrl url(step == Step::Upload ? m_disk + "/services/backup/uploadfile.ashx"
                                  : m_api + "/api/Backup/" + action);
    query.addQueryItem("appasid", m_target.appAsId);
    url.setQuery(query);
    QNetworkRequest request(url);
    CHttpRequestHelper::setJproApiHeaders(request);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setRawHeader("Cookie", m_target.cookie);
    QNetworkReply *reply = nullptr;
    if (step == Step::Upload) {
        auto *form = new QHttpMultiPart(QHttpMultiPart::FormDataType);
        auto *file = new QFile(m_path, form);
        if (!file->open(QIODevice::ReadOnly)) {
            delete form;
            return finish(false, QStringLiteral("无法打开本地备份包。"));
        }
        QHttpPart part;
        part.setHeader(QNetworkRequest::ContentTypeHeader, "application/zip");
        part.setHeader(QNetworkRequest::ContentDispositionHeader,
                       QStringLiteral("form-data; name=\"myfile\"; filename=\"%1\"").arg(m_name));
        part.setBodyDevice(file);
        form->append(part);
        request.setRawHeader("Content-Type", "multipart/form-data; boundary=" + form->boundary());
        reply = m_network->post(request, form);
        form->setParent(reply);
        connect(reply, &QNetworkReply::uploadProgress, this, [this](qint64 sent, qint64 total) {
            if (total > 0) emit progress(QStringLiteral("正在上传备份包… %1%").arg(100 * sent / total));
        });
    } else {
        request.setRawHeader("appasid", m_target.appAsId.toUtf8());
        reply = step == Step::List ? m_network->get(request) : m_network->post(request, QByteArray("{}"));
    }
    const int timeout = (step == Step::Upload || step == Step::Restore) ? 600000 : 30000;
    QTimer::singleShot(timeout, reply, [reply] { if (!reply->isFinished()) reply->abort(); });
    connect(reply, &QNetworkReply::finished, this, [this, step, reply] {
        reply->deleteLater();
        receive(step, reply);
    });
}

void CloudBackupRestore::receive(Step step, QNetworkReply *reply)
{
    const bool received = reply->error() == QNetworkReply::NoError
        && reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 200;
    const auto root = received ? QJsonDocument::fromJson(reply->readAll()).object() : QJsonObject();
    const auto data = root.value("data");
    const bool ok = root.value("state").toInt() == 1000;
    const auto reason = received ? errorDetail(root) : QStringLiteral("网络异常或请求超时");
    switch (step) {
    case Step::Check:
        if (!ok || !data.isBool()) return finish(false, QStringLiteral("临时备份检查失败：") + reason);
        if (data.toBool()) return finish(false, QStringLiteral("该账套已有临时备份，请先在网页端处理或选择其他账套。"));
        return send(Step::Authorize);
    case Step::Authorize:
        if (!ok || data.toString().isEmpty()) return finish(false, QStringLiteral("获取上传授权失败：") + reason);
        return send(Step::Upload, data.toString());
    case Step::Upload:
        m_uploaded = root.value("r").toBool();
        if (!m_uploaded) {
            // A lost response can still leave a copy on the server.
            m_uploadError = QStringLiteral("上传失败：") + reason;
            return send(Step::List);
        }
        return send(Step::Receipt);
    case Step::Receipt: {
        const auto receipt = QJsonDocument::fromJson(data.toString().toUtf8()).object();
        if (!ok || !receipt.value("r").toBool())
            m_uploadError = QStringLiteral("上传结果核对失败：") + (ok ? errorDetail(receipt) : reason);
        return send(Step::List);
    }
    case Step::List: {
        // GetBackupMsg is account-wide. Only this job's exact random name identifies our file.
        bool found = false;
        bool ready = false;
        if (ok && data.isArray()) {
            for (const auto &entry : data.toArray()) {
                const auto item = entry.toObject();
                if (item.value("fileName").toString() != m_name) continue;
                found = true;
                ready = item.value("progress").toInt() == 100;
                break;
            }
        }
        if (found) m_uploaded = true;
        if (ok && data.isArray() && !ready && m_listAttempts < 3) {
            QTimer::singleShot(1000, this, [this] { send(Step::List); });
            return;
        }
        if (!m_uploaded)
            return finish(false, m_uploadError + QStringLiteral("\n未确认上传，请核对云端文件：") + m_name);
        if (!m_uploadError.isEmpty()) return cleanup(m_uploadError);
        if (!ready) return cleanup(QStringLiteral("未能确认云端副本已就绪，未执行恢复。"));
        return send(Step::Restore);
    }
    case Step::Restore: {
        // Never replay a restore when the response is ambiguous: it could create a second account.
        const auto newId = data.toObject().value("asid").toVariant().toLongLong();
        if (ok && newId > 0 && newId != m_target.asId)
            return cleanup(QStringLiteral("恢复成功，新账套编号为 %1。").arg(newId), true);
        if (!root.value("state").isDouble() || ok)
            return cleanup(QStringLiteral("未能确认恢复结果，请先检查账套列表，避免重复创建。"));
        return cleanup(QStringLiteral("恢复失败：") + reason);
    }
    case Step::Delete:
        if (ok) return finish(m_restored, m_outcome + QStringLiteral("\n本次上传的云端副本已删除。"));
        if (m_cleanupAttempts < 3 && received && !ok && root.value("msg").toString().contains(QStringLiteral("稍后再试"))) {
            QTimer::singleShot(2000, this, [this] { send(Step::Delete); });
            return;
        }
        return finish(false, m_outcome + QStringLiteral("\n云端副本清理未确认：%1\n请在原账套的备份列表中核对 %2").arg(reason, m_name));
    }
}

void CloudBackupRestore::cleanup(const QString &outcome, bool restored)
{
    m_outcome = outcome;
    m_restored = restored;
    send(Step::Delete);
}

void CloudBackupRestore::finish(bool success, const QString &message)
{
    deleteLater();
    emit finished(success, message);
}
