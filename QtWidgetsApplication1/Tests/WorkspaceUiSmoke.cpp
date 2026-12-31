#include <QtWidgets>
#include <QStandardPaths>
#include <cstdio>
// This offline harness can inspect navigation without adding a login bypass to the app.
#include "QtWidgetsApplication1.h"
#include "functionselectwidget.h"
#include "importpackageuploadwidget.h"
#include "attachmentretrypage.h"
#include "DailyReading.h"
#include "AppVersion.h"
#include "WorkspaceArt.h"
#include "lemoncofighelper.h"
#include "deleteaccountsetwidget.h"
#include "backupaccountsetwidget.h"
#include "subjectconflictdialog.h"
#include "Common/globaldata.h"
#include "Common/LocalToolEndpoint.h"
#include "Common/CaptureBridge.h"
#include "Common/LocalSqlInstances.h"
#include "Common/BakBackupRestorer.h"
#include "Common/PlatformBackupRestore.h"
#include "Common/repairpathsettings.h"
#include "Common/WecomDocumentData.h"
#include "Common/WecomLocalServer.h"
#include "subjectbalanceimportwidget.h"
#include <QLocalSocket>
#include <QTcpServer>
#include <QTcpSocket>
#include <qt_windows.h>

void runSqlInstanceTests();
void runBakRestoreTests();
void runRestoreCompatibilityTests();
void runDatabaseCleanerTests();
void runDatabaseCleanupWidgetTests();
void runCloudBackupRestoreTests();
int runWorkspaceExitTest(const QString &scenario);

static void require(bool condition, const char *message)
{
    if (!condition) { fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}

static void settle()
{
    for (int i = 0; i < 5; ++i) QApplication::processEvents();
}

// The usual WA_DontShowOnScreen smoke window cannot check native visibility.
static int checkTrayRestore()
{
    QStandardPaths::setTestModeEnabled(true);
    GlobalData data;
    QtWidgetsApplication1 window(&data);
    window.show();
    settle();
    auto *tray = window.findChild<QSystemTrayIcon*>();
    require(tray && tray->contextMenu(), "workspace tray menu exists");
    QAction *open = nullptr;
    for (auto *action : tray->contextMenu()->actions())
        if (action->text() == QStringLiteral("打开主窗口")) open = action;
    require(open, "tray open action exists");

    const HWND hwnd = reinterpret_cast<HWND>(window.winId());
    for (bool useMenu : {true, false}) {
        ::ShowWindow(hwnd, SW_HIDE);
        settle();
        require(window.isVisible() && window.windowHandle()->isVisible() && !::IsWindowVisible(hwnd),
            "only the native workspace is hidden");
        if (useMenu) open->trigger();
        else tray->activated(QSystemTrayIcon::Trigger);
        settle();
        require(window.isVisible() && ::IsWindowVisible(hwnd) && !::IsIconic(hwnd),
            useMenu ? "tray menu restores native window" : "tray click restores native window");
    }
    if (QSystemTrayIcon::isSystemTrayAvailable()) {
        window.showMaximized();
        settle();
        require(window.isMaximized() && ::IsZoomed(hwnd), "workspace starts maximized before close");
        window.close();
        settle();
        require(!window.isVisible() && !::IsWindowVisible(hwnd), "close hides maximized workspace");
        open->trigger();
        settle();
        require(window.isMaximized(), "Qt restores maximized state");
        require(::IsWindowVisible(hwnd) && ::IsZoomed(hwnd), "Windows restores maximized state");
    }
    fprintf(stdout, "PASS: tray menu and click restore the native workspace\n");
    return 0;
}

// Exchanges a single JSON request with an isolated workbench test pipe.
static QJsonObject queryWorkspacePipe(const QString &endpoint, const QJsonObject &request, int timeout=5000)
{
    QLocalSocket pipe;
    QElapsedTimer timer;
    timer.start();
    pipe.connectToServer(endpoint);
    while (pipe.state() != QLocalSocket::ConnectedState && timer.elapsed() < 3000) {
        QApplication::processEvents();
        QThread::msleep(1);
    }
    require(pipe.state() == QLocalSocket::ConnectedState, "workspace test pipe accepts connection");
    pipe.write(QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n');
    pipe.flush();
    QByteArray response;
    while (!response.endsWith('\n') && timer.elapsed() < timeout) {
        QApplication::processEvents();
        response += pipe.readAll();
        QThread::msleep(1);
    }
    require(response.endsWith('\n'), "workspace test pipe replies with a complete frame");
    return QJsonDocument::fromJson(response).object();
}

static void verifyImportingRecords(QWidget *page)
{
    auto *hosts = page->findChild<QComboBox*>("comboProfessionalImporterHost");
    auto *button = page->findChild<QPushButton*>("btnQueryImportingRecords");
    auto *log = page->findChild<QTextEdit*>("importPackageUploadLog");
    require(hosts && button && log, "importing records controls exist");

    QTcpServer server;
    require(server.listen(QHostAddress::LocalHost), "loopback importer listens");
    const QString address = QString("http://127.0.0.1:%1").arg(server.serverPort());
    const QJsonArray ids{QUuid::createUuid().toString(QUuid::WithoutBraces), QUuid::createUuid().toString(QUuid::WithoutBraces)};
    QJsonObject body{{"Count", 2}, {"Data", ids}};
    QObject::connect(&server, &QTcpServer::newConnection, &server, [&]() {
        auto *socket = server.nextPendingConnection();
        QObject::connect(socket, &QTcpSocket::readyRead, socket, [socket, &body]() {
            if (!socket->peek(socket->bytesAvailable()).contains("\r\n\r\n")) return;
            const auto headers = socket->readAll().toLower();
            require(headers.startsWith("get /api/accimport/getimportingrecords http/") &&
                !headers.contains("\r\nauthorization:") && !headers.contains("\r\ncookie:"), "anonymous records GET");
            const auto json = QJsonDocument(body).toJson(QJsonDocument::Compact);
            socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: "
                + QByteArray::number(json.size()) + "\r\n\r\n" + json);
            socket->disconnectFromHost();
        });
    });
    const int original = hosts->currentIndex();
    hosts->addItem(address, address);
    hosts->setCurrentIndex(hosts->count() - 1);
    button->click();
    QElapsedTimer timer;
    timer.start();
    while (!button->isEnabled() && timer.elapsed() < 5000) {
        QApplication::processEvents();
        QThread::msleep(1);
    }
    const QString result = log->toPlainText();
    require(result.contains(address) && result.contains(ids.at(0).toString() + "\n" + ids.at(1).toString()),
        "button displays both import IDs from the selected host");

    const QString endpoint = LocalToolEndpoint::name("Packages") + ".test." + QString::number(QCoreApplication::applicationPid());
    const QJsonObject request{{"protocolVersion", LocalToolEndpoint::ProtocolVersion}, {"action", "importing"},
        {"environment", lemoncofighelper::CurrentHttpEnvironment()}, {"importerAddress", address}};
    body = {{"Count", 0}, {"Data", QJsonArray{}}};
    const auto empty = queryWorkspacePipe(endpoint, request).value("data").toObject();
    require(empty.value("count") == QJsonValue(0) && empty.value("importIds") == QJsonValue(QJsonArray{}),
        "CLI bridge returns an empty snapshot");
    body.remove("Data");
    require(queryWorkspacePipe(endpoint, request).value("error").toObject().value("code") == "invalid_response",
        "malformed response cannot appear as an idle service");
    hosts->removeItem(hosts->currentIndex());
    hosts->setCurrentIndex(original);
    log->clear();
}

// Exercises the live workbench session with synthetic values only.
static void verifyDesktopCookie(QtWidgetsApplication1 &window, GlobalData &data)
{
    const QString endpoint = LocalToolEndpoint::name("Auth") + ".test." + QString::number(QCoreApplication::applicationPid());
    QJsonObject request{{"protocolVersion", LocalToolEndpoint::ProtocolVersion}, {"action", "read_cookie"}, {"reveal", true}};
    const auto errorCode = [&]() {
        return queryWorkspacePipe(endpoint, request).value("error").toObject().value("code").toString();
    };
    data.m_strNingMengCookie = "synthetic-desktop-cookie-one";
    require(errorCode() == "auth_required", "logged-out workspace cannot expose a retained Cookie");

    data.m_bLogin = true;
    const auto environment = lemoncofighelper::CurrentHttpEnvironment();
    request["environment"] = environment == "Pro" ? "Dev2" : "Pro";
    require(errorCode() == "environment_mismatch", "mismatched environment cannot read a Cookie");
    request.remove("environment");
    request["reveal"] = "true";
    require(errorCode() == "invalid_request", "invalid reveal value does not expose a Cookie");

    request["reveal"] = false;
    const auto masked = queryWorkspacePipe(endpoint, request).value("data").toObject();
    require(masked.value("ningmengCookie") == QJsonValue("***") && masked.value("revealed") == QJsonValue(false)
        && masked.value("environment") == QJsonValue(environment) && masked.value("source") == QJsonValue("desktop"),
        "desktop Cookie reply defaults to masked and identifies its environment");

    request["reveal"] = true;
    const auto first = queryWorkspacePipe(endpoint, request).value("data").toObject();
    require(first.value("ningmengCookie") == QJsonValue(data.m_strNingMengCookie)
        && first.value("revealed") == QJsonValue(true), "explicit reveal returns the active synthetic Cookie");
    data.m_strNingMengCookie = "synthetic-desktop-cookie-two";
    const auto refreshed = queryWorkspacePipe(endpoint, request).value("data").toObject();
    require(refreshed.value("ningmengCookie") == QJsonValue(data.m_strNingMengCookie), "next request reads the refreshed Cookie");

    window.setEnvironmentSwitching(true);
    require(errorCode() == "busy", "environment switch blocks Cookie reads");
    window.setEnvironmentSwitching(false);
    data.m_bLogin = false;
    data.m_strNingMengCookie.clear();
}

void runJinsuiRestoreTests(const QString& output);

// Opt-in integration on a local instance. Inspect only unless the caller
// explicitly passes the expected ordered list of new business databases.
static int checkQiyou(const QStringList& args)
{
    require(args.size() == 4 || args.size() == 6, "Qiyou instance, input and optional --restore-new names");
    T3SqlConnection db;
    db.server = args.at(2);
    require(LocalSqlInstances::isLocalEndpoint(db.server), "Qiyou local instance");
    db.driver = T3BackupRestorer::availableDrivers().value(0);
    const auto log = [](const QString& s) { qInfo().noquote() << s; };
    auto batch = BakBackupRestorer::readQiyou({db}, args[3], {}, {}, log);
    require(batch.error.isEmpty() && !batch.entries.isEmpty(), qPrintable(batch.error));
    batch = BakBackupRestorer::validateTarget(batch, db, {}, {}, log);
    require(batch.error.isEmpty(), qPrintable(batch.error));
    QStringList names;
    QVector<BakRestoreSelection> selected;
    for (const auto& entry : batch.entries) {
        const auto name = entry.analysis.sets.value(0).databaseName;
        qInfo() << entry.qiyouFileName << name << BakBackupRestorer::sourceVersionText(entry) << entry.analysis.error;
        require(entry.analysis.success && !entry.qiyouFileName.isEmpty(), "Qiyou backup header and compatibility");
        selected.append({names.size(), name});
        names.append(name);
    }
    if (args.size() == 4) return 0;
    const bool repeat = args.at(4) == "--verify-repeat";
    require((repeat || args.at(4) == "--restore-new") && names == args.at(5).split(','), "exact Qiyou database list");
    const auto restored = BakBackupRestorer::restore(db, batch, selected, {}, {}, {}, log);
    require(restored.error.isEmpty() && restored.items.size() == names.size(), qPrintable(restored.error));
    for (const auto& item : restored.items) {
        require(item.success && item.databaseRestored != repeat, qPrintable(item.error));
        QString error;
        const auto rows = PlatformBackupRestore::verify("qiyou3e", db, item.database, &error);
        require(error.isEmpty() && rows.size() == 1, qPrintable(error));
        qInfo() << "Verified picker" << rows;
    }
    return 0;
}

// Exercise the same catalog and account-picker queries as bak recover.
static int checkAisinoA6(const QStringList& args)
{
    require(args.size() == 4 || args.size() == 7, "A6 instance, file and optional operation, database, account");
    T3SqlConnection db;
    db.server = args.at(2);
    require(LocalSqlInstances::isLocalEndpoint(db.server), "A6 local instance");
    db.driver = T3BackupRestorer::availableDrivers().value(0);
    const auto catalog = PlatformBackupRestore::inspect("aisino-a6", args.at(3), {}, db);
    qInfo() << catalog.error << catalog.entries;
    require(catalog.error.isEmpty() && catalog.entries.size() == 1, "one A6 backup set");
    const auto row = catalog.entries.first().toObject();
    require(row["restorable"].toBool() && row["controlDatabase"] == "acc_sys", "A6 native backup");
    if (args.size() == 4) return 0;
    const bool repeat = args.at(4) == "--verify-repeat";
    require((repeat || args.at(4) == "--restore-new") && args.at(5) == row["recommendedDatabase"].toString()
            && args.at(6) == row["accountName"].toString(), "exact A6 database and account label");
    const auto result = catalog.restore(0, args.at(5));
    require(result.error.isEmpty() && result.items.size() == 1, qPrintable(result.error));
    require(result.items.first().success && result.items.first().databaseRestored != repeat, "A6 restore or verify only");
    QString error;
    const auto accounts = PlatformBackupRestore::verify("aisino-a6", db, args.at(5), &error);
    require(error.isEmpty() && accounts.size() == 1 && accounts.first().toObject()["id"] == args.at(5)
            && accounts.first().toObject()["name"] == args.at(6), "exact A6 account picker entry");
    qInfo() << "Verified A6 picker" << accounts;
    return 0;
}

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    app.setApplicationVersion(QStringLiteral(LEMON_VERSION_STRING));
    if (app.arguments().value(1) == "--retry-test") {
        QStandardPaths::setTestModeEnabled(true);
        lemoncofighelper::SetHttpEnvironment("Dev2");
        GlobalData data;
        data.m_bLogin=true;data.m_nUserId=1;data.m_nServiceId=1;data.m_strNingMengCookie="offline";
        QtWidgetsApplication1 window(&data);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.resize(1250,820);window.show();settle();
        auto open=[&](int n){
            require(QMetaObject::invokeMethod(&window,"onFunctionSelected",Qt::DirectConnection,Q_ARG(int,n)),"page entry");
            settle();
        };
        open(10);
        auto *upload=window.findChild<QPushButton*>("btnRetryFromUpload");
        auto *back=window.findChild<QPushButton*>("btnHeaderBack");
        auto *page=window.findChild<QWidget*>("attachmentRetryPage");
        require(upload && upload->isVisible() && back && page,"upload retry link");
        upload->click();settle();
        require(page->isVisible() && !upload->isVisible(),"retry inside stack");
        back->click();settle();
        require(!page->isVisible() && upload->isVisible(),"return to same upload page");
        back->click();settle();
        open(33);
        require(page->isVisible(),"category entry");
        if(app.arguments().size()>3) window.grab().save(app.arguments()[3]);
        QTemporaryDir temp;
        QDir dir(temp.path());
        require(dir.mkpath("ImportResults"),"temporary history");
        QFile log(dir.filePath("ImportResults/sample.txt"));
        require(log.open(QIODevice::WriteOnly),"history open");
        log.write(R"({"Data":{"Id":"00000000-0000-4000-8000-000000000001","AsName":"sample","AsId":42}})");
        log.close();
        const auto endpoint=LocalToolEndpoint::name("Attachments")+".test."+QString::number(app.applicationPid());
        QJsonObject req{{"protocolVersion",1},{"action","find"},{"root",temp.path()},{"environment","Pro"}};
        require(queryWorkspacePipe(endpoint,req)["error"].toObject()["code"]=="environment_mismatch","reject wrong environment");
        req["environment"]="Dev2";
        req["auth"]="forbidden";
        require(queryWorkspacePipe(endpoint,req)["error"].toObject()["code"]=="invalid_request","reject external session");
        req.remove("auth");
        auto valid=[](const QJsonObject &r) {
            auto rows=r["data"].toObject()["records"].toArray();
            return r["ok"].toBool() && rows.size()==1 && rows[0].toObject()["asId"]=="42";
        };
        require(valid(queryWorkspacePipe(endpoint,req,30000)),"desktop pipe reads local record");
        // Only forward this one synthetic, local-only query. Never accept a write on the test endpoint.
        LocalToolServer bridge([&](const QJsonObject &input,LocalToolServer::Reply reply){
            if(input!=req) return reply(LocalToolServer::error("denied","offline"));
            reply(queryWorkspacePipe(endpoint,input,30000));
        },35000,{},&window);
        require(bridge.start(LocalToolEndpoint::name("Attachments"),temp.path()),"temporary CLI bridge");
        QProcess process;
        process.start(app.arguments()[2],{"attachments","find","--http-env","Dev2","--root",temp.path()});
        require(process.waitForStarted(10000),"CLI started");
        QElapsedTimer timer;timer.start();
        while(process.state()!=QProcess::NotRunning && timer.elapsed()<40000) { settle();QThread::msleep(10); }
        require(process.exitCode()==0 && valid(QJsonDocument::fromJson(process.readAllStandardOutput()).object()),"CLI to pipe to desktop to helper");
        back->click();settle();
        require(!page->isVisible() && !upload->isVisible(),"return to category");
        fprintf(stdout,"PASS GUI navigation + environment + local-only pipe + CLI\n");
        return 0;
    }
    if (app.arguments().value(1) == "--package-inspect") {
        QStandardPaths::setTestModeEnabled(true);
        lemoncofighelper::SetHttpEnvironment("Dev2");
        GlobalData data;
        data.m_bLogin=true; data.m_nUserId=1; data.m_nServiceId=1; data.m_strNingMengCookie="offline";
        ImportPackageUploadWidget page(&data);
        page.setAttribute(Qt::WA_DontShowOnScreen);
        page.resize(960,680); page.show(); settle();
        auto *toggle=page.findChild<QCheckBox*>("includePackageAttachments");
        auto *submit=page.findChild<QPushButton*>("submitPackageAttachments");
        require(toggle && submit && !toggle->isChecked() && !submit->isVisible(),"ZIP-only by default");
        toggle->click(); settle();
        require(submit->isVisible() && !submit->isEnabled(),"no upload before inspection");
        QTemporaryDir temp;
        const QString endpoint=LocalToolEndpoint::name("Packages")+".test."+QString::number(app.applicationPid());
        LocalToolServer server([&page](const QJsonObject &msg,LocalToolServer::Reply done) {
            if (msg.value("action")!="inspect") return done(LocalToolServer::error("denied","test"));
            page.handleLocalRequest(msg,done);
        },60000,{},&page);
        require(server.start(endpoint,temp.path()),"isolated pipe");
        QJsonObject request{{"protocolVersion",1},{"action","inspect"},{"input",app.arguments().at(2)},
            {"attachmentRoot",app.arguments().at(3)},{"environment","Pro"}};
        require(queryWorkspacePipe(endpoint,request).value("error").toObject().value("code")=="environment_mismatch","reject wrong env");
        request["environment"]="Dev2";
        const auto response=queryWorkspacePipe(endpoint,request,60000);
        require(response.value("ok").toBool() && response.value("data").toObject().value("available").toInt()==3,"verify through pipe");
        require(!submit->isEnabled(),"pipe cannot authorize GUI upload");
        RepairPathSettings::setInputDir(temp.path());
        QMimeData drag;
        drag.setUrls({QUrl::fromLocalFile(app.arguments().at(2))});
        QDragEnterEvent enter(QPoint(10,10),Qt::CopyAction,&drag,Qt::LeftButton,Qt::NoModifier);
        QApplication::sendEvent(&page,&enter);
        QDropEvent drop(QPointF(10,10),Qt::CopyAction,&drag,Qt::LeftButton,Qt::NoModifier);
        QApplication::sendEvent(&page,&drop);
        QElapsedTimer timer; timer.start();
        while(!submit->isEnabled() && timer.elapsed()<30000) { settle(); QThread::msleep(5); }
        require(submit->isEnabled(),"GUI drop inspected locally");
        toggle->click();
        require(!submit->isEnabled(),"cleared stale preview");
        fprintf(stdout,"PASS: GUI attachment toggle, drop inspection, pipe inspection, wrong environment, stale preview\n");
        return 0;
    }
    if (app.arguments().value(1) == "--tray-restore")
        return checkTrayRestore();
    if (app.arguments().value(1) == "--qiyou" || app.arguments().value(1) == "--aisino-a6") {
        QStandardPaths::setTestModeEnabled(true);
        QSettings::setDefaultFormat(QSettings::IniFormat);
        return app.arguments().at(1) == "--qiyou" ? checkQiyou(app.arguments()) : checkAisinoA6(app.arguments());
    }
    if (argc == 3 && QString::fromLocal8Bit(argv[1]) == "--exit-test")
        return runWorkspaceExitTest(QString::fromLocal8Bit(argv[2]));
    require(argc == 2, "screenshot directory argument");
    const QString output = QString::fromLocal8Bit(argv[1]);
    QDir().mkpath(output);
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, output + "/settings");
    QStandardPaths::setTestModeEnabled(true);
    RepairPathSettings::setInputDir(output + "/sample-input");
    RepairPathSettings::setOutputDir(output + "/sample-output");
    QDir().mkpath(RepairPathSettings::inputDir());
    if (qEnvironmentVariable("JINSUI_ONLY") == "1") { runJinsuiRestoreTests(output); return 0; }
    if (qEnvironmentVariable("DATABASE_CLEANUP_ONLY") == "1") {
        runDatabaseCleanerTests();
        runDatabaseCleanupWidgetTests();
        return 0;
    }
    runCloudBackupRestoreTests();
    if (qEnvironmentVariable("CLOUD_RESTORE_ONLY") == "1") return 0;
    runBakRestoreTests();
    if (qEnvironmentVariable("BAK_RESTORE_ONLY") == "1") return 0;
    runRestoreCompatibilityTests();
    if (qEnvironmentVariable("SQL_RESTORE_COMPATIBILITY_ONLY") == "1") return 0;
    runSqlInstanceTests();
    if (qEnvironmentVariable("RESTORE_MODULE_ONLY") == "1") { runJinsuiRestoreTests(output); return 0; }
    runDatabaseCleanerTests();
    runDatabaseCleanupWidgetTests();
    QSettings savedTheme(QSettings::defaultFormat(), QSettings::UserScope, "LemonCloud", "LemonWorkTool");
    savedTheme.setValue("workspace/theme", "rose");
    GlobalData data;
    data.m_strUserName = QStringLiteral("界面预览");
    QtWidgetsApplication1 window(&data);
    window.setAttribute(Qt::WA_DontShowOnScreen);
    window.show();
    window.resize(1440, 960);
    settle();
    require(window.findChild<WecomLocalServer*>("wecomLocalServer"), "local document API starts with workspace");
    const auto status = queryWorkspacePipe(WecomLocalServer::defaultServerName(),
        {{"protocolVersion", LocalToolEndpoint::ProtocolVersion}, {"action", "status"}});
    require(status.value("ok").toBool(), "workspace serves structured status");
    const auto capturePipe = LocalToolEndpoint::name("Capture") + ".test." + QString::number(QCoreApplication::applicationPid());
    auto captureRequest = [&](const QJsonObject &payload) { return queryWorkspacePipe(capturePipe, payload); };
    const auto captureStatus = captureRequest({{"protocolVersion",1},{"action","status"}});
    require(captureStatus["data"].toObject()["state"]=="idle", "capture pipe starts idle");
    const QJsonObject available{{"protocolVersion",1},{"action","available"}};
    auto openCapture = [&] {
        require(QMetaObject::invokeMethod(&window, "onFunctionSelected", Qt::DirectConnection, Q_ARG(int, 31)), "open capture from desktop");
    };
    openCapture();
    require(captureRequest(available)["data"].toObject()["restore"].toBool() &&
            captureRequest(available)["data"].toObject().isEmpty(), "restore idle tray window once");
    require(!captureRequest({{"protocolVersion",1},{"action","start"},{"pid",int(QCoreApplication::applicationPid())},{"seconds",60}})["ok"].toBool(), "reject legacy timed requests instead of silently extending them");
    require(!captureRequest({{"protocolVersion",1},{"action","export"},{"id","../test"}})["ok"].toBool(), "capture rejects paths");
    auto started = captureRequest({{"protocolVersion",1},{"action","start"},{"pid",int(QCoreApplication::applicationPid())}})["data"].toObject();
    require(!started.contains("seconds") && !started.contains("remaining") && !started["id"].toString().isEmpty(), "capture has no deadline");
    auto offer=captureRequest(available)["data"].toObject();
    require(offer["id"]==started["id"] && offer["state"]=="starting" && !offer["birth"].toString().isEmpty(),"existing window starts without a second prompt");
    require(captureRequest(available)["data"].toObject().isEmpty(),"second window cannot claim request");
    const auto sameTarget=captureRequest({{"protocolVersion",1},{"action","start"},{"pid",int(QCoreApplication::applicationPid())}})["data"].toObject();
    require(sameTarget["id"]==started["id"] && sameTarget["reused"].toBool(),"retry reuses active ticket");
    const QJsonObject exportActive{{"protocolVersion",1},{"action","export"},{"id",started["id"]}};
    require(!captureRequest(exportActive)["ok"].toBool(),"waiting request has no live result");
    const QDir archive(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)+"/LemonCapture/History");
    require(QStandardPaths::isTestModeEnabled() && archive.mkpath("."),"isolated capture history");
    const QString stem=started["id"].toString();
    QFile pending(archive.filePath("ai-"+stem+".json.tmp"));
    require(pending.open(QIODevice::NewOnly|QIODevice::WriteOnly),"new active capture fixture");
    const QByteArray first="[{\"Status\":200}";
    pending.write(first+",\n{\"Sta"); pending.flush();
    const QJsonObject heartbeat{{"protocolVersion",1},{"action","progress"},{"id",started["id"]},{"state","running"},{"count",1},
        {"bytes",QString::number(first.size())}};
    openCapture();
    const auto restoreRunning = captureRequest(heartbeat)["data"].toObject();
    require(restoreRunning["restore"].toBool() && !restoreRunning["stop"].toBool(),"restore tray window without stopping capture");
    auto liveFile=captureRequest(exportActive)["data"].toObject();
    QFile snapshot(liveFile["file"].toString());
    require(liveFile["source"]=="live" && snapshot.open(QIODevice::ReadOnly) && snapshot.readAll()==first+"]","read only complete live records");
    snapshot.close();
    require(captureRequest(exportActive)["data"].toObject()["file"]==liveFile["file"],"reuse one snapshot path");
    require(captureRequest({{"protocolVersion",1},{"action","stop"},{"id",started["id"]}})["ok"].toBool(), "cancel AI capture");
    require(captureRequest(heartbeat)["data"].toObject()["stop"].toBool(),"stop reaches existing helper");
    require(!captureRequest(exportActive)["ok"].toBool(),"stop disables further live reads");
    captureRequest({{"protocolVersion",1},{"action","progress"},{"id",started["id"]},{"state","completed"},{"count",1}});
    pending.close();pending.remove();snapshot.remove();
    const QJsonObject restart{{"protocolVersion",1},{"action","start"},{"pid",int(QCoreApplication::applicationPid())}};
    started = captureRequest(restart)["data"].toObject();
    require(started["id"].toString()!=stem && captureRequest(available)["data"].toObject()["id"]==started["id"], "same helper accepts new session after stop");
    captureRequest({{"protocolVersion",1},{"action","progress"},{"id",started["id"]},{"state","completed"},{"count",0}});
    started = captureRequest(restart)["data"].toObject();
    require(captureRequest({{"protocolVersion",1},{"action","stop"},{"id",started["id"]}})["ok"].toBool() &&
        captureRequest(available)["data"].toObject().isEmpty(), "stop before claim prevents capture");
    captureRequest(restart);
    captureRequest({{"protocolVersion",1},{"action","available"},{"busy",true}});
    require(captureRequest({{"protocolVersion",1},{"action","status"}})["data"].toObject()["state"]=="cancelled", "manual capture blocks assisted capture");
    captureRequest(restart);
    captureRequest(available);
    captureRequest({{"protocolVersion",1},{"action","available"},{"idle",true}});
    require(captureRequest({{"protocolVersion",1},{"action","status"}})["data"].toObject()["state"]=="disconnected", "idle helper recovers from missing completion");
    started=captureRequest(restart)["data"].toObject();
    require(started["state"]=="opening","new capture after dropped report");
    captureRequest({{"protocolVersion",1},{"action","stop"},{"id",started["id"]}});
    const QString recent=QUuid::createUuid().toString(QUuid::Id128);
    const QString expired=QUuid::createUuid().toString(QUuid::Id128);
    auto fixture=[&](QString name, int days) {
        QFile f(archive.filePath(name));
        require(f.open(QIODevice::WriteOnly|QIODevice::NewOnly),"new history fixture");
        f.write("[]"); f.flush();
        require(f.setFileTime(QDateTime::currentDateTimeUtc().addDays(-days),QFileDevice::FileModificationTime),"age fixture");
    };
    {
        CaptureBridge bridge(&window);
        QJsonObject result;
        const auto pid=quint32(QCoreApplication::applicationPid());
        const QJsonObject filtered{{"protocolVersion",1},{"action","export-filtered"}};
        auto save=[&](const QJsonObject &answer){result=answer;};
        bridge.handle(filtered,save,pid);
        require(result.isEmpty() && !bridge.dispatch(available,0)["ok"].toBool(),"only paired helper can collect export");
        const auto ticket=bridge.dispatch(available,pid)["data"].toObject()["exportFiltered"].toString();
        require(!ticket.isEmpty() && bridge.dispatch(available,pid)["data"].toObject().isEmpty(),"single delivery");
        const auto token=QUuid::createUuid().toString(QUuid::Id128);
        QJsonObject done{{"protocolVersion",1},{"action","filtered-result"},{"ticket",ticket},{"count",30000},{"id",token}};
        require(!bridge.dispatch(done,0)["ok"].toBool() && result.isEmpty(),"reject unpaired result");
        QFile output(archive.filePath("manual-"+token+".json"));
        require(output.open(QIODevice::WriteOnly|QIODevice::NewOnly),"filtered fixture");
        output.write("[{}]"); output.close();
        require(bridge.dispatch(done,pid)["ok"].toBool() && result["data"].toObject()["id"]==token &&
                result["data"].toObject()["count"]==30000,"return managed export at expanded record limit");
        output.remove();
        require(!bridge.dispatch(done,pid)["ok"].toBool(),"reject replay");
        bridge.handle(filtered,save,pid);
        done["ticket"]=bridge.dispatch(available,pid)["data"].toObject()["exportFiltered"];
        done["count"]=0;
        require(bridge.dispatch(done,pid)["ok"].toBool() && result["error"].toObject()["code"]=="empty_filter","empty selection");
    }
    fixture("manual-"+recent+".json",6); fixture("ai-"+expired+".json",8); fixture(expired+".json",8);
    captureRequest({{"protocolVersion",1},{"action","history"}});
    require(!archive.exists("ai-"+expired+".json") && archive.exists(expired+".json"),"remove only expired managed exports");
    require(captureRequest({{"protocolVersion",1},{"action","export"},{"id",recent}})["ok"].toBool(),"resolve recent export");
    QFile::remove(archive.filePath("manual-"+recent+".json")); QFile::remove(archive.filePath(expired+".json"));
    const auto diagnostics = LocalToolEndpoint::name("Diagnostics") + ".test." + QString::number(QCoreApplication::applicationPid());
    const auto settings = queryWorkspacePipe(diagnostics, {{"protocolVersion",1},{"action","status"}});
    require(settings["ok"].toBool() && settings["data"].toObject().keys() == QStringList{"configured"},
            "diagnostics pipe discloses configuration status only");
    const auto unsafe = queryWorkspacePipe(diagnostics, {{"protocolVersion",1},{"action","download"},
        {"importId","example"},{"origin","https://invalid.example"}});
    require(unsafe["error"].toObject()["code"] == "invalid_request", "diagnostics pipe rejects host overrides");
    require(!window.findChild<QWidget*>("wecomDocumentPage"), "status does not instantiate document page or browser");
    verifyDesktopCookie(window, data);
    auto capture = [&](const QString &name) {
        settle();
        require(window.grab().save(output + "/" + name + ".png"), "save screenshot");
    };
    auto *catalog = window.findChild<FunctionSelectWidget*>();
    auto *mainStack = window.findChild<QStackedWidget*>("mainStack");
    require(catalog, "catalog exists");
    auto *storyTitle = catalog->findChild<QLabel*>("labelFuncTitle");
    auto *storyText = catalog->findChild<QLabel*>("workspaceSummary");
    auto *homeSearch = catalog->findChild<QLineEdit*>("toolSearch0");
    require(storyTitle && storyText && homeSearch, "daily reading and search on home page");
    QSet<QString> readings;
    for (int day = 0; day < 100; ++day) {
        const auto story = DailyReading::forDate(QDate(2023, 12, 26).addDays(day));
        require(!story.title.isEmpty() && !story.text.isEmpty(), "daily reading has title and body");
        readings.insert(story.text);
    }
    require(readings.size() == 100, "distinct daily readings across New Year and leap day");
    auto checkReading = [&]() {
        const auto today = DailyReading::forDate(QDate::currentDate());
        require(storyTitle->text() == today.title && storyText->text().remove('\n') == today.text,
            "workspace shows today's reading across themes and sizes");
        require(storyText->width() == homeSearch->width()
            && storyText->heightForWidth(storyText->width()) <= storyText->height()
            && storyTitle->geometry().bottom() < storyText->y()
            && storyText->geometry().bottom() < homeSearch->y(), "daily text fits above search");
    };
    require(catalog->findChildren<QPushButton*>(QString(), Qt::FindDirectChildrenOnly).isEmpty(),
        "all cards owned by category canvases, no floating cards");
    auto *theme = window.findChild<QPushButton*>("btnTheme");
    require(theme && theme->menu() && theme->menu()->actions().size() == 3, "three workspace themes");
    require(theme->text().contains(QStringLiteral("少女公主")), "window restores saved theme on launch");
    auto switchTheme = [&](int index) {
        auto *action = theme->menu()->actions().at(index);
        action->trigger();
        settle();
        require(action->isChecked() && theme->text().endsWith(action->text())
            && window.property("workspaceTheme").toInt() == index, "theme applied in place");
        QSettings settings(QSettings::defaultFormat(), QSettings::UserScope, "LemonCloud", "LemonWorkTool");
        require(settings.value("workspace/theme").toString() == QStringList{"jade", "orbit", "rose"}.at(index),
            "theme persisted to isolated settings");
    };
    for (int index : {0, 2, 1}) {
        window.resize(1240, 780);
        switchTheme(index);
        capture(QString("home-%1").arg(index));
        checkReading();
        auto *last = catalog->findChild<QPushButton*>("categoryCard5");
        require(last && last->isVisible() && last->mapTo(&window, last->rect().bottomRight()).y() < window.height(),
            "all five categories visible at default size");
        window.resize(800, 480);
        capture(QString("compact-%1").arg(index));
        checkReading();
        for (auto *card : catalog->findChildren<QPushButton*>()) {
            if (card->property("quickAccess").toBool())
                require(card->isVisible() && card->mapTo(&window, card->rect().bottomRight()).y() < window.height(),
                    "all shortcuts fit in compact workspace");
        }
        require(window.size() == QSize(800, 480), "themes support compact navigation");
        window.resize(1440, 960);
    }
    require(!window.styleSheet().contains('@') && !QPixmap(":/Resource/Images/chevron-ice.xpm").isNull()
        && !QPixmap(":/Resource/Images/chevron-plum.xpm").isNull(), "stylesheet resolved and native chevrons available");
    auto *menu = theme->menu();
    menu->setAttribute(Qt::WA_DontShowOnScreen);
    menu->popup(theme->mapToGlobal(QPoint(0, theme->height())));
    settle();
    require(menu->grab().save(output + "/theme-menu.png"), "save theme menu");
    menu->hide();
    capture("00-workspace");
    QSet<int> ids;
    const int counts[] = {0, 6, 7, 5, 4, 5};
    require(FunctionSelectWidget::categoryForFunction(32) == 1, "cloud restore under cloud accounts");
    require(FunctionSelectWidget::categoryForFunction(31)==5, "capture under query and sessions");
    auto *pages = catalog->findChild<QStackedWidget*>("categoryPages");
    for (int category = 1; category <= 5; ++category) {
        window.findChild<QPushButton*>(QString("navCategory%1").arg(category))->click();
        settle();
        require(catalog->currentCategory() == category, "sidebar switches category page");
        int count = 0;
        for (auto *button : pages->currentWidget()->findChildren<QPushButton*>()) {
            const int id = button->property("functionId").toInt();
            if (!id) continue;
            require(FunctionSelectWidget::categoryForFunction(id) == category, "tool in correct category");
            if (id == 32) {
                bool mentionsZip = false;
                for (auto *label : button->findChildren<QLabel*>())
                    if (label->property("cardDescription").toBool()) mentionsZip = label->text().contains("ZIP");
                require(mentionsZip, "cloud restore card describes ZIP instead of local database formats");
            }
            require(!ids.contains(id), "no duplicate category entry");
            ids.insert(id);
            ++count;
        }
        require(count == counts[category], "expected category tool count");
        capture(QString("0%1-category").arg(category));
    }
    require(ids.size() == 27 && ids.contains(33) && ids.contains(30) && ids.contains(31) && ids.contains(32) && !ids.contains(4), "27 tools including attachment retry");
    require(ids.contains(20) && !ids.contains(19) && !ids.contains(22) && !ids.contains(25)
        && !ids.contains(26) && !ids.contains(27), "old restore cards merged into a single entry");
    window.findChild<QPushButton*>("btnSidebarHome")->click();
    auto *search = catalog->findChild<QLineEdit*>("toolSearch0");
    search->setText("json");
    settle();
    int matches = 0;
    for (auto *button : pages->currentWidget()->findChildren<QPushButton*>())
        if (button->property("functionId").isValid() && button->isVisible()) {
            ++matches;
            const int id = button->property("functionId").toInt();
            require(id == 8 || id == 28, "case-insensitive global search includes JSON export tool");
        }
    require(matches == 2, "global search finds JSON query and Wecom JSON export");
    capture("06-search");
    switchTheme(2);
    require(search->text() == "json" && catalog->currentCategory() == 0, "theme retains query");
    capture("rose-search");
    switchTheme(1);
    search->setText(QStringLiteral("截取指定年度数据"));
    settle();
    require(pages->currentWidget()->findChild<QLabel*>("emptySearchState")->isVisible(), "empty search feedback");
    search->clear();
    catalog->findChild<QPushButton*>("categoryCard2")->click();
    require(catalog->currentCategory() == 2, "dashboard category card navigation");
    auto *categorySearch = catalog->findChild<QLineEdit*>("toolSearch2");
    categorySearch->setText(QStringLiteral("空"));
    window.findChild<QPushButton*>("navCategory3")->click();
    window.findChild<QPushButton*>("navCategory2")->click();
    require(categorySearch->text() == QStringLiteral("空"), "category search preserved on return");
    categorySearch->clear();
    window.findChild<QPushButton*>("btnHeaderBack")->click();
    require(catalog->currentCategory() == 0, "top bar returns to dashboard");
    catalog->findChild<QPushButton*>("btnBackupRestoreShortcut")->click();
    require(mainStack->currentWidget() != catalog, "dashboard shortcut opens tool");
    auto *backPage = qobject_cast<QScrollArea*>(mainStack->currentWidget())->widget();
    switchTheme(0);
    capture("jade-restore");
    switchTheme(2);
    require(qobject_cast<QScrollArea*>(mainStack->currentWidget())->widget() == backPage, "theme retains tool instance");
    capture("rose-restore");
    switchTheme(1);
    require(QMetaObject::invokeMethod(backPage, "backToMain"), "tool back signal connected");
    require(catalog->currentCategory() == 4 && mainStack->currentWidget() == catalog,
        "shortcut returns to owning category");

    // Local page navigation: no processing, clipboard access, upload, deletion or cloud requests.
    for (int id : {3, 5, 6, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 25, 26, 27, 28, 29, 30}) {
        require(QMetaObject::invokeMethod(&window, "onFunctionSelected", Qt::DirectConnection, Q_ARG(int, id)), "open tool route");
        settle();
        auto *scroll = qobject_cast<QScrollArea*>(mainStack->currentWidget());
        require(scroll && scroll->widget(), "tool page has scrolling container");
        if (id == 10) verifyImportingRecords(scroll->widget());
        if (id == 30) {
            auto *secret = scroll->widget()->findChild<QLineEdit*>("diagnosticsPassword");
            require(secret && secret->echoMode() == QLineEdit::Password && secret->text().isEmpty(),
                    "saved diagnostic credentials never populate password field");
        }
        if (id == 29) {
            require(scroll->widget()->findChild<QPushButton*>("btnConvertCounterparty")
                && scroll->widget()->findChild<QTextEdit*>("counterpartyConversionLog"), "counterparty conversion page wired");
            scroll->widget()->setProperty("sessionBusyCounterpartyConversion", true);
            require(window.hasActiveTasks(), "counterparty conversion blocks environment switching while active");
            scroll->widget()->setProperty("sessionBusyCounterpartyConversion", false);
        }
        if (id == 20) {
            auto* software = scroll->widget()->findChild<QComboBox*>("restoreSoftware");
            require(software && software->currentData().toInt() == 19, "reopening unified entry preserves selected software");
            software->setCurrentIndex(software->findData(33));
            settle();
            auto* lixin = scroll->widget()->findChild<QWidget*>("lixinRestorePage");
            require(lixin && lixin->findChild<QPushButton*>("lixinConvert"), "Lixin MDB converter available");
            lixin->setProperty("sessionBusyLixin", true);
            require(!software->isEnabled() && window.hasActiveTasks(), "Lixin conversion blocks switching");
            lixin->setProperty("sessionBusyLixin", false);
            capture("tool-lixin");
            software->setCurrentIndex(software->findData(34));
            settle();
            auto* qiyou = scroll->widget()->findChild<QWidget*>("qiyouRestorePage");
            auto* local = qiyou ? qiyou->findChild<QComboBox*>("bakTargetServer") : nullptr;
            require(local && local->property("localOnly").toBool() && local->findData("192.168.1.211") < 0,
                    "Qiyou restores locally only");
            capture("tool-qiyou");
            require(software->findData(28) >= 0, "XinZhongDa is available in unified restore entry");
            software->setCurrentIndex(software->findData(28));
            settle();
            require(scroll->widget()->findChild<QTableWidget*>("xzdYears"), "XinZhongDa annual snapshot selector exists");
            capture("tool-xzd");
            window.resize(800, 480);
            settle();
            require(window.width() == 800 && window.height() == 480, "XinZhongDa supports small window");
            capture("small-xzd");
            window.resize(1440, 960);
            require(software->findData(29) >= 0, "generic BAK restore is available in unified entry");
            software->setCurrentIndex(software->findData(29));
            settle();
            require(scroll->widget()->findChild<QTableWidget*>("bakEntries"), "generic BAK per-file version table exists");
            capture("tool-bak");
            window.resize(800, 480);
            settle();
            require(window.width() == 800 && window.height() == 480, "generic BAK supports small window");
            capture("small-bak");
            window.resize(1440, 960);
            software->setCurrentIndex(software->findData(20));
            settle();
        }
        if (id == 21) {
            auto* target = scroll->widget()->findChild<QComboBox*>("cleanupTarget");
            auto* remove = scroll->widget()->findChild<QPushButton*>("cleanupDelete");
            auto* table = scroll->widget()->findChild<QTableWidget*>("cleanupDatabases");
            require(target && target->count() == qMax(1, LocalSqlInstances::discover().size()) + 1 && !target->isEditable(), "discovered local instances and fixed remote target");
            require(remove && !remove->isEnabled(), "delete disabled without inspected database list");
            require(scroll->widget()->findChildren<QLineEdit*>().isEmpty(), "no password or server text input");
            target->setCurrentIndex(1);
            require(table->rowCount() == 0 && !remove->isEnabled(), "switching target clears plan without opening connection");
            target->setCurrentIndex(0);
        }
        capture(QString("tool-%1").arg(id, 2, 10, QLatin1Char('0')));
        window.resize(800, 480);
        settle();
        require(window.width() == 800 && window.height() == 480, "tool does not force oversized window");
        require(scroll->widget()->size().height() >= scroll->viewport()->height(), "small window content accessible");
        if (id == 8 || id == 18 || id == 19 || id == 20 || id == 21 || id == 22 || id == 23 || id == 24 || id == 25 || id == 26 || id == 27 || id == 28 || id == 29) capture(QString("small-%1").arg(id));
        if (id == 28) {
            auto *selector = scroll->widget()->findChild<QComboBox*>("wecomDocumentSelector");
            require(selector && selector->count() > 0, "document dropdown starts with a saved choice");
            auto *popup = selector->view()->window();
            popup->setAttribute(Qt::WA_DontShowOnScreen);
            selector->showPopup();
            settle();
            const auto index = selector->model()->index(selector->currentIndex(), selector->modelColumn());
            require(selector->view()->visualRect(index).height() >= 36, "document popup has a readable row height");
            auto preview = window.grab();
            QPainter painter(&preview);
            painter.drawPixmap(window.mapFromGlobal(popup->mapToGlobal(QPoint())), popup->grab());
            painter.end();
            require(preview.save(output + "/wecom-document-popup.png"), "save opened document popup");
            selector->hidePopup();
        }
        require(QMetaObject::invokeMethod(&window, "onBackToMain"), "back route");
        require(catalog->currentCategory() == FunctionSelectWidget::categoryForFunction(id), "back returns to owning category");
        require(mainStack->currentWidget() == catalog, "back shows catalog");
        window.resize(1440, 960);
    }
    // The balance page queries requirements on entry; supply loopback data instead of a cloud host.
    {
        QTcpServer server;
        require(server.listen(QHostAddress::LocalHost), "balance requirements loopback listener");
        const QJsonArray rules{QJsonObject{{"softwareId", 99999}, {"softwareName", "Template"},
            {"subjectStatus", 3}, {"trialBalanceStatus", 1}, {"voucherStatus", 2}, {"remark", ""}}};
        const auto body = QJsonDocument(QJsonObject{{"state", 1000}, {"data", rules}}).toJson();
        QObject::connect(&server, &QTcpServer::newConnection, &server, [&server, body]() {
            auto *socket = server.nextPendingConnection();
            QObject::connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            QObject::connect(socket, &QTcpSocket::readyRead, socket, [socket, body]() {
                const auto request = socket->property("request").toByteArray() + socket->readAll();
                socket->setProperty("request", request);
                if (!request.contains("\r\n\r\n") || socket->property("handled").toBool()) return;
                require(request.startsWith("GET /api/ImportFromOther/GetSoftwareFileRequirements "), "only requirements GET permitted");
                socket->setProperty("handled", true);
                socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: "
                    + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
                socket->disconnectFromHost();
            });
        });
        auto *requirements = new BalanceImportRequirements(&window, output + "/requirements");
        requirements->load("http://127.0.0.1:" + QString::number(server.serverPort()));
        QElapsedTimer timer; timer.start();
        while (requirements->loading() && timer.elapsed() < 6000) { QApplication::processEvents(); QThread::msleep(1); }
        require(!requirements->catalog().isEmpty(), "balance requirements loaded offline");
        auto *page = new SubjectBalanceImportWidget(&data, &window, output + "/balance-history.json", requirements);
        auto *scroll = new QScrollArea(mainStack);
        scroll->setWidgetResizable(true); scroll->setWidget(page);
        mainStack->addWidget(scroll); mainStack->setCurrentWidget(scroll);
        window.findChild<QLabel*>("headerTitle")->setText(QStringLiteral("科目余额表导账"));
        auto *software = page->findChild<QComboBox*>("balanceSoftware");
        require(software && software->count() == 2, "server software entry and placeholder");
        require(!page->findChild<QCheckBox*>("balanceImportZero")->isChecked(), "zero balance disabled by default");
        software->setCurrentIndex(software->findData(99999));
        require(page->findChild<QLineEdit*>("balanceFile_trialbalance"), "dynamic file fields");
        capture("tool-24"); window.resize(800, 480); capture("small-24"); window.resize(1440, 960);
    }
    // Cloud tables are instantiated directly so that loadAccountSetList never issues a request.
    for (int id : {1, 2, 32}) {
        QWidget *page = id == 1 ? static_cast<QWidget*>(new DeleteAccountSetWidget(&data, &window))
            : static_cast<QWidget*>(new BackupAccountSetWidget(&data, &window, id == 32));
        window.findChild<QPushButton*>("navCategory1")->click();
        auto *scroll = new QScrollArea(mainStack);
        scroll->setWidgetResizable(true);
        scroll->setWidget(page);
        mainStack->addWidget(scroll);
        mainStack->setCurrentWidget(scroll);
        window.findChild<QLabel*>("headerTitle")->setText(id == 1 ? QStringLiteral("删除账套") :
            id == 32 ? QStringLiteral("恢复为新账套") : QStringLiteral("备份下载"));
        window.findChild<QLabel*>("headerSubtitle")->setText(QStringLiteral("界面预览 · 示例数据"));
        auto *table = page->findChild<QTableWidget*>("accountTable");
        require(table, "cloud account table exists");
        auto *cloudPages = page->findChild<QStackedWidget*>();
        require(cloudPages && cloudPages->count() == 3, "loading, list and result subpages exist");
        cloudPages->setCurrentIndex(1);
        settle();
        require(table->isVisible(), "cloud table visible without network loading");
        table->setRowCount(3);
        for (int row = 0; row < 3; ++row)
            for (int col = 0; col < table->columnCount(); ++col)
                table->setItem(row, col, new QTableWidgetItem(col == 1
                    ? QStringLiteral("示例账套 %1").arg(row + 1) : QStringLiteral("—")));
        capture(QString("tool-%1").arg(id, 2, 10, QLatin1Char('0')));
        if (id == 32) {
            require(table->selectionMode() == QAbstractItemView::SingleSelection && table->isColumnHidden(0),
                "restore uses one staging account");
            require(page->findChild<QPushButton*>("btnRestoreAsNew")->isVisible(), "cloud restore action visible");
            table->selectRow(1);
            require(table->selectionModel()->selectedRows(1).size() == 1, "single row is actionable");
            continue;
        }
        cloudPages->setCurrentIndex(2);
        auto *resultTable = page->findChild<QTableWidget*>("resultTable");
        require(resultTable && resultTable->isVisible(), "result table visible");
        resultTable->setRowCount(1);
        resultTable->setItem(0, 0, new QTableWidgetItem(QStringLiteral("示例账套")));
        resultTable->setItem(0, 1, new QTableWidgetItem(QStringLiteral("示例状态")));
        resultTable->setItem(0, 2, new QTableWidgetItem(QStringLiteral("仅验证页面布局，未执行业务操作")));
        capture(QString("result-%1").arg(id));
        if (id == 2) {
            auto *statusItem = new WorkspaceArt::StatusItem(QStringLiteral("成功"));
            statusItem->setData(WorkspaceArt::StatusItem::ToneRole, WorkspaceArt::StatusItem::Success);
            resultTable->setItem(0, 1, statusItem);
            const QColor original = statusItem->foreground().color();
            switchTheme(2);
            require(original != statusItem->foreground().color(), "existing table status responds to theme");
            capture("rose-result");
            switchTheme(1);
            require(statusItem->foreground().color() == original, "restores table foreground");
        }
    }
    SubjectConflict conflict;
    conflict.acctCode = "1001";
    conflict.names = QStringList{QStringLiteral("库存现金"), QStringLiteral("现金")};
    SubjectConflictDialog dialog({conflict}, QStringLiteral("示例账套"), &window);
    dialog.setAttribute(Qt::WA_DontShowOnScreen);
    dialog.show();
    settle();
    require(dialog.grab().save(output + "/conflict-dialog.png"), "dialog screenshot");
    dialog.close();
    window.findChild<QPushButton*>("btnSidebarHome")->click();
    window.resize(800, 480);
    capture("small-workspace");
    window.resize(1440, 960);
    capture("00-workspace");
    auto *tray = window.findChild<QSystemTrayIcon*>();
    require(tray && tray->isVisible(), "tray icon stays registered");
    const bool production = lemoncofighelper::CurrentHttpEnvironment() == "Pro";
    const QString environmentText = production ? QStringLiteral("正式环境") : QStringLiteral("测试环境");
    require(window.windowTitle().contains(environmentText), "window title identifies environment");
    require(tray->toolTip().contains(environmentText), "tray tooltip identifies environment");
    require(window.findChild<QPushButton*>("btnSwitchEnvironment")->text().contains(environmentText), "all pages show environment menu");
    require(window.windowIcon().pixmap(32).save(output + "/tray-icon.png"), "tray icon preview");
    auto *busyPage = new QWidget(&window);
    int switchRequests = 0;
    QObject::connect(&window, &QtWidgetsApplication1::switchEnvironmentRequested, [&]() { ++switchRequests; });
    auto *switchAction = window.findChild<QAction*>("actionSwitchEnvironment");
    busyPage->setProperty("sessionBusyTest", true);
    require(window.hasActiveTasks(), "busy pages block environment switching even between requests");
    QTimer::singleShot(0, &window, []() {
        if (auto *box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) box->reject();
    });
    switchAction->trigger();
    require(!switchRequests && window.statusBar()->isVisible() && !window.statusBar()->currentMessage().isEmpty(),
        "busy workspace explains blocked switching inline");
    busyPage->setProperty("sessionBusyTest", false);
    require(!window.hasActiveTasks(), "idle workspace permits switching");
    switchAction->trigger();
    require(switchRequests == 1, "environment menu dispatches switch");
    const auto originalTip = tray->toolTip();
    window.setEnvironmentSwitching(true);
    auto *cancel = window.findChild<QPushButton*>("cancelEnvironmentSwitch");
    require(!window.centralWidget()->isEnabled() && cancel->isVisible() && cancel->isEnabled()
        && window.statusBar()->currentMessage().contains(switchAction->text()), "switch progress and cancel remain usable");
    switchAction->trigger();
    require(switchRequests == 1, "no duplicate switch");
    QObject::connect(&window, &QtWidgetsApplication1::cancelEnvironmentSwitch, [&]() { window.setEnvironmentSwitching(false); });
    cancel->click();
    require(window.centralWidget()->isEnabled() && !window.statusBar()->isVisible() && originalTip == tray->toolTip(),
        "cancel restores the workspace and tray status");
    if (QSystemTrayIcon::isSystemTrayAvailable()) {
        window.close();
        settle();
        require(!window.isVisible() && tray->isVisible(), "close hides only window and keeps tray");
        tray->activated(QSystemTrayIcon::Trigger);
        settle();
        require(window.isVisible(), "tray click restores window");
    }
    {
        // The advertised IPC document stays fixed even when the page selects another table.
        auto *documents = window.findChild<QComboBox*>("wecomDocumentSelector");
        require(documents && !documents->isEditable(), "saved document selector exists after route tests");
        documents->addItem(QStringLiteral("示例文档"), QUrl("https://doc.weixin.qq.com/sheet/smoke_example"));
        documents->setCurrentIndex(documents->count() - 1);
        window.hide();
        QLocalSocket pipe; pipe.connectToServer(WecomLocalServer::defaultServerName());
        QElapsedTimer timer; timer.start();
        while (pipe.state()!=QLocalSocket::ConnectedState && timer.elapsed()<3000) { QApplication::processEvents(); QThread::msleep(1); }
        require(pipe.state()==QLocalSocket::ConnectedState, "hidden workspace keeps API available");
        pipe.write("{\"protocolVersion\":1,\"action\":\"status\"}\n"); pipe.flush();
        QByteArray response;
        while (!response.endsWith('\n') && timer.elapsed()<5000) { QApplication::processEvents(); response+=pipe.readAll(); QThread::msleep(1); }
        const auto object=QJsonDocument::fromJson(response).object();
        require(object.value("ok").toBool() && object.value("data").toObject().value("documentId").toString() == WecomDocument::documentId(),
            "IPC advertises the fixed project document independently of selection");
        require(!window.hasActiveTasks() && !window.isVisible(), "background status leaves workspace idle and hidden");
    }
    fprintf(stdout, "PASS: workspace API auto-start, lazy browser, and fixed document status after switching tables.\n");
    fprintf(stdout, "PASS: environment palette/menu/icon, task guard, close-to-tray and restore.\n");
    fprintf(stdout, "PASS: 26 tool entries, 5 categories, search, 20 local routes, mocked balance page and 5 restore aliases, category return, small windows, cloud tables and dialog.\n");
    return 0;
}
