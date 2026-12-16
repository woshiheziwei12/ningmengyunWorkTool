#include "DiagnosticDownloads.h"
#include "LemonWorkToolPaths.h"
#include "LocalToolServer.h"
#include <QDateTime>
#include <QEventLoop>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkCookie>
#include <QNetworkReply>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QTemporaryDir>
#include <QTimer>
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
    Json json() const { return {{"code",code},{"message",message}}; }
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

Json loadConfig()
{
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
};

// Isolate console authentication from image hosts and the application's business session.
Response transfer(QNetworkAccessManager &network, QNetworkRequest request, const QByteArray &body = {},
                  QSaveFile *file = nullptr, bool image = false)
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
                overflow = file->size() + bytes.size() > (image ? 64LL * 1024 * 1024 : 1073741824LL);
                if (!overflow) diskError = file->write(bytes) != bytes.size();
                if (result.body.size() < 16) result.body += bytes.left(16);
            } else {
                result.body += bytes;
                overflow = result.body.size() > 8 * 1024 * 1024;
            }
        }
        if ((overflow || diskError) && !reply->isFinished()) reply->abort();
    };
    QObject::connect(reply.data(), &QIODevice::readyRead, &loop, drain);
    timeout.start(file ? 600000 : 45000);
    if (!reply->isFinished()) loop.exec();
    drain();
    check(!overflow && !diskError, "file_error", QStringLiteral("响应超过大小限制或文件写入失败。"));
    check(timeout.isActive() && result.status && (result.status >= 400 || reply->error() == QNetworkReply::NoError),
          "network_error", QStringLiteral("下载连接超时或中断，请检查网络、HTTPS 证书和服务地址。"));
    if (result.status == 200 && file) {
        const auto length = reply->header(QNetworkRequest::ContentLengthHeader);
        const auto &b = result.body;
        bool format = image ? (b.startsWith("\x89PNG\r\n\x1a\n") || b.startsWith("\xff\xd8\xff")
            || b.startsWith("GIF8") || (b.startsWith("RIFF") && b.mid(8,4) == "WEBP"))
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

    Json get(const QString &path, const QUrlQuery &query, QSaveFile *file = nullptr, const QString &mobile = {})
    {
        QUrl url(config["origin"].toString() + consolePath + path);
        url.setQuery(query);
        bool renewed = false;
        for (;;) {
            if (config["session"].toString().isEmpty()) { login(); renewed = true; }
            QNetworkRequest request(url);
            if (!mobile.isEmpty()) request.setRawHeader("X-Feedback-Mobile", mobile.toLatin1());
            request.setRawHeader("Cookie", "LEMON_CONSOLE_SESSION=" + config["session"].toString().toLatin1());
            const auto result = transfer(network, request, {}, file);
            if (result.status == 401 && !renewed) { login(); renewed = true; continue; }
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


Json wecom(const QStringList &arguments, const QString &directory = {})
{
    QString cli = qEnvironmentVariable("WECOM_CLI_EXE");
    if (cli.isEmpty()) cli = "D:/app/wecom-cli/node_modules/@wecom/cli/node_modules/@wecom/cli-win32-x64/bin/wecom-cli.exe";
    if (!QFileInfo::exists(cli)) cli = QStandardPaths::findExecutable("wecom-cli.exe");
    check(!cli.isEmpty() && QFileInfo(cli).isAbsolute(), "wecom_unavailable", QStringLiteral("请安装企微 CLI 并配置机器人授权。"));
    QProcess process;
    process.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments *a) { a->flags |= CREATE_NO_WINDOW; });
    if (!directory.isEmpty()) process.setWorkingDirectory(directory);
    process.start(cli, arguments);
    check(process.waitForStarted(5000), "wecom_unavailable", QStringLiteral("启动企微 CLI 失败。"));
    if (!process.waitForFinished(directory.isEmpty() ? 60000 : 300000)) {
        process.kill();
        process.waitForFinished();
        throw Failure{"wecom_timeout", QStringLiteral("企微请求超时。")};
    }
    const auto data = QJsonDocument::fromJson(process.readAllStandardOutput()).object();
    check(process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0 && !data.isEmpty()
          && !data.contains("error") && data["errcode"].toInt() == 0,
          "wecom_error", QStringLiteral("企微读取失败，请检查机器人登录、表格或附件权限。"));
    return data;
}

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

Json readIssue(const QString &number)
{
    Json condition{{"field_title",QStringLiteral("问题编号")},{"field_type","autonumber"},{"operator","is"},
        {"number_value",Json{{"value",number.toInt()}}}};
    Json query{{"docid","s3_Ac8ANgaLAEgCNDyEMc0DMTX6BjDqg"},{"sheet_id","q979lj"},{"type","records"},
        {"key_type","field_title"},{"limit",2},
        {"filter_spec",Json{{"conjunction","and"},{"conditions",QJsonArray{condition}}}}};
    const auto result = wecom({"smartsheet","records","list","--json",
        QString::fromUtf8(QJsonDocument(query).toJson(QJsonDocument::Compact))});
    const auto rows = result["records"].toArray();
    const auto row = rows.at(0).toObject();
    check(rows.size() == 1 && !result["has_more"].toBool() && result["next_cursor"].toString().isEmpty()
          && result["total"].toInt(1) == 1 && !row["record_id"].toString().isEmpty()
          && cellText(row["values"].toObject()[QStringLiteral("问题编号")]) == number,
          "issue_not_unique", QStringLiteral("原表未唯一匹配该问题编号，请核对编号和权限。"));
    return row;
}

QString downloadFile(const Json &item, const QString &folder, int index)
{
    const auto url = item["fileUrl"].toString(), name = item["name"].toString();
    check(url.startsWith("*ss*") && name == QFileInfo(name).fileName() && !name.isEmpty()
        && !name.contains(':') && !name.contains('\\') && name != "." && name != "..",
        "invalid_attachment", QStringLiteral("附件标识或文件名无效。"));
    QTemporaryDir temp(QDir(folder).filePath("incoming-XXXXXX"));
    check(temp.isValid(), "file_error", QStringLiteral("无法创建附件暂存目录。"));
    const auto data = wecom({"smartsheet","files","download","--url",url,"--output-dir",temp.path()}, temp.path());
    const auto files = QDir(temp.path()).entryInfoList(QDir::Files | QDir::NoSymLinks);
    const auto expected = item["size"].toVariant().toLongLong();
    check(files.size() == 1 && files.first().size() == expected && expected > 0
          && !data["file_path"].toString().isEmpty(), "invalid_file", QStringLiteral("附件大小或下载结果与原表不符。"));
    const auto path = QDir(folder).filePath(QString::number(index) + "-" + name);
    check(QFile::rename(files.first().absoluteFilePath(), path), "file_error", QStringLiteral("无法保存附件。"));
    return path;
}

QString downloadImage(const Json &item, const QString &folder, int index)
{
    QUrl url(item["imageUrl"].toString(), QUrl::StrictMode);
    check(url.isValid() && url.scheme() == "https" && url.host() == "wdcdn.qpic.cn" && url.port(443) == 443
        && url.userInfo().isEmpty(), "invalid_attachment", QStringLiteral("截图来源不受支持。"));
    QNetworkAccessManager network;
    const auto base = QDir(folder).filePath(QString("image-%1").arg(index));
    QSaveFile file(base);
    check(file.open(QIODevice::WriteOnly), "file_error", QStringLiteral("无法写入截图。"));
    const auto response = transfer(network, QNetworkRequest(url), {}, &file, true);
    check(response.status == 200 && file.commit(), "image_failed", QStringLiteral("截图下载失败。"));
    const auto b = response.body;
    const auto path = base + (b.startsWith("GIF") ? ".gif" : b.startsWith("RIFF") ? ".webp" :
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
        if (progress) progress(i+1,ids.size());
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

Json collect(const QString &number, bool attachmentsOnly)
{
    auto row = readIssue(number);
    const auto values = row["values"].toObject();
    const auto folder = newFolder(number);
    Json fields;
    QJsonArray files, errors;
    int index = 0;
    for (auto i = values.begin(); i != values.end(); ++i) {
        const auto key = i.key();
        const bool image = key == QStringLiteral("截图") || key == QStringLiteral("图片补充说明");
        if (!image && key != QStringLiteral("文件") && key != QStringLiteral("处理完成数据包")) {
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
            try {
                const auto path = image ? downloadImage(item,folder,index) : downloadFile(item,folder,index);
                files.append(Json{{"field",key},{"path",path},{"bytes",double(QFileInfo(path).size())}});
            } catch (const Failure &e) {
                auto error = e.json();
                error["field"] = key;
                error["index"] = index;
                errors.append(error);
            }
        }
    }
    Json feedback;
    if (attachmentsOnly) feedback = {{"code","deferred"},{"message",QStringLiteral("已获取企微资料，等待读取截图中的反馈包名。")}};
    else {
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

Json DiagnosticDownloads::execute(const Json &request, Progress progress)
{
    try {
        valid(request["protocolVersion"] == QJsonValue(LocalToolEndpoint::ProtocolVersion));
        auto scope = request;
        scope.remove("protocolVersion");
        const auto action = scope.take("action").toString();
        if (action == "status" && scope.isEmpty()) return Server::success({{"configured",!loadConfig().isEmpty()}});
        if (action == "list") return Server::success(listDaily(scope));
        if (action == "batch") return Server::success(downloadBatch(scope,progress));
        if (action == "issue") {
            const auto number = scope.take("number").toString();
            valid(validNumber(number) && (scope.isEmpty() || (scope.size() == 1 && scope.value("attachmentsOnly").isBool())));
            return Server::success(collect(number,scope.value("attachmentsOnly").toBool()));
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
            const auto row = readIssue(number);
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
