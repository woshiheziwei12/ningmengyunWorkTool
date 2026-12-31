#define DIAGNOSTIC_DOWNLOAD_TEST
#include "Common/DiagnosticDownloads.cpp"
#include "DiagnosticDownloadWidget.h"
#include "Common/WecomBrowser.h"
#include <QApplication>
#include <QDebug>
#include <QTcpServer>
#include <QTcpSocket>
#include <QDateEdit>
#include <QElapsedTimer>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QTabWidget>

#define REQUIRE(test) do { if (!(test)) { qCritical("Failed at line %d: %s",__LINE__,#test); std::exit(1); } } while (false)

// Keep the CLI issue request in flight while the user opens the daily search.
class SlowDocument final : public WecomBrowser
{
public:
    bool hasSavedSession() const override { return true; }
    QUrl reusableDocumentUrl(const QUrl &requested) const override { return requested; }
    void saveSession(SessionReply reply) override { reply({}); }
    void runDataRequest(const Json &request, Reply reply) override
    {
        if (request["action"] == "schema") {
            reply({{"ok",true},{"revision",1},{"fields",QJsonArray{
                Json{{"id","no"},{"name",QStringLiteral("问题编号")}},
                Json{{"id","file"},{"name",QStringLiteral("文件")}}}}}, {});
        } else {
            REQUIRE(request["action"] == "read");
            pendingRead = reply;
        }
    }
    void downloadAttachment(const QUrl &, const QString &, const QString &path,
                            qint64 expected, DownloadReply reply) override
    {
        REQUIRE(expected == 6);
        part = path;
        pendingDownload = reply;
        emit attachmentProgress(3,expected);
    }
    QString part;
    DownloadReply pendingDownload;
    Reply pendingRead;
};

static void waitUntil(const std::function<bool()> &ready)
{
    QElapsedTimer timeout;
    timeout.start();
    while (!ready() && !timeout.hasExpired(5000))
        QCoreApplication::processEvents(QEventLoop::AllEvents | QEventLoop::WaitForMoreEvents, 20);
    REQUIRE(ready());
}

static void checkBusyPage(const Json &issue)
{
    DiagnosticDownloadWidget page;
    const auto today = QDateTime::currentDateTimeUtc().toOffsetFromUtc(8*3600).date();
    auto *date = page.findChild<QDateEdit *>();
    {
        // Simulate a workspace left open for several days, still following today.
        QSignalBlocker block(date);
        date->setMaximumDate(today.addDays(-3));
    }
    auto *document = new SlowDocument;
    page.createDocumentPeer = [document] { return document; };
    Json completed;
    page.dispatch(issue,[&](const Json &result) { completed = result; });
    waitUntil([&] { return bool(document->pendingRead); });
    const Json file{{"name","sample.txt"},{"size",6},{"fileUrl","*ss*sample"}};
    const Json row{{"recordId","test"},{"values",Json{
        {"no",Json{{"text","123"}}},{"file",Json{{"value",QJsonArray{file}}}}}}};
    document->pendingRead({{"ok",true},{"records",QJsonArray{row}},{"nextOffset",QJsonValue::Null}}, {});
    waitUntil([&] { return bool(document->pendingDownload); });
    page.show();
    REQUIRE(page.property("sessionBusyDiagnostics").toBool());
    REQUIRE(page.isEnabled() && page.findChild<QTabWidget *>()->isEnabled());
    REQUIRE(date->maximumDate() == today && date->date() == today);
    Json second;
    page.dispatch(issue,[&](const Json &result) { second = result; });
    REQUIRE(second["error"].toObject()["code"] == "busy");
    REQUIRE(second["error"].toObject()["message"].toString().contains("50%"));
    auto *table = page.findChild<QTableWidget *>();
    waitUntil([&] { return table->rowCount() == 1; });
    REQUIRE(date->isEnabled());
    REQUIRE(page.property("sessionBusyDiagnostics").toBool() && completed.isEmpty());
    auto *status = page.findChild<QLabel *>("diagnosticsStatus");
    REQUIRE(status && status->text().contains(QStringLiteral("企微附件 1 / 1")) && status->text().contains("50%"));
    REQUIRE(!status->text().contains("sample"));
    date->setDate(today.addDays(-1));
    waitUntil([&] { return date->isEnabled(); });
    REQUIRE(table->rowCount() == 1 && table->item(0,1)->text().startsWith(today.addDays(-1).toString(Qt::ISODate)));
    REQUIRE(status->text().contains("50%"));
    table->item(0,0)->setCheckState(Qt::Checked);
    QPushButton *batch = nullptr;
    for (auto *button : page.findChildren<QPushButton *>())
        if (button->text() == QStringLiteral("下载选中包")) batch = button;
    REQUIRE(batch && batch->isEnabled());
    emit document->attachmentProgress(5,6);
    REQUIRE(status->text().contains("83%"));
    QFile part(document->part);
    REQUIRE(part.open(QIODevice::WriteOnly) && part.write("abcdef") == 6);
    part.close();
    document->pendingDownload({{"ok",true}});
    waitUntil([&] { return !completed.isEmpty(); });
    REQUIRE(!page.property("sessionBusyDiagnostics").toBool());
    REQUIRE(batch->isEnabled() && !status->text().contains("83%"));
    REQUIRE(completed["data"].toObject()["files"].toArray().size() == 1);
}

static void checkListingFinishesLast(const Json &issue, QTcpSocket *&heldList)
{
    DiagnosticDownloadWidget page;
    auto *document = new SlowDocument;
    page.createDocumentPeer = [document] { return document; };
    page.show();
    waitUntil([&] { return heldList != nullptr; });
    Json result;
    page.dispatch(issue,[&](const Json &reply) { result = reply; });
    waitUntil([&] { return bool(document->pendingRead); });
    document->pendingRead({{"ok",false},{"code","access_denied"},{"message","denied"}}, {});
    waitUntil([&] { return !result.isEmpty(); });
    REQUIRE(result["error"].toObject()["code"] == "access_denied");
    REQUIRE(page.property("sessionBusyDiagnostics").toBool());
    REQUIRE(!page.findChild<QDateEdit *>()->isEnabled());
    heldList->write("HTTP/1.1 404 Missing\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
    heldList->disconnectFromHost();
    waitUntil([&] { return !page.property("sessionBusyDiagnostics").toBool(); });
    REQUIRE(page.findChild<QDateEdit *>()->isEnabled());
    REQUIRE(page.findChild<QLabel *>("diagnosticsStatus")->text().contains("access_denied"));
    bool listFailed = false;
    for (auto *label : page.findChildren<QLabel *>())
        listFailed |= label->text().contains("daily_unavailable");
    REQUIRE(listFailed);
}

int main(int argc, char **argv)
{
    QApplication app(argc,argv);
    app.setQuitOnLastWindowClosed(false);
    try {
        if (app.arguments().size() == 2) {
            DiagnosticDownloadWidget widget;
            widget.createDocumentPeer = [] { return new WecomBrowser; };
            QTimer::singleShot(0,&widget,[&] {
                widget.dispatch({{"protocolVersion",1},{"action","issue"},{"number",app.arguments()[1]},
                                 {"attachmentsOnly",true},{"personalOnly",true}},[&](const Json &result) {
                    const auto data = result["data"].toObject();
                    qInfo() << "issue lookup" << result["ok"] << result["error"].toObject()["code"]
                            << "files" << data["files"].toArray().size();
                    app.exit(result["ok"].toBool() && data["attachmentErrors"].toArray().isEmpty() ? 0 : 1);
                });
            });
            return app.exec();
        }
        const Json issue{{"protocolVersion",1},{"action","issue"},{"number","123"},{"attachmentsOnly",true},{"personalOnly",true}};
        auto unsafe = issue;
        unsafe["personalOnly"]=false;
        REQUIRE(DiagnosticDownloads::execute(unsafe)["error"].toObject()["code"]=="invalid_request");
        REQUIRE(DiagnosticDownloads::execute(issue)["error"].toObject()["code"]=="login_required");
        int reads = 0;
        bool duplicate = false, invalidFile = false;
        const PersonalRequest session = [&](const Json &op) -> Json {
            REQUIRE(op["url"]==issueUrl);
            if (op["action"]=="schema") {
                return {{"ok",true},{"revision",7},{"fields",QJsonArray{
                    Json{{"id","no"},{"name",QStringLiteral("问题编号")}},
                    Json{{"id","file"},{"name",QStringLiteral("文件")}},
                    Json{{"id","mobile"},{"name",QStringLiteral("用户昵称/手机号")}},
                    Json{{"id","pass"},{"name",QStringLiteral("账号密码备注")}},
                    Json{{"id","created"},{"name",QStringLiteral("创建时间")}}}}};
            }
            ++reads;
            REQUIRE(op["action"]=="read" && op["match"].toObject()["text"]=="123");
            REQUIRE(op["match"].toObject()["fieldId"]=="no" && op["minRevision"].toInt()==7);
            REQUIRE(!op["fieldIds"].toArray().contains("pass"));
            REQUIRE(!op["fieldIds"].toArray().contains("mobile"));
            const Json file{{"name","../sample.zip"},{"fileUrl","*ss*opaque"},{"size",4}};
            const Json cells{{"no",Json{{"text","123"}}},{"file",Json{{"value",invalidFile ? QJsonArray{file} : QJsonArray{}}}},
                       {"mobile",Json{{"text","13800000000"}}},{"created",Json{{"value",1797228000000.0}}}};
            const Json record{{"recordId","row1"},{"values",cells}};
            return {{"ok",true},{"records",duplicate ? QJsonArray{record,record} : QJsonArray{record}},
                    {"nextOffset",QJsonValue::Null}};
        };
        const auto info = DiagnosticDownloads::execute(issue,{},session)["data"].toObject();
        REQUIRE(reads==1 && info["recordId"]=="row1");
        REQUIRE(info["files"].toArray().isEmpty() && info["attachmentErrors"].toArray().isEmpty());
        REQUIRE(info["feedback"].toObject()["code"]=="deferred" && !info["complete"].toBool());
        REQUIRE(!QJsonDocument(info).toJson().contains("13800000000"));
        REQUIRE(!QJsonDocument(info).toJson().contains("*ss*"));
        duplicate = true;
        REQUIRE(DiagnosticDownloads::execute(issue,{},session)["error"].toObject()["code"]=="issue_not_unique");
        REQUIRE(reads==2);
        duplicate = false;
        invalidFile = true;
        const auto failed = DiagnosticDownloads::execute(issue,{},session)["data"].toObject();
        REQUIRE(failed["files"].toArray().isEmpty() && failed["attachmentErrors"].toArray().size()==1);
        REQUIRE(QDir(failed["folder"].toString()).entryList(QDir::AllEntries|QDir::NoDotAndDotDot).isEmpty());
        const PersonalRequest denied = [](const Json &) -> Json { return {{"ok",false},{"code","access_denied"}}; };
        REQUIRE(DiagnosticDownloads::execute(issue,{},denied)["error"].toObject()["code"]=="access_denied");
        const Json manual{{"protocolVersion",1},{"action","manual"},{"number","123"}};
        REQUIRE(DiagnosticDownloads::execute(manual,{},denied)["error"].toObject()["code"]=="access_denied");
        try { attachmentRequest(QUrl("https://doc.weixin.qq.com.example.invalid/file")); REQUIRE(false); }
        catch (const Failure &e) { REQUIRE(e.code=="invalid_attachment"); }
        REQUIRE(!attachmentRequest(QUrl("https://wdcdn.qpic.cn/example")).hasRawHeader("Cookie"));
        const auto name = QStringLiteral("备 份.zip");
        const auto address = attachmentUrl("*ss*a+b/c==",name);
        REQUIRE(address.path()=="/webdisk/download" && address.host()=="doc.weixin.qq.com");
        REQUIRE(address.toEncoded().contains("store_id=*ss*a%2Bb%2Fc%3D%3D"));
        REQUIRE(QUrlQuery(address).queryItemValue("name",QUrl::FullyDecoded)==name);
        const QUrl object("https://shfront.wxwork.qq.com/downloadobject?fileid=test&filename=a.zip");
        REQUIRE(WecomAttachment::document(address));
        const QString agentBase = "https://doc.weixin.qq.com/diskagent/download?scene=web&agent_code=";
        const QString ticket(36,'a');
        const QUrl agent(agentBase+ticket);
        REQUIRE(WecomAttachment::allowedRedirect(address,agent,name));
        REQUIRE(WecomAttachment::allowedRedirect(address,object,"a.zip"));
        REQUIRE(!WecomAttachment::allowedRedirect(address,agent,"other.xls"));
        REQUIRE(!WecomAttachment::allowedRedirect(agent,agent,name));
        REQUIRE(!WecomAttachment::allowedRedirect(object,agent,name));
        REQUIRE(!WecomAttachment::document(agent) && !WecomAttachment::fileObject(agent,name));
        REQUIRE(!WecomAttachment::downloadAgent(QUrl(agentBase)));
        REQUIRE(!WecomAttachment::downloadAgent(QUrl(agentBase+ticket+"&agent_code=second")));
        REQUIRE(!WecomAttachment::downloadAgent(QUrl(agentBase+ticket+"&scene=web")));
        REQUIRE(!WecomAttachment::downloadAgent(QUrl(agentBase+ticket+"#frag")));
        REQUIRE(!WecomAttachment::downloadAgent(QUrl(agent.toString().replace("web","preview"))));
        REQUIRE(!WecomAttachment::downloadAgent(QUrl(agent.toString().replace("https:","http:"))));
        REQUIRE(!WecomAttachment::downloadAgent(QUrl(agent.toString().replace(".com/",".com.invalid/"))));
        REQUIRE(!WecomAttachment::downloadAgent(QUrl(agent.toString().replace(".com/",".com:8443/"))));
        const auto encoded = QString::fromLatin1(QUrl::toPercentEncoding(name));
        const auto disposition = QStringLiteral("attachment; filename=\"%1\"; filename*=utf-8''%1").arg(encoded);
        REQUIRE(WecomAttachment::agentDispositionMatches(disposition,name));
        REQUIRE(WecomAttachment::agentDispositionMatches(QString(disposition).replace("%20","+"),name));
        REQUIRE(WecomAttachment::agentDispositionMatches("attachment; filename=a%2Bb+(2).zip","a+b (2).zip"));
        REQUIRE(!WecomAttachment::agentDispositionMatches("attachment; filename=a%2Bb.zip","a b.zip"));
        REQUIRE(!WecomAttachment::agentDispositionMatches(disposition,"different.xls"));
        REQUIRE(!WecomAttachment::agentDispositionMatches(disposition+"; filename=bad.zip",name));
        REQUIRE(!WecomAttachment::agentDispositionMatches("attachment; filename=a.xls; filename*=utf-8''b.xls","a.xls"));
        REQUIRE(!WecomAttachment::agentDispositionMatches("inline; filename=a.xls","a.xls"));
        REQUIRE(!WecomAttachment::agentDispositionMatches("attachment","a.xls"));
        REQUIRE(WecomAttachment::fileObject(object,"a.zip"));
        REQUIRE(!WecomAttachment::fileObject(object,"b.zip"));
        REQUIRE(!WecomAttachment::fileObject(QUrl(object.toString()+"&filename=a.zip"),"a.zip"));
        REQUIRE(!WecomAttachment::fileObject(QUrl("https://shfront.wxwork.qq.com.example.invalid/downloadobject?fileid=x&filename=a.zip"),"a.zip"));
        REQUIRE(!WecomAttachment::fileObject(QUrl("http://shfront.wxwork.qq.com/downloadobject?fileid=x&filename=a.zip"),"a.zip"));
        REQUIRE(!WecomAttachment::fileObject(QUrl("https://shfront.wxwork.qq.com:8443/downloadobject?fileid=x&filename=a.zip"),"a.zip"));
        REQUIRE(!WecomAttachment::fileObject(QUrl("https://shfront.wxwork.qq.com/other?fileid=x&filename=a.zip"),"a.zip"));
        REQUIRE(!WecomAttachment::document(QUrl("https://user@doc.weixin.qq.com/webdisk/download")));
        REQUIRE(!WecomAttachment::document(QUrl("https://doc.weixin.qq.com/webdisk/download#fragment")));
        try { attachmentRequest(object); REQUIRE(false); }
        catch (const Failure &e) { REQUIRE(e.code=="invalid_attachment"); }
        try { attachmentRequest(address); REQUIRE(false); }
        catch (const Failure &e) { REQUIRE(e.code=="invalid_attachment"); }
        try { attachmentUrl("https://doc.weixin.qq.com/webdisk/download",name); REQUIRE(false); }
        catch (const Failure &e) { REQUIRE(e.code=="invalid_attachment"); }
        // Only the internally selected record can start a native download. Exercise the
        // worker's staging and publication rules without cookies or real customer files.
        auto injection = issue;
        injection["action"]="downloadAttachment";
        injection["temporaryPath"]="arbitrary";
        REQUIRE(DiagnosticDownloads::execute(injection,{},session)["error"].toObject()["code"]=="invalid_request");
        const QByteArray workbook = "\xef\xbb\xbf<html xmlns:x=\"urn:schemas-microsoft-com:office:excel\">"
            "<head><meta name=\"ProgId\" content=\"Excel.Sheet\"></head><body>"
            + QByteArray(1800,' ') + "<x:ExcelWorkbook></x:ExcelWorkbook>"
            "<TABLE><TR><TD>1</TD></TR></TABLE></body></html>";
        const auto checkDocument = [&](const QString &filename, const QByteArray &payload, bool accepted) {
            QTemporaryDir dir;
            REQUIRE(dir.isValid());
            const auto path = dir.filePath(filename);
            const PersonalRequest send = [&](const Json &op) -> Json {
                QFile part(op["temporaryPath"].toString());
                REQUIRE(part.open(QIODevice::WriteOnly) && part.write(payload)==payload.size());
                return {{"ok",true}};
            };
            try {
                downloadInBrowser(send,attachmentUrl("*ss*sample",filename),filename,payload.size(),dir.path(),path);
                QFile saved(path);
                REQUIRE(accepted && saved.open(QIODevice::ReadOnly) && saved.readAll()==payload);
            } catch (const Failure &e) {
                REQUIRE(!accepted && e.code=="invalid_file" && !QFile::exists(path));
            }
        };
        checkDocument(QStringLiteral("凭证 2023.XLS"),workbook,true);
        checkDocument("other.xlsx",workbook,false);
        checkDocument("login.xls","<!DOCTYPE html><html><form>login</form></html>",false);
        checkDocument("error.xls","<html><table><tr><td>error</td></tr></table></html>",false);
        checkDocument("short.xls",workbook.left(1900),false);
        checkDocument("active.xls",QByteArray(workbook).replace("<body>","<body><script></script>"),false);
        REQUIRE(WecomAttachment::plausibleDownloadSize(-1,835820,false));
        REQUIRE(WecomAttachment::plausibleDownloadSize(0,835820,true));
        REQUIRE(WecomAttachment::plausibleDownloadSize(835820,835820,false));
        REQUIRE(WecomAttachment::plausibleDownloadSize(42000,835820,true));
        REQUIRE(!WecomAttachment::plausibleDownloadSize(42000,835820,false));
        REQUIRE(!WecomAttachment::plausibleDownloadSize(WecomAttachment::MaxBytes+1,835820,true));
        checkDocument("log.txt","2026-12-18 [info] ok",true);
        checkDocument("log.txt","<html>login</html>",false);
        int downloadsRequested = 0;
        const PersonalRequest browser = [&](const Json &op) -> Json {
            if (op["action"]=="schema") return session(op);
            if (op["action"]=="read") {
                auto row = session(op)["records"].toArray().first().toObject();
                auto cells = row["values"].toObject();
                QJsonArray samples;
                for (const auto &fileName : {"a.zip","short.Lst","html.BA_","bad.zip","rejected.BA_","last.BA_"})
                    samples.append(Json{{"name",fileName},{"fileUrl","*ss*private"},{"size",6}});
                cells["file"]=Json{{"value",samples}};
                row["values"]=cells;
                return {{"ok",true},{"records",QJsonArray{row}},{"nextOffset",QJsonValue::Null}};
            }
            REQUIRE(op["action"]=="downloadAttachment" && op["expected"].toInt()==6);
            ++downloadsRequested;
            const auto fileName = op["name"].toString();
            REQUIRE(QUrl(op["address"].toString())==attachmentUrl("*ss*private",fileName));
            QFile part(op["temporaryPath"].toString());
            REQUIRE(!part.exists() && part.open(QIODevice::WriteOnly));
            if (fileName=="rejected.BA_") {
                part.write("partial");
                return WecomAttachment::failure("download","attachment_failed","failed",400,"-5103009");
            }
            part.write(fileName=="short.Lst" ? "x" : fileName=="html.BA_" ? "<html>" :
                       fileName=="a.zip" ? "PK\x03\x04xx" : "abcdef");
            return {{"ok",true}};
        };
        const auto mixed = DiagnosticDownloads::execute(issue,{},browser)["data"].toObject();
        const auto saved = mixed["files"].toArray(), rejected = mixed["attachmentErrors"].toArray();
        REQUIRE(downloadsRequested==6 && saved.size()==2 && rejected.size()==4);
        REQUIRE(saved.first().toObject()["bytes"].toInt()==6);
        REQUIRE(QFileInfo(saved.last().toObject()["path"].toString()).fileName()=="6-last.BA_");
        const auto httpError = rejected.last().toObject();
        REQUIRE(httpError["stage"]=="download" && httpError["httpStatus"].toInt()==400);
        REQUIRE(httpError["businessCode"]=="-5103009" && httpError["index"].toInt()==5);
        REQUIRE(!QJsonDocument(mixed).toJson().contains("*ss*"));
        REQUIRE(QDir(mixed["folder"].toString()).entryList(QDir::AllEntries|QDir::NoDotAndDotDot).size()==2);
        REQUIRE(WecomAttachment::businessError("-5103009"));
        REQUIRE(!WecomAttachment::businessError("0000"));
        REQUIRE(!WecomAttachment::businessError("-5103009 extra"));
        const auto safe = WecomAttachment::failure("download","attachment_failed","error",400,"sensitive-data");
        REQUIRE(!safe.contains("businessCode") && !safe["message"].toString().contains("sensitive-data"));
        Json req{{"protocolVersion",1},{"action","status"}};
        REQUIRE(!DiagnosticDownloads::execute(req)["data"].toObject()["configured"].toBool());
        req["origin"] = "https://example.invalid";
        REQUIRE(!DiagnosticDownloads::execute(req)["ok"].toBool());
        REQUIRE(!DiagnosticDownloads::configure("http://example.invalid","test","password")["ok"].toBool());

        QTcpServer server;
        REQUIRE(server.listen(QHostAddress::LocalHost));
        const auto origin = QString("http://127.0.0.1:%1").arg(server.serverPort());
        const QString producer = "53f98017-662c-414a-a67b-11f9d497ef51";
        const QString event = "16695532-4226-4f0c-8353-a2e5d548c568";
        int logins = 0, downloads = 0, count = 1;
        bool badZip = false;
        bool holdList = false;
        QTcpSocket *heldList = nullptr;
        QObject::connect(&server,&QTcpServer::newConnection,&app,[&] {
            auto *socket = server.nextPendingConnection();
            QObject::connect(socket,&QTcpSocket::readyRead,socket,[&,socket] {
                auto bytes = socket->peek(10000);
                if (!bytes.contains("\r\n\r\n")) return;
                // Qt may send the POST headers and body in different TCP packets.
                const auto bodyStart = bytes.indexOf("\r\n\r\n") + 4;
                const auto length = QRegularExpression("(?i)Content-Length: *([0-9]+)")
                    .match(QString::fromLatin1(bytes.left(bodyStart))).captured(1).toInt();
                if (bytes.size() < bodyStart + length) return;
                auto target = bytes.split(' ').at(1);
                int status = 200;
                Json data;
                QByteArray payload, headers;
                if (target=="/short") {
                    payload="abc";
                } else if (target.endsWith("/auth/login")) {
                    REQUIRE(bytes.contains("Origin: " + origin.toUtf8()));
                    REQUIRE(QJsonDocument::fromJson(bytes.mid(bodyStart)).object()["password"] == "secret_for_test");
                    headers = "Set-Cookie: LEMON_CONSOLE_SESSION=fresh; HttpOnly; Path=/\r\n";
                    data["authenticated"] = true;
                    ++logins;
                } else if (!bytes.contains("LEMON_CONSOLE_SESSION=fresh")) status = 401;
                else if (target.contains("/feedback/daily?")) {
                    if (holdList) {
                        socket->readAll();
                        heldList = socket;
                        return;
                    }
                    const auto day = QUrlQuery(QUrl(QString::fromLatin1(target))).queryItemValue("date");
                    data = {{"date",day},{"items",QJsonArray{Json{{"package_id",QString(64,'c')},
                        {"uploaded_at",day+"T05:00:00Z"},{"source","online"},{"bytes",54}}}}};
                } else if (target.contains("/feedback/manual?")) {
                    REQUIRE(bytes.contains("X-Feedback-Mobile: 13800000000"));
                    REQUIRE(!target.contains("13800000000"));
                    REQUIRE(target.contains("at=2026-12-14T06:00:00Z"));
                    QJsonArray items;
                    for (int i=0; i<count; ++i)
                        items.append(Json{{"package_id",QString(64,i ? 'b' : 'a')},{"uploaded_at","2026-12-14T05:00:00Z"},{"bytes",54}});
                    data["items"] = items;
                } else if (target.contains("/feedback/manual/download?")) {
                    REQUIRE(bytes.contains("X-Feedback-Mobile: 13800000000"));
                    REQUIRE(!target.contains("13800000000"));
                    REQUIRE(target.contains("package_id=" + QByteArray(64,'a')) ||
                            target.contains("package_id=" + QByteArray(64,'b')) ||
                            target.endsWith("?timestamp=20260910000100"));
                    ++downloads;
                    payload = badZip ? QByteArray("<html>") : QByteArray("PK\x03\x04") + QByteArray(50,'x');
                } else if (target.endsWith("/feedback/latest?import_id=task1")) {
                    data = {{"producer_id",producer},{"event_id",event}};
                } else {
                    REQUIRE(target.contains("/feedback/" + event.toUtf8() + "/download?producer_id=" + producer.toUtf8()));
                    ++downloads;
                    payload = badZip ? QByteArray("<html>") : QByteArray("PK\x03\x04") + QByteArray(50,'x');
                }
                if (payload.isEmpty()) payload = QJsonDocument(Json{{"Success",true},{"Data",data}}).toJson();
                socket->readAll();
                socket->write("HTTP/1.1 " + QByteArray::number(status) + " Test\r\nConnection: close\r\n" +
                              headers + "Content-Length: " + QByteArray::number(payload.size()) + "\r\n\r\n" + payload);
                socket->disconnectFromHost();
            });
        });
        {
            QNetworkAccessManager network;
            QSaveFile output(QDir(newFolder("short")).filePath("incomplete.bin"));
            REQUIRE(output.open(QIODevice::WriteOnly));
            try { transfer(network,QNetworkRequest(QUrl(origin+"/short")),{},&output,false,4); REQUIRE(false); }
            catch (const Failure &e) { REQUIRE(e.code=="invalid_file"); }
            output.cancelWriting();
        }
        saveConfig({{"origin",origin},{"username","test"},{"password","secret_for_test"},{"session","expired"}});
        QFile config(configPath());
        REQUIRE(config.open(QIODevice::ReadOnly) && !config.readAll().contains("secret_for_test"));
        config.close();
        Json values{{QStringLiteral("用户昵称/手机号"),"13800000000"},{"importId","task1"},
                    {QStringLiteral("创建时间"),"2026-12-14 14:00:00"}};
        auto result = findFeedback(values,newFolder("test"));
        qInfo() << "saved bytes, login count, download count" << QFileInfo(result["path"].toString()).size() << logins << downloads;
        REQUIRE(QFileInfo(result["path"].toString()).size() == 54 && logins == 1 && downloads == 1);
        count = 2;
        REQUIRE(findFeedback(values,newFolder("test"))["code"] == "ambiguous_match");
        count = 0;
        REQUIRE(findFeedback(values,newFolder("test"))["code"] == "no_match");
        REQUIRE(logins == 1 && downloads == 1);
        count = 2;
        const auto picked = findFeedback(values,newFolder("test"),QString(64,'b'));
        REQUIRE(picked["packageId"].toString() == QString(64,'b') && downloads == 2);
        REQUIRE(findFeedback(values,newFolder("test"),QString(64,'c'))["code"] == "ambiguous_match" && downloads == 2);
        Json direct{{"protocolVersion",1},{"action","manual"},{"fileName",QStringLiteral("13800000000_导账排查文件_20260910000100.zip")}};
        REQUIRE(DiagnosticDownloads::execute(direct)["data"].toObject()["source"] == "manual");
        REQUIRE(downloads == 3);
        direct["fileName"] = QStringLiteral("13800000000_导账排查文件_20260910000100_自动反馈.zip");
        REQUIRE(!DiagnosticDownloads::execute(direct)["ok"].toBool());
        direct["fileName"] = QStringLiteral("13800000000_导账排查文件_20260231000100.zip");
        REQUIRE(!DiagnosticDownloads::execute(direct)["ok"].toBool());
        direct["fileName"] = QStringLiteral("../13800000000_导账排查文件_20260910000100.zip");
        REQUIRE(!DiagnosticDownloads::execute(direct)["ok"].toBool() && downloads == 3);
        REQUIRE(DiagnosticDownloads::execute({{"protocolVersion",1},{"action","download"},{"importId","task1"}})
            ["data"].toObject()["source"] == "automatic");
        REQUIRE(downloads == 4);
        values[QStringLiteral("用户昵称/手机号")] = "13800000000 13900000000";
        try { findFeedback(values,newFolder("test")); REQUIRE(false); }
        catch (const Failure &e) { REQUIRE(e.code == "missing_identity"); }
        values[QStringLiteral("用户昵称/手机号")] = "13800000000";
        count = 1;
        badZip = true;
        const auto folder = newFolder("test");
        try { findFeedback(values,folder); REQUIRE(false); }
        catch (const Failure &e) { REQUIRE(e.code == "invalid_file"); }
        REQUIRE(QDir(folder).entryList(QDir::Files).isEmpty());
        checkBusyPage(issue);
        holdList = true;
        checkListingFinishesLast(issue,heldList);
        REQUIRE(DiagnosticDownloads::forget());
        qInfo() << "Diagnostic downloads tests passed";
    } catch (const Failure &e) { qWarning() << e.code << e.message; return 1; }
    return 0;
}
