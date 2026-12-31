#include "DiagnosticDownloads.h"
#include "LemonWorkToolPaths.h"
#include "LocalToolServer.h"
#include <QDateTime>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QLockFile>
#include <QMutex>
#include <QEventLoop>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkCookie>
#include <QNetworkReply>
#include "WecomAttachment.h"
#include <QMap>
#include <QVector>
#include <QtEndian>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QTemporaryDir>
#include <QTimer>
#include <QThread>
#include <QUrlQuery>
#include <QUuid>
#include "WindowsDataProtection.h"

namespace {
using Json = QJsonObject;
using Server = LocalToolServer;
const QString consolePath = "/internal/v2/console/";
const QString configFile = "diagnostics-v1.dat";

struct Failure {
    QString code, message;
    Json details;
    Json json() const {
        auto result = details;
        result["code"] = code;
        result["message"] = message;
        return result;
    }
};

void check(bool ok, const QString &code, const QString &message)
{
    if (!ok) throw Failure{code, message};
}

void valid(bool ok)
{
    check(ok, "invalid_request", QStringLiteral("请检查下载参数、日期、手机号或勾选的排查包。"));
}

QString dataRoot()
{
#ifdef DIAGNOSTIC_DOWNLOAD_TEST
    static QTemporaryDir temp;
    const auto root = temp.path();
#else
    const auto root = LemonWorkToolPaths::userDataDirectory();
#endif
    check(!root.isEmpty() && QDir().mkpath(root), "file_error", QStringLiteral("用户数据目录不可用。"));
    return root;
}

QString configPath() { return QDir(dataRoot()).filePath(configFile); }

// The configuration file is shared, but the network managers belong to individual workers.
QMutex configFileMutex;
Json loadConfig()
{
    QMutexLocker guard(&configFileMutex);
    QFile file(configPath());
    if (!file.exists()) return {};
    QByteArray bytes;
    check(file.open(QIODevice::ReadOnly) && file.size() <= 65536
          && WindowsDataProtection::transform(file.readAll(), &bytes, false),
          "config_error", QStringLiteral("无法解密下载配置，请在工作台重新保存。"));
    auto config = QJsonDocument::fromJson(bytes).object();
    bytes.fill('\0');
    check(!config["origin"].toString().isEmpty() && !config["username"].toString().isEmpty()
          && !config["password"].toString().isEmpty(), "config_error", QStringLiteral("下载配置无效，请重新保存。"));
    return config;
}

void saveConfig(const Json &config)
{
    QMutexLocker guard(&configFileMutex);
    QByteArray bytes = QJsonDocument(config).toJson(QJsonDocument::Compact), encrypted;
    const bool ok = WindowsDataProtection::transform(bytes, &encrypted, true, L"LemonWorkTool diagnostics v1");
    bytes.fill('\0');
    QSaveFile file(configPath());
    check(ok && encrypted.size() <= 65536 && file.open(QIODevice::WriteOnly)
          && file.write(encrypted) == encrypted.size() && file.commit(),
          "file_error", QStringLiteral("无法加密保存下载配置。"));
}

QString newFolder(const QString &label)
{
    const auto base = QDir(dataRoot()).filePath("Diagnostics");
    const auto dir = QDir(base).filePath(label + "-" + QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss")
        + "-" + QUuid::createUuid().toString(QUuid::Id128).left(8));
    check(QDir().mkpath(base) && QDir().mkdir(dir), "file_error", QStringLiteral("无法创建下载目录。"));
    return dir;
}

bool uuid(const QString &id)
{
    return id.size() == 36 && !QUuid(id).isNull() && QUuid(id).toString(QUuid::WithoutBraces) == id.toLower();
}

struct Response {
    int status = 0;
    QByteArray body, session;
    QUrl redirect;
};

// Isolate console authentication from image hosts and the application's business session.
Response transfer(QNetworkAccessManager &network, QNetworkRequest request, const QByteArray &body = {},
                  QSaveFile *file = nullptr, bool image = false, qint64 expected = 0)
{
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    request.setRawHeader("Accept-Encoding", "identity");
    QScopedPointer<QNetworkReply> reply(body.isEmpty() ? network.get(request) : network.post(request, body));
    reply->setReadBufferSize(256 * 1024);
    QEventLoop loop;
    QTimer timeout;
    timeout.setSingleShot(true);
    QTimer idle;
    if (file) {
        timeout.setTimerType(Qt::PreciseTimer);
        idle.setTimerType(Qt::PreciseTimer);
        idle.setSingleShot(true);
        QObject::connect(&idle, &QTimer::timeout, reply.data(), &QNetworkReply::abort);
        idle.start(DiagnosticDownloads::FileIdleTimeoutMs);
    }
    QObject::connect(&timeout, &QTimer::timeout, reply.data(), &QNetworkReply::abort);
    QObject::connect(reply.data(), &QNetworkReply::finished, &loop, &QEventLoop::quit);
    Response result;
    bool overflow = false, diskError = false;
    auto drain = [&] {
        result.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        while (reply->bytesAvailable() && !overflow && !diskError) {
            const auto bytes = reply->read(128 * 1024);
            if (bytes.isEmpty()) break;
            if (file && result.status == 200) {
                overflow = file->size() + bytes.size() > (expected > 0 ? expected : image ? 64LL * 1024 * 1024 : 1073741824LL);
                if (!overflow) diskError = file->write(bytes) != bytes.size();
                if (!overflow && !diskError && idle.isActive()) idle.start();
                if (result.body.size() < 32) result.body += bytes.left(32-result.body.size());
            } else {
                result.body += bytes;
                overflow = result.body.size() > 8 * 1024 * 1024;
            }
        }
        if ((overflow || diskError) && !reply->isFinished()) reply->abort();
    };
    QObject::connect(reply.data(), &QIODevice::readyRead, &loop, drain);
    timeout.start(file ? DiagnosticDownloads::FileTimeoutMs : 45000);
    if (!reply->isFinished()) loop.exec();
    drain();
    check(!overflow && !diskError, "file_error", QStringLiteral("响应超过大小限制或文件写入失败。"));
    check(timeout.isActive() && (!file || idle.isActive()) && result.status && (result.status >= 400 || reply->error() == QNetworkReply::NoError),
          "network_error", QStringLiteral("下载连接超时或中断，请检查网络、HTTPS 证书和服务地址。"));
    result.redirect = reply->attribute(QNetworkRequest::RedirectionTargetAttribute).toUrl();
    if (result.status == 200 && file) {
        const auto length = reply->header(QNetworkRequest::ContentLengthHeader);
        const auto &b = result.body;
        const bool bitmap = image && b.size()>=18 && b.startsWith("BM")
            && qFromLittleEndian<quint32>(b.constData()+2)==file->size()
            && qFromLittleEndian<quint32>(b.constData()+14)>=12
            && qFromLittleEndian<quint32>(b.constData()+10)>=14LL+qFromLittleEndian<quint32>(b.constData()+14)
            && qFromLittleEndian<quint32>(b.constData()+10)<file->size();
        bool format = expected > 0 ? (file->size()==expected
            && !reply->header(QNetworkRequest::ContentTypeHeader).toString().startsWith("text/html",Qt::CaseInsensitive))
            : image ? (b.startsWith("\x89PNG\r\n\x1a\n") || b.startsWith("\xff\xd8\xff")
            || bitmap || b.startsWith("GIF8") || (b.startsWith("RIFF") && b.mid(8,4) == "WEBP"))
            : (b.startsWith("PK\x03\x04") && file->size() >= 22 && length.isValid());
        check(format && (!length.isValid() || length.toLongLong() == file->size()),
              "invalid_file", QStringLiteral("下载内容格式或长度不正确，已放弃保存。"));
    }
    for (const auto &cookie : QNetworkCookie::parseCookies(reply->rawHeader("Set-Cookie")))
        if (cookie.name() == "LEMON_CONSOLE_SESSION") result.session = cookie.value();
    return result;
}

Json unwrap(const Response &response)
{
    const auto envelope = QJsonDocument::fromJson(response.body).object();
    if (response.status != 200 || !envelope["Success"].toBool() || !envelope["Data"].isObject()) {
        const auto code = envelope["Message"].toString();
        static const QRegularExpression errorCode("\\A[A-Z][A-Z0-9_]{1,70}\\z");
        throw Failure{errorCode.match(code).hasMatch() ? code.toLower() : QString("http_%1").arg(response.status),
            QStringLiteral("遥测请求失败（HTTP %1），请检查登录信息、下载权限或排查包状态。").arg(response.status)};
    }
    return envelope["Data"].toObject();
}

class Telemetry {
    Json config;
    QNetworkAccessManager network;
public:
    explicit Telemetry(const Json &settings) : config(settings)
    {
        check(!config.isEmpty(), "configuration_required", QStringLiteral("请先在工作台「问题资料下载」中保存遥测登录信息。"));
    }

    void login()
    {
        const auto origin = config["origin"].toString();
        QNetworkRequest request(QUrl(origin + consolePath + "auth/login"));
        request.setRawHeader("Origin", origin.toUtf8());
        request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
        const Json credentials{{"username",config.value("username")},{"password",config.value("password")}};
        const auto result = transfer(network, request, QJsonDocument(credentials).toJson(QJsonDocument::Compact));
        check(unwrap(result)["authenticated"].toBool() && !result.session.isEmpty(),
              "login_required", QStringLiteral("遥测登录未返回有效会话。"));
        config["session"] = QString::fromLatin1(result.session);
        saveConfig(config);
    }

    void renewSession()
    {
        // Only renewals wait for a login. Other transfers and status reads stay independent.
        static QMutex renewalMutex;
        QMutexLocker guard(&renewalMutex);
        const auto latest = loadConfig();
        auto previous = config;
        previous.remove("session");
        auto current = latest;
        current.remove("session");
        check(previous == current, "configuration_changed", QStringLiteral("遥测配置已变更，请重新发起下载。"));
        if (!latest["session"].toString().isEmpty() && latest["session"] != config["session"]) {
            config = latest;
            return;
        }
        login();
    }

    Json get(const QString &path, const QUrlQuery &query, QSaveFile *file = nullptr, const QString &mobile = {})
    {
        QUrl url(config["origin"].toString() + consolePath + path);
        url.setQuery(query);
        bool renewed = false;
        for (;;) {
            if (config["session"].toString().isEmpty()) { renewSession(); renewed = true; }
            QNetworkRequest request(url);
            if (!mobile.isEmpty()) request.setRawHeader("X-Feedback-Mobile", mobile.toLatin1());
            request.setRawHeader("Cookie", "LEMON_CONSOLE_SESSION=" + config["session"].toString().toLatin1());
            const auto result = transfer(network, request, {}, file);
            if (result.status == 401 && !renewed) { renewSession(); renewed = true; continue; }
            if (path.startsWith("feedback/daily") && result.status >= 400) {
                const auto code = QJsonDocument::fromJson(result.body).object()["Message"].toString();
                if (code == "DIAGNOSTIC_OSS_ACCESS_DENIED")
                    throw Failure{code.toLower(),file ? QStringLiteral("下载角色没有读取该排查包的权限。")
                        : QStringLiteral("遥测缺少 OSS 日期目录的列举权限，请检查下载角色的 oss:ListObjects 和前缀条件。")};
                if (code == "DAILY_SEARCH_INCOMPLETE")
                    throw Failure{code.toLower(),QStringLiteral("当天文件较多或分页异常，未能获取完整列表，请联系管理员。")};
                if (!file && result.status == 404)
                    throw Failure{"daily_unavailable",QStringLiteral("未找到按日查询接口，请检查遥测服务地址和版本。")};
                if (file && (result.status == 409 || result.status == 404))
                    throw Failure{"package_changed",QStringLiteral("排查包已变更或不存在，请重新查询。")};
            }
            if (file && result.status == 200) return {};
            return unwrap(result);
        }
    }

    Json download(const Json &scope, const QString &folder)
    {
        QUrlQuery query;
        if (scope.contains("importId")) query.addQueryItem("import_id", scope["importId"].toString());
        else {
            query.addQueryItem("producer_id", scope["producerId"].toString());
            query.addQueryItem("attempt_id", scope["attemptId"].toString());
        }
        const auto latest = get("feedback/latest", query);
        const auto producer = latest["producer_id"].toString(), event = latest["event_id"].toString();
        check(uuid(producer) && uuid(event) && (!scope.contains("producerId") ||
              producer == scope["producerId"].toString().toLower()), "invalid_response", QStringLiteral("排查包关联信息无效。"));
        QUrlQuery parameters;
        parameters.addQueryItem("producer_id", producer);
        const auto path = QDir(folder).filePath("feedback-" + event + ".zip");
        QSaveFile file(path);
        check(file.open(QIODevice::WriteOnly), "file_error", QStringLiteral("无法写入排查包。"));
        get("feedback/" + event + "/download", parameters, &file);
        check(file.commit(), "file_error", QStringLiteral("排查包保存失败。"));
        return {{"path",path},{"bytes",double(QFileInfo(path).size())},{"source","automatic"},{"eventId",event},{"scope",scope}};
    }
};


QString cellText(const QJsonValue &value)
{
    if (value.isArray()) {
        QString result;
        for (const auto &item : value.toArray()) result += cellText(item);
        return result;
    }
    if (value.isObject()) return value.toObject()["text"].toString();
    return value.toVariant().toString();
}

using PersonalRequest = DiagnosticDownloads::PersonalRequest;
const QString issueUrl = QStringLiteral("https://doc.weixin.qq.com/smartsheet/s3_Ac8ANgaLAEgCNDyEMc0DMTX6BjDqg?tab=q979lj&viewId=vukaF8");

Json personalRequest(const PersonalRequest &send, Json request)
{
    check(bool(send), "login_required", QStringLiteral("请先在工作台「在线读写」扫码登录企业微信文档。"));
    request["url"] = issueUrl;
    const auto result = send(request);
    check(result["ok"].toBool(), result["code"].toString("wecom_error"),
          result["message"].toString(QStringLiteral("个人会话读取失败，请检查登录和表格权限。")));
    check(result["sessionSaved"].toBool(true),"login_required",
          QStringLiteral("无法保存当前个人文档会话，请在工作台重新登录。"));
    return result;
}

Json readIssue(const QString &number, const PersonalRequest &send, bool feedbackOnly, bool attachmentsOnly)
{
    const auto schema = personalRequest(send, {{"action","schema"}});
    QMap<QString,QString> names;
    Json values;
    QSet<QString> titles;
    QJsonArray ids;
    QString numberId;
    for (const auto &entry : schema["fields"].toArray()) {
        const auto field = entry.toObject();
        const auto id = field["id"].toString(), title = field["name"].toString();
        check(!id.isEmpty() && !title.isEmpty() && !names.contains(id) && !titles.contains(title),
              "invalid_schema", QStringLiteral("工单列名缺失或重复，请检查智能表格。"));
        titles.insert(title);
        if (title.contains(QStringLiteral("密码")) ||
            (attachmentsOnly && title == QStringLiteral("用户昵称/手机号"))) {
            values[title] = QJsonValue::Null;
            continue;
        }
        if (feedbackOnly && title != QStringLiteral("问题编号") && title != QStringLiteral("创建时间")
            && title != QStringLiteral("用户昵称/手机号")) continue;
        names.insert(id,title);
        ids.append(id);
        if (title == QStringLiteral("问题编号")) numberId = id;
    }
    check(!numberId.isEmpty(), "access_denied", QStringLiteral("当前个人会话无法读取问题编号列。"));
    const auto result = personalRequest(send, {{"action","read"},{"fieldIds",ids},{"limit",2},
        {"minRevision",schema["revision"]},{"match",Json{{"fieldId",numberId},{"text",number}}}});
    const auto rows = result["records"].toArray();
    const auto row = rows.size()==1 ? rows.at(0).toObject() : Json{};
    const auto cells = row["values"].toObject();
    check(rows.size() == 1 && result["nextOffset"].isNull() && !row["recordId"].toString().isEmpty()
          && cells[numberId].toObject()["text"].toString() == number,
          "issue_not_unique", QStringLiteral("当前视图未唯一匹配该问题编号，请核对编号和个人访问权限。"));
    for (auto it = names.cbegin(); it != names.cend(); ++it) {
        const auto cell = cells[it.key()].toObject();
        const auto title = it.value();
        check(cell.contains("value") || cell.contains("text"),"invalid_response",QStringLiteral("工单单元格缺失。"));
        auto value = cell["value"];
        if (title == QStringLiteral("创建时间")) {
            // The editor may return Unix milliseconds and a display string without seconds.
            bool numeric = false;
            auto stamp = value.toVariant().toLongLong(&numeric);
            if (numeric && stamp >= 1000000000LL && stamp < 10000000000LL) stamp *= 1000;
            if (numeric && stamp >= 1000000000000LL && stamp < 10000000000000LL)
                value = QDateTime::fromMSecsSinceEpoch(stamp, Qt::UTC).toOffsetFromUtc(8*3600).toString("yyyy-MM-dd HH:mm:ss");
            else if (!value.isString()) value = cell["text"];
        } else if (title == QStringLiteral("用户昵称/手机号") || title == QStringLiteral("问题编号")) {
            value = cell["text"];
        }
        values[title] = value;
    }
    return {{"record_id",row["recordId"]},{"values",values}};
}

QUrl attachmentUrl(const QString &storeId, const QString &name)
{
    if (!storeId.startsWith("*ss*")) {
        const QUrl direct(storeId, QUrl::StrictMode);
        check(direct.host() != "doc.weixin.qq.com", "invalid_attachment",QStringLiteral("附件缺少有效的存储标识。"));
        return direct;
    }
    check(storeId.size()>4,"invalid_attachment",QStringLiteral("附件存储标识为空。"));
    const auto docId = QUrl(issueUrl).path().section('/',-1);
    const QByteArray address = QByteArray("https://doc.weixin.qq.com/webdisk/download?func=10&doc_id=")
        + QUrl::toPercentEncoding(docId) + "&store_id=" + QUrl::toPercentEncoding(storeId,"*")
        + "&name=" + QUrl::toPercentEncoding(name);
    return QUrl::fromEncoded(address, QUrl::StrictMode);
}

// Public image links stay on the cookie-free transport. Private files use the document peer.
QNetworkRequest attachmentRequest(const QUrl &url)
{
    check(WecomAttachment::secure(url) && url.host()=="wdcdn.qpic.cn",
          "invalid_attachment",QStringLiteral("图片地址不属于受支持的企微站点。"));
    return QNetworkRequest(url);
}

Response downloadAttachment(const QUrl &url, QSaveFile &file, bool image, qint64 expected)
{
    QNetworkAccessManager network;
    auto target = url;
    if (image)
        check(url.host()=="wdcdn.qpic.cn","invalid_attachment",QStringLiteral("截图来源不受支持。"));
    for (int i=0; i<4; ++i) {
        const auto response = transfer(network,attachmentRequest(target),{},&file,image,expected);
        if (response.status >= 300 && response.status < 400 && !response.redirect.isEmpty()) {
            const auto next = target.resolved(response.redirect);
            check(next.host()=="wdcdn.qpic.cn",
                  "invalid_attachment",QStringLiteral("附件跳转地址不受支持，请检查个人会话和文件权限。"));
            target = next;
            continue;
        }
        check(response.status != 401 && response.status != 403, "access_denied",
              QStringLiteral("个人会话无下载权限或已过期，请检查权限并重新扫码。"));
        check(response.status==200,"attachment_failed",QStringLiteral("个人会话下载附件失败。"));
        return response;
    }
    throw Failure{"invalid_attachment",QStringLiteral("附件重定向过多。")};
}

// Some accounting exports are Excel HTML workbooks with an .xls extension.
// Only inspect the bounded header and tail. Never render or execute the attachment.
bool excelHtmlWorkbook(QFile &file, const QString &name, const QByteArray &text)
{
    if (!name.endsWith(".xls", Qt::CaseInsensitive)
        || !text.contains("xmlns:x=\"urn:schemas-microsoft-com:office:excel\"")
        || !text.contains("name=\"progid\" content=\"excel.sheet\"")) return false;
    const auto prefix = text + file.read(16 * 1024).toLower();
    if (!prefix.contains("<x:excelworkbook>") || !prefix.contains("<table")
        || !prefix.contains("<tr") || !prefix.contains("<td")
        || prefix.contains("<script") || prefix.contains("<form")) return false;
    if (!file.seek(qMax<qint64>(0, file.size() - 4096))) return false;
    const auto tail = file.read(4096).trimmed().toLower();
    return tail.contains("</table>") && tail.endsWith("</html>");
}

// Only completed, verified ranges are reusable. The manifest is committed last, so an
// interrupted write can leave extra bytes, never a checkpoint past the durable prefix.
constexpr qint64 ChunkBytes = 8 * 1024 * 1024;
constexpr qint64 OverlapBytes = 32 * 1024;

QString resumeRoot()
{
    return QDir(dataRoot()).filePath("Diagnostics/partial-v1");
}

Json readCheckpoint(const QString &base, qint64 expected)
{
    const QFileInfo meta(base+".json"), part(base+".part");
    if (meta.isSymLink() || !meta.isFile() || meta.size()>1024 || part.isSymLink() || !part.isFile()
        || meta.lastModified().daysTo(QDateTime::currentDateTime())>=7) return {};
    QFile input(meta.filePath());
    if (!input.open(QIODevice::ReadOnly)) return {};
    const auto record = QJsonDocument::fromJson(input.read(1024)).object();
    const qint64 bytes = record["bytes"].toVariant().toLongLong();
    if (bytes<=0 || bytes>=expected || bytes>part.size() || record["total"].toDouble()!=expected) return {};
    return record;
}

void clearCheckpoint(const QString &base)
{
    for (const auto suffix : {".json",".part"}) {
        const QFileInfo entry(base+suffix);
        if (!entry.isSymLink() && entry.isFile()) QFile::remove(entry.filePath());
    }
}

void expireCheckpoints(const QDir &dir)
{
    static const QRegularExpression pattern(QStringLiteral("\\A[0-9a-f]{64}\\.(part|json)\\z"));
    for (const auto &file : dir.entryInfoList(QDir::Files|QDir::NoSymLinks)) {
        if (!pattern.match(file.fileName()).hasMatch() || file.lastModified().daysTo(QDateTime::currentDateTime())<7) continue;
        const auto base = dir.filePath(file.completeBaseName());
        QLockFile guard(base+".lock");
        guard.setStaleLockTime(0);
        if (guard.tryLock() && QFileInfo(file.filePath()).lastModified().daysTo(QDateTime::currentDateTime())>=7)
            clearCheckpoint(base);
    }
}

struct AttachmentCheckpoint {
    QString base, validator;
    QLockFile lock;
    QFile prefix;
    QCryptographicHash hash{QCryptographicHash::Sha256};
    qint64 bytes = 0;

    explicit AttachmentCheckpoint(const QString &key, qint64 expected)
        : base(QDir(resumeRoot()).filePath(key)), lock(base+".lock"), prefix(base+".part")
    {
        const QDir dir(resumeRoot());
        check(!QFileInfo(dir.path()).isSymLink() && QDir().mkpath(dir.path()),
              "file_error",QStringLiteral("无法创建断点目录。"));
        expireCheckpoints(dir);
        lock.setStaleLockTime(0);
        check(lock.tryLock(),"busy",QStringLiteral("此附件正在下载，请稍后重试。"));
        check(!QFileInfo(prefix).isSymLink() && !QFileInfo(base+".json").isSymLink(),
              "file_error",QStringLiteral("断点文件路径无效。"));
        const auto record = readCheckpoint(base,expected);
        bytes = record["bytes"].toVariant().toLongLong();
        if (!bytes) {
            clearCheckpoint(base);
            return;
        }
        check(prefix.open(QIODevice::ReadWrite) && prefix.resize(bytes) && prefix.seek(0) && hash.addData(&prefix),
              "file_error",QStringLiteral("无法读取附件断点。"));
        if (hash.result().toHex()!=record["sha256"].toString().toLatin1()) {
            discard();
            return;
        }
        validator = record["validator"].toString();
    }

    void discard()
    {
        prefix.close();
        clearCheckpoint(base);
        hash.reset();
        bytes = 0;
        validator.clear();
    }

    bool append(const QString &path, qint64 first, qint64 end, qint64 expected, const QString &tag)
    {
        QFile segment(path);
        const QFileInfo info(segment);
        check(info.isFile() && !info.isSymLink() && info.size()==end-first && segment.open(QIODevice::ReadOnly),
              "invalid_file",QStringLiteral("分段文件不存在或大小不正确。"));
        if (!bytes) {
            validator = tag;
            check(prefix.open(QIODevice::ReadWrite|QIODevice::Truncate),"file_error",QStringLiteral("无法创建附件断点。"));
        } else {
            // Even immutable document objects without an ETag must agree across the boundary.
            const auto overlap = bytes-first;
            check(prefix.seek(first),"file_error",QStringLiteral("无法定位附件断点。"));
            const auto tail = prefix.read(overlap);
            if (tag!=validator || tail.size()!=overlap || segment.read(overlap)!=tail) return false;
        }
        check(prefix.seek(bytes),"file_error",QStringLiteral("无法定位附件断点。"));
        while (segment.pos()<end-first) {
            const auto block = segment.read(256*1024);
            check(!block.isEmpty() && prefix.write(block)==block.size(),"file_error",QStringLiteral("写入附件断点失败。"));
            hash.addData(block);
        }
        check(prefix.flush() && prefix.size()==end,"file_error",QStringLiteral("保存附件断点失败。"));
        if (end<expected) {
            const Json record{{"total",double(expected)},{"bytes",double(end)},{"validator",validator},
                              {"sha256",QString::fromLatin1(hash.result().toHex())}};
            const auto data = QJsonDocument(record).toJson(QJsonDocument::Compact);
            QSaveFile meta(base+".json");
            check(meta.open(QIODevice::WriteOnly) && meta.write(data)==data.size() && meta.commit(),
                  "file_error",QStringLiteral("无法提交附件断点。"));
        }
        bytes = end;
        return true;
    }
};

void validateAndPublish(const QString &part, const QString &name, qint64 expected, const QString &path)
{
    QFile file(part);
    const QFileInfo info(part);
    check(!info.isSymLink() && info.isFile() && info.size()==expected && file.open(QIODevice::ReadOnly),
          "invalid_file",QStringLiteral("下载文件不存在或大小与工单不符。"));
    const auto header = file.read(512);
    const auto text = header.startsWith("\xef\xbb\xbf") ? header.mid(3).trimmed().toLower() : header.trimmed().toLower();
    const bool html = text.startsWith("<!doctype html") || text.startsWith("<html");
    check(!header.isEmpty() && (!html || excelHtmlWorkbook(file, name, text)),
          "invalid_file",QStringLiteral("附件内容无效，请检查登录状态和文件权限。"));
    file.close();
    if (name.endsWith(".zip",Qt::CaseInsensitive))
        check(header.startsWith("PK\x03\x04") || header.startsWith("PK\x05\x06"),
              "invalid_file",QStringLiteral("下载结果不是 ZIP 文件。"));
    check(QFile::rename(part,path),"file_error",QStringLiteral("无法保存企微附件。"));
}

Json requestSegment(const PersonalRequest &personal, const QUrl &url, const QString &name, qint64 expected,
                    const QString &part, qint64 first, qint64 end, int remaining)
{
    Json request{{"action","downloadAttachment"},{"address",url.toString(QUrl::FullyEncoded)},
                 {"name",name},{"temporaryPath",part},{"expected",double(expected)}};
    if (remaining>0) {
        request["first"] = double(first);
        request["end"] = double(end);
        request["timeoutMs"] = remaining;
    }
    const auto result = personal(request);
    if (!result["ok"].toBool()) {
        Json details;
        for (const auto key : {"stage","httpStatus","businessCode"})
            if (result.contains(key)) details.insert(key,result.value(key));
        throw Failure{result["code"].toString("attachment_failed"),
                      result["message"].toString(QStringLiteral("企微附件下载失败。")),details};
    }
    return result;
}

void downloadInBrowser(const PersonalRequest &personal, const QUrl &url, const QString &name,
                       qint64 expected, const QString &folder, const QString &path, const QString &key = {})
{
    check(WecomAttachment::document(url) || WecomAttachment::fileObject(url, name),
          "invalid_attachment",QStringLiteral("附件地址或文件名不受支持。"));
    check(bool(personal),"login_required",QStringLiteral("请先登录企微文档。"));
    QTemporaryDir staging(QDir(folder).filePath("attachment-XXXXXX"));
    check(staging.isValid(),"file_error",QStringLiteral("无法创建附件临时目录。"));
    if (expected<=ChunkBytes || key.isEmpty()) {
        const auto part = staging.filePath("payload.download");
        requestSegment(personal,url,name,expected,part,0,0,0);
        validateAndPublish(part,name,expected,path);
        return;
    }

    QElapsedTimer elapsed;
    elapsed.start();
    AttachmentCheckpoint saved(key,expected);
    bool whole = false;
    int retries = 0;
    try {
        while (saved.bytes<expected) {
            const int remaining = DiagnosticDownloads::FileTimeoutMs - int(elapsed.elapsed());
            check(remaining>0,"wecom_timeout",QStringLiteral("单个附件下载超过 60 分钟。"));
            const auto first = whole ? 0 : qMax<qint64>(0,saved.bytes-OverlapBytes);
            const auto end = whole ? 0 : qMin(expected,saved.bytes+ChunkBytes);
            const auto part = staging.filePath(QUuid::createUuid().toString(QUuid::Id128)+".download");
            Json segment;
            try {
                segment = requestSegment(personal,url,name,expected,part,first,end,remaining);
            } catch (const Failure &e) {
                if (!whole && e.code=="range_unsupported") {
                    whole = true;
                    continue;
                }
                if (!whole && e.code=="network_error" && retries<2) {
                    QThread::msleep(1000 << retries++);
                    continue;
                }
                throw;
            }
            if (!segment["partial"].toBool()) {
                validateAndPublish(part,name,expected,path);
                saved.discard();
                return;
            }
            check(!whole,"invalid_file",QStringLiteral("服务器未返回完整的附件。"));
            if (!saved.append(part,first,end,expected,segment["validator"].toString())) {
                saved.discard();
                whole = true;
            }
            check(QFile::remove(part),"file_error",QStringLiteral("无法清理附件分段文件。"));
        }
        saved.prefix.close();
        validateAndPublish(saved.prefix.fileName(),name,expected,path);
        saved.discard();
    } catch (Failure &e) {
        if (e.code=="invalid_file" && saved.bytes==expected) saved.discard();
        if (saved.bytes>0 && saved.bytes<expected) {
            e.details["resumeBytes"] = double(saved.bytes);
            e.message += QStringLiteral(" 已保留 %1 字节，重新下载此附件可续传。").arg(saved.bytes);
        }
        throw;
    }
}

QString downloadFile(const Json &item, const QString &folder, int index, const PersonalRequest &personal, const QString &id)
{
    const auto url = item["fileUrl"].toString(), name = item["name"].toString();
    const auto expected = item["size"].toVariant().toLongLong();
    check(!url.isEmpty() && name == QFileInfo(name).fileName() && !name.isEmpty()
          && !name.contains(QRegularExpression(QStringLiteral("[\\\\/:*?\"<>|\\x00-\\x1f]")))
          && !name.endsWith('.') && !name.endsWith(' ') && expected > 0 && expected <= WecomAttachment::MaxBytes,
          "invalid_attachment",QStringLiteral("附件名称、标识或大小无效（单个文件上限 1 GiB）。"));
    const auto path = QDir(folder).filePath(QString::number(index) + "-" + name);
    const auto address = attachmentUrl(url,name);
    if (address.host() != "wdcdn.qpic.cn") {
        downloadInBrowser(personal,address,name,expected,folder,path,id);
        return path;
    }
    QSaveFile file(path);
    check(file.open(QIODevice::WriteOnly),"file_error",QStringLiteral("无法写入企微附件。"));
    const auto result = downloadAttachment(address,file,false,expected);
    if (name.endsWith(".zip",Qt::CaseInsensitive))
        check(result.body.startsWith("PK\x03\x04") || result.body.startsWith("PK\x05\x06"),
              "invalid_file",QStringLiteral("下载结果不是 ZIP 文件。"));
    check(file.commit(),"file_error",QStringLiteral("无法保存企微附件。"));
    return path;
}

QString downloadImage(const Json &item, const QString &folder, int index)
{
    const QUrl url(item["imageUrl"].toString(), QUrl::StrictMode);
    const auto base = QDir(folder).filePath(QString("image-%1").arg(index));
    QSaveFile file(base);
    check(file.open(QIODevice::WriteOnly), "file_error", QStringLiteral("无法写入截图。"));
    const auto response = downloadAttachment(url,file,true,0);
    check(response.status == 200 && file.commit(), "image_failed", QStringLiteral("截图下载失败。"));
    const auto b = response.body;
    const auto path = base + (b.startsWith("BM") ? ".bmp" : b.startsWith("GIF") ? ".gif" : b.startsWith("RIFF") ? ".webp" :
        b.startsWith("\x89PNG") ? ".png" : ".jpg");
    check(QFile::rename(base, path), "file_error", QStringLiteral("截图重命名失败。"));
    return path;
}

bool validNumber(const QString &value)
{
    return QRegularExpression("\\A[1-9][0-9]{0,8}\\z").match(value).hasMatch();
}

bool validPackage(const QString &value)
{
    return QRegularExpression("\\A[0-9a-f]{64}\\z").match(value).hasMatch();
}

QString packageDay(const Json &scope)
{
    const auto day = scope.contains("date") ? scope.value("date").toString()
        : QDateTime::currentDateTimeUtc().toOffsetFromUtc(8*3600).date().toString(Qt::ISODate);
    const auto date = QDate::fromString(day,Qt::ISODate);
    valid(date.isValid() && date.year() >= 1970 && date.toString(Qt::ISODate) == day);
    return day;
}

Json listDaily(Json scope)
{
    const auto day = packageDay(scope);
    scope.remove("date");
    const auto mobile = scope.take("mobile");
    valid(scope.isEmpty() && (mobile.isUndefined() || (mobile.isString() &&
          QRegularExpression("\\A[0-9]{0,11}\\z").match(mobile.toString()).hasMatch())));
    Telemetry api(loadConfig());
    QUrlQuery query;
    query.addQueryItem("date",day);
    const auto result = api.get("feedback/daily",query);
    const auto bad = QStringLiteral("遥测返回的排查包列表无效，请更新服务后重试。");
    check(result["date"].toString() == day && result["items"].isArray(),"invalid_response",bad);
    QJsonArray items;
    QSet<QString> seen;
    for (const auto &value : result["items"].toArray()) {
        const auto row = value.toObject();
        const auto id = row["package_id"].toString(), phone = row["mobile"].toString(), source = row["source"].toString();
        const auto time = QDateTime::fromString(row["uploaded_at"].toString(),Qt::ISODate).toOffsetFromUtc(8*3600);
        const auto bytes = row["bytes"].toDouble(-1);
        check(validPackage(id) && !seen.contains(id) && time.isValid() && time.date().toString(Qt::ISODate) == day
              && bytes >= 0 && ((source == "online" && phone.isEmpty()) ||
              ((source == "manual" || source == "automatic") && QRegularExpression("\\A[0-9]{11}\\z").match(phone).hasMatch())),
              "invalid_response",bad);
        seen.insert(id);
        if (!mobile.toString().isEmpty() && !phone.contains(mobile.toString())) continue;
        items.append(Json{{"packageId",id},{"time",time.toString("yyyy-MM-dd HH:mm:ss")},
                          {"source",source},{"mobile",phone},{"bytes",bytes}});
    }
    return {{"date",day},{"items",items}};
}

Json downloadBatch(Json scope, const DiagnosticDownloads::Progress &progress)
{
    const auto day = packageDay(scope);
    scope.remove("date");
    const auto ids = scope.take("packageIds").toArray();
    valid(scope.isEmpty() && !ids.isEmpty() && ids.size() <= 100);
    QSet<QString> seen;
    for (const auto &value : ids) {
        valid(validPackage(value.toString()) && !seen.contains(value.toString()));
        seen.insert(value.toString());
    }
    Telemetry api(loadConfig());
    const auto folder = newFolder(day);
    QJsonArray files, errors;
    for (int i=0; i<ids.size(); ++i) {
        const auto id = ids.at(i).toString();
        if (progress) progress(QStringLiteral("正在下载排查包 %1 / %2").arg(i+1).arg(ids.size()));
        try {
            QUrlQuery query;
            query.addQueryItem("date",day);
            query.addQueryItem("package_id",id);
            const auto path = QDir(folder).filePath(QString("feedback-%1-%2.zip").arg(i+1,3,10,QChar('0')).arg(id.left(12)));
            QSaveFile file(path);
            check(file.open(QIODevice::WriteOnly),"file_error",QStringLiteral("无法写入排查包。"));
            api.get("feedback/daily/download",query,&file);
            check(file.commit(),"file_error",QStringLiteral("排查包保存失败。"));
            files.append(Json{{"packageId",id},{"path",path},{"bytes",double(QFileInfo(path).size())}});
        } catch (const Failure &e) {
            auto error = e.json();
            error["packageId"] = id;
            errors.append(error);
        }
    }
    return {{"date",day},{"folder",folder},{"files",files},{"errors",errors},{"complete",errors.isEmpty()}};
}

// 手动上传没有任务号。手机号只放请求头，不拼入 URL、返回路径或错误信息。
Json saveManual(Telemetry &api, const QString &mobile, const QUrlQuery &query, const QString &folder,
                const QString &label, qint64 expected = -1)
{
    const auto path = QDir(folder).filePath("manual-" + label + ".zip");
    QSaveFile file(path);
    check(file.open(QIODevice::WriteOnly), "file_error", QStringLiteral("无法写入手动反馈包。"));
    api.get("feedback/manual/download", query, &file, mobile);
    check(expected < 0 || file.size() == expected, "invalid_file", QStringLiteral("下载大小与候选记录不符。"));
    check(file.commit(), "file_error", QStringLiteral("手动反馈包保存失败。"));
    return {{"source","manual"},{"path",path},{"bytes",double(QFileInfo(path).size())}};
}

Json byFileName(const QString &name)
{
    const auto match = QRegularExpression(QStringLiteral("\\A([0-9]{11})_导账排查文件_([0-9]{14})\\.zip\\z")).match(name);
    check(match.hasMatch() && QDateTime::fromString(match.captured(2),"yyyyMMddHHmmss").isValid(),
          "invalid_request", QStringLiteral("请填写截图中完整的手动反馈 ZIP 文件名。"));
    Telemetry api(loadConfig());
    QUrlQuery query;
    query.addQueryItem("timestamp",match.captured(2));
    return saveManual(api,match.captured(1),query,newFolder("manual"),match.captured(2));
}

Json findFeedback(const Json &values, const QString &folder, const QString &selected = {}, const QString &confirmedMobile = {})
{
    QSet<QString> phones;
    const QRegularExpression phone("(?<![0-9])(?:\\+?86)?(1[3-9][0-9]{9})(?![0-9])");
    auto matches = phone.globalMatch(cellText(values[QStringLiteral("用户昵称/手机号")]));
    while (matches.hasNext()) phones.insert(matches.next().captured(1));
    auto date = QDateTime::fromString(cellText(values[QStringLiteral("创建时间")]), "yyyy-MM-dd HH:mm:ss");
    date.setOffsetFromUtc(8 * 3600);
    check((!confirmedMobile.isEmpty() || phones.size() == 1) && date.isValid(),
          "missing_identity", QStringLiteral("需要截图中的完整包名，或确认反馈手机号和登记时间。"));
    const auto mobile = confirmedMobile.isEmpty() ? *phones.cbegin() : confirmedMobile;
    valid(QRegularExpression("\\A[0-9]{11}\\z").match(mobile).hasMatch() && (selected.isEmpty() || validPackage(selected)));
    Telemetry api(loadConfig());
    QUrlQuery query;
    query.addQueryItem("at",date.toUTC().toString(Qt::ISODate));
    const auto result = api.get("feedback/manual", query, nullptr, mobile);
    check(result["items"].isArray(), "invalid_response", QStringLiteral("手动反馈候选列表无效。"));
    QJsonArray candidates;
    Json chosen;
    for (const auto &item : result["items"].toArray()) {
        const auto row = item.toObject();
        const auto id = row["package_id"].toString();
        const auto time = QDateTime::fromString(row["uploaded_at"].toString(),Qt::ISODate);
        const auto bytes = row["bytes"].toDouble(-1);
        check(validPackage(id) && time.isValid() && time >= date.addDays(-1) && time < date.addSecs(1) && bytes >= 0,
              "invalid_response", QStringLiteral("手动反馈候选信息不完整。"));
        Json candidate{{"packageId",id},{"time",time.toOffsetFromUtc(8*3600).toString("yyyy-MM-dd HH:mm:ss")},{"bytes",bytes}};
        candidates.append(candidate);
        if (selected.isEmpty() || selected == id) chosen = candidate;
    }
    if (chosen.isEmpty() || (selected.isEmpty() && candidates.size() != 1))
        return {{"source","manual"},{"code",candidates.isEmpty() ? "no_match" : "ambiguous_match"},{"candidates",candidates},
                {"message",candidates.isEmpty() ? QStringLiteral("登记前 24 小时未查到手动反馈包，请核对截图包名。")
                                               : QStringLiteral("请确认要下载的手动反馈包。")}};
    const auto id = chosen["packageId"].toString();
    query.addQueryItem("package_id",id);
    auto data = saveManual(api,mobile,query,folder,id.left(16),qint64(chosen["bytes"].toDouble()));
    data["time"] = chosen["time"];
    data["packageId"] = id;
    return data;
}

// A list is only a snapshot. Re-resolve the object on every request, ignoring rotating tickets.
QString attachmentKey(const QString &number, const QString &record, const QString &field, const Json &item)
{
    const auto source = item["fileUrl"].toString(item["imageUrl"].toString());
    const QUrl url(source, QUrl::StrictMode);
    auto object = source;
    if (url.host()=="shfront.wxwork.qq.com")
        object = QUrlQuery(url).queryItemValue("fileid",QUrl::FullyEncoded);
    else if (url.host()=="wdcdn.qpic.cn")
        object = url.path(QUrl::FullyEncoded);
    const QJsonArray key{number,record,field,item["id"],item["name"],item["title"],item["size"],object};
    return QString::fromLatin1(QCryptographicHash::hash(QJsonDocument(key).toJson(QJsonDocument::Compact),
                                                        QCryptographicHash::Sha256).toHex());
}

Json collect(const QString &number, bool attachmentsOnly, bool listOnly, const QString &selected,
             const PersonalRequest &personal,
             const DiagnosticDownloads::Progress &progress)
{
    auto row = readIssue(number,personal,false,attachmentsOnly);
    const auto values = row["values"].toObject();
    Json fields;
    QJsonArray files, errors, attachments;
    QVector<Json> sources;
    const QStringList attachmentFields{QStringLiteral("截图"), QStringLiteral("图片补充说明"),
                                       QStringLiteral("文件"), QStringLiteral("处理完成数据包")};
    int index = 0;
    for (auto i = values.begin(); i != values.end(); ++i) {
        const auto key = i.key();
        const bool image = key == QStringLiteral("截图") || key == QStringLiteral("图片补充说明");
        if (!attachmentFields.contains(key)) {
            if (key.contains(QStringLiteral("密码"))) fields[key] = QStringLiteral("已隐藏敏感备注");
            else if (key == QStringLiteral("用户昵称/手机号"))
                fields[key] = QStringLiteral("已隐藏用户信息，匹配仅在本机进行");
            else fields[key] = i.value();
            continue;
        }
        if (!i.value().isNull() && !i.value().isArray()) {
            errors.append(Json{{"field",key},{"code","invalid_attachment"},{"message",QStringLiteral("附件列格式无法识别。")}});
            continue;
        }
        for (const auto &entry : i.value().toArray()) {
            const auto item = entry.toObject();
            ++index;
            const auto id = attachmentKey(number,row["record_id"].toString(),key,item);
            if (!selected.isEmpty() && selected != id) continue;
            const auto label = item[image ? "title" : "name"].toString();
            Json description{{"attachmentId",id},{"field",key},{"index",index},{"image",image},
                             {"name",label.isEmpty() ? QStringLiteral("附件 %1").arg(index) : label}};
            if (!image) description["bytes"] = double(item["size"].toVariant().toLongLong());
            if (listOnly && !image && description["bytes"].toDouble()>ChunkBytes) {
                const auto checkpoint = readCheckpoint(QDir(resumeRoot()).filePath(id),qint64(description["bytes"].toDouble()));
                if (!checkpoint.isEmpty()) description["resumeBytes"] = checkpoint["bytes"];
            }
            attachments.append(description);
            sources.append(item);
        }
    }
    if (listOnly)
        return {{"number",number},{"recordId",row["record_id"]},{"attachments",attachments},{"attachmentErrors",errors}};
    if (!selected.isEmpty()) {
        check(attachments.size()==1,"attachment_changed",QStringLiteral("附件已变更、已移除或无法唯一定位，请重新获取附件列表。"));
        errors = {}; // Other columns are outside the selected download.
    }
    const auto folder = newFolder(number);
    for (int i=0; i<sources.size(); ++i) {
        const auto meta = attachments.at(i).toObject();
        const auto id = meta["attachmentId"].toString();
        const int position = meta["index"].toInt();
        if (progress) progress(QStringLiteral("正在下载企微附件 %1 / %2").arg(i+1).arg(sources.size()));
        try {
            const auto path = meta["image"].toBool() ? downloadImage(sources.at(i),folder,position)
                : downloadFile(sources.at(i),folder,position,personal,id);
            files.append(Json{{"field",meta["field"]},{"attachmentId",id},{"path",path},{"bytes",double(QFileInfo(path).size())}});
        } catch (const Failure &e) {
            auto error = e.json();
            error["field"] = meta["field"];
            error["index"] = position;
            error["attachmentId"] = id;
            errors.append(error);
        }
    }
    if (!selected.isEmpty())
        return {{"number",number},{"recordId",row["record_id"]},{"attachmentId",selected},{"folder",folder},
                {"files",files},{"attachmentErrors",errors},{"complete",files.size()==1 && errors.isEmpty()}};
    Json feedback;
    if (attachmentsOnly) feedback = {{"code","deferred"},{"message",QStringLiteral("已获取企微资料，等待读取截图中的反馈包名。")}};
    else {
        if (progress) progress(QStringLiteral("正在匹配并下载手动反馈包"));
        try { feedback = findFeedback(values, folder); }
        catch (const Failure &e) { feedback = e.json(); }
    }
    return {{"number",number},{"recordId",row["record_id"]},{"fields",fields},{"folder",folder},
        {"files",files},{"attachmentErrors",errors},{"feedback",feedback},
        {"complete",errors.isEmpty() && feedback.contains("path")}};
}
}

Json DiagnosticDownloads::settingsSummary()
{
    try {
        const auto c = loadConfig();
        return {{"configured",!c.isEmpty()},{"origin",c["origin"]},{"username",c["username"]}};
    } catch (const Failure &e) { return e.json(); }
}

bool DiagnosticDownloads::forget()
{
    QMutexLocker guard(&configFileMutex);
    try { return !QFile::exists(configPath()) || QFile::remove(configPath()); }
    catch (const Failure &) { return false; }
}

Json DiagnosticDownloads::configure(const QString &origin, const QString &username, const QString &password)
{
    try {
        QUrl url(origin.trimmed(), QUrl::StrictMode);
        check(url.isValid() && url.scheme() == "https" && !url.host().isEmpty() && url.userInfo().isEmpty()
              && !url.hasQuery() && !url.hasFragment()
              && (url.path().isEmpty() || url.path() == "/" || url.path() == "/console/" || url.path() == "/console")
              && !username.trimmed().isEmpty() && !password.isEmpty(),
              "invalid_request", QStringLiteral("请填写 HTTPS 服务地址、账号和密码。"));
        url.setPath({});
        Telemetry api(Json{{"origin",url.toString(QUrl::FullyEncoded)},{"username",username.trimmed()},{"password",password}});
        api.login();
        return Server::success({{"configured",true}});
    } catch (const Failure &e) { return Server::error(e.code,e.message); }
}

Json DiagnosticDownloads::execute(const Json &request, Progress progress, PersonalRequest personal)
{
    try {
        valid(request["protocolVersion"] == QJsonValue(LocalToolEndpoint::ProtocolVersion));
        auto scope = request;
        scope.remove("protocolVersion");
        const auto action = scope.take("action").toString();
        if (action == "status" && scope.isEmpty()) return Server::success({{"configured",!loadConfig().isEmpty()}});
        if (action == "list") return Server::success(listDaily(scope));
        if (action == "batch") return Server::success(downloadBatch(scope,progress));
        if ((action=="issue" || action=="manual") && scope.contains("number") && scope.contains("personalOnly"))
            valid(scope.take("personalOnly").toBool());
        if (action == "issue") {
            const auto number = scope.take("number").toString();
            const auto only = scope.take("attachmentsOnly");
            const auto list = scope.take("listAttachments");
            const auto selected = scope.take("attachmentId");
            valid(scope.isEmpty() && validNumber(number) && (only.isUndefined() || only.isBool())
                && (list.isUndefined() || (list.toBool() && selected.isUndefined()))
                && (selected.isUndefined() || validPackage(selected.toString()))
                && ((list.isUndefined() && selected.isUndefined()) || only.toBool()));
            return Server::success(collect(number,only.toBool(),list.toBool(),selected.toString(),personal,progress));
        }
        if (action == "manual") {
            if (scope.contains("fileName")) {
                valid(scope.size() == 1);
                return Server::success(byFileName(scope.value("fileName").toString()));
            }
            const auto number = scope.take("number").toString();
            const auto selected = scope.take("packageId");
            const auto mobile = scope.take("mobile");
            valid(scope.isEmpty() && validNumber(number) && (selected.isUndefined() || validPackage(selected.toString()))
                && (mobile.isUndefined() || QRegularExpression("\\A[0-9]{11}\\z").match(mobile.toString()).hasMatch()));
            const auto row = readIssue(number,personal,true,false);
            auto feedback = findFeedback(row["values"].toObject(), newFolder(number),selected.toString(),mobile.toString());
            feedback["number"] = number;
            feedback["recordId"] = row["record_id"];
            return Server::success(feedback);
        }
        valid(action == "download" && ((scope.size() == 1 && QRegularExpression("\\A[a-zA-Z0-9_.-]{1,128}\\z")
              .match(scope["importId"].toString()).hasMatch()) || (scope.size() == 2
              && uuid(scope["producerId"].toString()) && uuid(scope["attemptId"].toString()))));
        Telemetry api(loadConfig());
        return Server::success(api.download(scope,newFolder("task")));
    } catch (const Failure &e) { return Server::error(e.code,e.message); }
}
