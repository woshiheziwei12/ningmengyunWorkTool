#define DIAGNOSTIC_DOWNLOAD_TEST
#include "Common/DiagnosticDownloads.cpp"
#include <QCoreApplication>
#include <QDebug>
#include <QTcpServer>
#include <QTcpSocket>

#define REQUIRE(test) do { if (!(test)) { qCritical("Failed at line %d: %s",__LINE__,#test); std::exit(1); } } while (false)

int main(int argc, char **argv)
{
    QCoreApplication app(argc,argv);
    try {
        if (app.arguments().size() == 2) {
            auto result = DiagnosticDownloads::execute({{"protocolVersion",1},{"action","issue"},{"number",app.arguments()[1]}});
            auto data = result["data"].toObject();
            qInfo() << "issue lookup" << result["ok"] << result["error"] << "files" << data["files"].toArray().size()
                    << data["attachmentErrors"] << "feedback" << data["feedback"].toObject()["code"];
            return result["ok"].toBool() && data["attachmentErrors"].toArray().isEmpty() ? 0 : 1;
        }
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
                if (target.endsWith("/auth/login")) {
                    REQUIRE(bytes.contains("Origin: " + origin.toUtf8()));
                    REQUIRE(QJsonDocument::fromJson(bytes.mid(bodyStart)).object()["password"] == "secret_for_test");
                    headers = "Set-Cookie: LEMON_CONSOLE_SESSION=fresh; HttpOnly; Path=/\r\n";
                    data["authenticated"] = true;
                    ++logins;
                } else if (!bytes.contains("LEMON_CONSOLE_SESSION=fresh")) status = 401;
                else if (target.contains("/feedback/manual?")) {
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
        REQUIRE(DiagnosticDownloads::forget());
        qInfo() << "Diagnostic downloads tests passed";
    } catch (const Failure &e) { qWarning() << e.code << e.message; return 1; }
    return 0;
}
