#include "Common/CloudBackupRestore.h"
#include "Common/globaldata.h"
#include "backupaccountsetwidget.h"
#include "lemoncofighelper.h"
#include <QtNetwork>
#include <QtWidgets>
#include <cstdio>
#include <cstdlib>

namespace {
void check(bool passed, const char *message)
{
    if (!passed) {
        fprintf(stderr, "FAIL cloud restore: %s\n", message);
        std::exit(1);
    }
}

class Reply : public QNetworkReply
{
public:
    Reply(QObject *owner, const QJsonObject &body) : QNetworkReply(owner)
    {
        buffer.setData(QJsonDocument(body).toJson(QJsonDocument::Compact));
        buffer.open(ReadOnly);
        setAttribute(QNetworkRequest::HttpStatusCodeAttribute, 200);
        if (body.isEmpty()) setError(TimeoutError, "simulated timeout");
        open(ReadOnly);
        QTimer::singleShot(0, this, [this] { setFinished(true); emit finished(); });
    }
    void abort() override {}
    qint64 bytesAvailable() const override { return buffer.bytesAvailable() + QNetworkReply::bytesAvailable(); }
    qint64 readData(char *data, qint64 max) override { return buffer.read(data, max); }
private:
    QBuffer buffer;
};

enum Scenario { Success, Rejected, Timeout, NoNewId, CleanupFailure, Existing, ReceiptFailure, LostUpload, Unrelated };

class MockNetwork : public QNetworkAccessManager
{
public:
    Scenario scenario;
    QByteArray expectedCookie = "fake";
    QJsonArray accounts;
    QString name;
    int calls = 0, restores = 0, deletes = 0;

    QNetworkReply *createRequest(Operation operation, const QNetworkRequest &request, QIODevice *body) override
    {
        ++calls;
        const auto url = request.url();
        const auto action = url.fileName();
        const QUrlQuery query(url);
        if (action == "plan") {
            const QJsonObject plan{{"productType", "acc"}, {"id", 45}, {"lastAccountSet", QJsonObject{{"appAsid", "origin"}}}};
            return new Reply(this, {{"data", QJsonObject{{"data", QJsonArray{plan}}}}});
        }
        if (action == "TopInfoV2")
            return new Reply(this, {{"state", 1000}, {"data", QJsonObject{{"accountList", accounts}}}});
        check(query.queryItemValue("appasid") == "origin" && request.rawHeader("Cookie") == expectedCookie,
              "original account context");
        check(operation == (action == "BackupList" ? GetOperation : PostOperation), "HTTP method");
        QJsonObject response{{"state", 1000}};
        if (action == "HasTemporaryFile") {
            check(query.queryItemValue("fileType") == "zip", "temporary zip check");
            response["data"] = scenario == Existing;
        } else if (action == "UploadFile") {
            response["data"] = "ticket";
        } else if (action == "uploadfile.ashx") {
            check(url.host() == (lemoncofighelper::CurrentHttpEnvironment() == "Pro"
                ? "prolemondisk.ningmengyun.com" : "prolemondisktesta.ningmengyun.com"), "environment-specific disk");
            check(query.queryItemValue("accesscode") == "ticket", "upload authorization");
            const auto content = body->readAll();
            check(content.contains("name=\"myfile\"") && content.contains("sample-zip")
                && content.contains(request.rawHeader("Content-Type").split('=').last()), "multipart upload");
            name = QRegularExpression("filename=\"(restore_[0-9a-f]{32}\\.zip)\"")
                .match(QString::fromUtf8(content)).captured(1);
            check(!name.isEmpty(), "unique temporary name");
            response = scenario == LostUpload ? QJsonObject() : QJsonObject{{"r", true}};
        } else if (action == "GetBackupMsg") {
            response["data"] = scenario == ReceiptFailure ? "{\"r\":false}" : "{\"r\":true}";
        } else if (action == "BackupList") {
            QJsonArray files{QJsonObject{{"fileName", "existing.zip"}, {"progress", 100}}};
            if (scenario != Unrelated) files.append(QJsonObject{{"fileName", name}, {"progress", 100}});
            response["data"] = files;
        } else if (action == "ProcessRestoreV2") {
            ++restores;
            check(query.queryItemValue("fileName") == name && query.queryItemValue("dontCover") == "true"
                && query.queryItemValue("asId") == "123" && query.queryItemValue("serviceid") == "45",
                "restore as new in selected service");
            response["data"] = QJsonObject{{"asid", scenario == NoNewId ? "123" : "678"}};
            if (scenario == Rejected) response = QJsonObject{{"state", 2000}, {"msg", "Overflow"}};
            if (scenario == Timeout) response = {};
        } else if (action == "ProcessDelete") {
            ++deletes;
            check(!name.isEmpty() && query.queryItemValue("fileName") == name, "only delete this upload");
            if (scenario == CleanupFailure) response["state"] = 2000;
        } else check(false, "unexpected endpoint");
        return new Reply(this, response);
    }
};

bool dropFiles(QWidget *target, const QPoint &point, const QList<QUrl> &urls)
{
    QMimeData data;
    data.setUrls(urls);
    const auto actions = Qt::CopyAction | Qt::MoveAction;
    QDragEnterEvent enter(point, actions, &data, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(target, &enter);
    if (!enter.isAccepted()) return false;
    QDropEvent drop(point, actions, &data, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(target, &drop);
    if (drop.isAccepted()) check(drop.dropAction() == Qt::CopyAction, "never move the original file");
    return drop.isAccepted();
}

enum class DropTarget { Single, DefaultFirst, Selected, SecondRow };

void testRestoreDrop(const QString &path, DropTarget target)
{
    GlobalData data;
    MockNetwork network;
    const bool multiple = target != DropTarget::Single;
    network.scenario = multiple ? Rejected : Success;
    network.expectedCookie = "service-id=45";
    const QJsonObject other{{"asid", 321}, {"appAsId", "other"}, {"asname", "Other"}};
    if (target == DropTarget::Selected || target == DropTarget::SecondRow) network.accounts.append(other);
    network.accounts.append(QJsonObject{{"asid", 123}, {"appAsId", "origin"}, {"asname", "Origin"}});
    if (target == DropTarget::DefaultFirst) network.accounts.append(other);
    BackupAccountSetWidget page(&data, nullptr, true, &network);
    page.resize(900, 600);
    page.show();
    auto *table = page.findChild<QTableWidget*>("accountTable");
    auto *edit = page.findChild<QLineEdit*>("editSavePath");
    const QUrl zip = QUrl::fromLocalFile(path);
    check(!dropFiles(&page, {10, 10}, {zip}), "no drop while accounts are loading");
    page.loadAccountSetList();
    for (int i = 0; i < 10; ++i) QApplication::processEvents();
    check(table->rowCount() == network.accounts.size() && table->isVisible(), "load simulated staging accounts");
    check(!dropFiles(edit, {5, 5}, {zip, zip}) && !dropFiles(edit, {5, 5}, {QUrl("https://example.org/file.zip")})
        && !dropFiles(edit, {5, 5}, {QUrl::fromLocalFile(path + ".txt")}), "reject multiple, remote and invalid files");
    if (target == DropTarget::DefaultFirst) {
        table->clearSelection();
        edit->setText(path);
        bool confirmedFirst = false;
        QTimer::singleShot(0, &page, [&] {
            if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
                confirmedFirst = box->icon() == QMessageBox::Question && box->text().contains("Origin");
                box->reject();
            }
        });
        page.findChild<QPushButton*>("btnRestoreAsNew")->click();
        check(confirmedFirst && table->selectionModel()->isRowSelected(0, {}), "button defaults to first account");
        table->clearSelection();
    }
    if (target == DropTarget::Selected) table->selectRow(1);
    check(network.calls == 2, "no request before valid drop");

    QTimer dismiss;
    int dialogs = 0;
    QObject::connect(&dismiss, &QTimer::timeout, [&] {
        if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
            check(box->icon() != QMessageBox::Question, "drop must skip confirmation");
            ++dialogs;
            box->accept();
        }
    });
    dismiss.start(10);
    const auto rowCenter = table->visualItemRect(table->item(table->rowCount() - 1, 1)).center();
    check(target == DropTarget::SecondRow ? dropFiles(table->viewport(), rowCenter, {zip}) : dropFiles(edit, {5, 5}, {zip}),
        "drop on row or file field starts restore");
    check(page.property("sessionBusyCloudTask").toBool() && network.calls == 3, "starts on release without a button click");
    check(!dropFiles(&page, {10, 10}, {zip}), "ignore repeated drops while busy");
    QElapsedTimer wait;
    wait.start();
    while (page.property("sessionBusyCloudTask").toBool() && wait.elapsed() < 4000)
        QApplication::processEvents();
    check(dialogs == 1 && network.restores == 1 && network.deletes == 1 && edit->text().isEmpty(),
        "one result, one restore and one cleanup per drop");
}
}

void runCloudBackupRestoreTests()
{
    QTemporaryDir dir;
    QFile file(dir.filePath(QStringLiteral("本地备份.zip")));
    check(file.open(QIODevice::WriteOnly) && file.write("sample-zip") == 10, "create local fixture");
    file.close();
    QSet<QString> names;
    for (auto scenario : {Success, Rejected, Timeout, NoNewId, CleanupFailure, Existing, ReceiptFailure, LostUpload, Unrelated}) {
        MockNetwork network;
        network.scenario = scenario;
        QEventLoop loop;
        auto *job = new CloudBackupRestore(&network, {123, 45, "origin", "fake"}, &loop);
        QString message;
        bool success = false;
        QObject::connect(job, &CloudBackupRestore::finished, &loop, [&](bool ok, const QString &text) {
            success = ok;
            message = text;
            loop.quit();
        });
        QTimer::singleShot(6000, &loop, &QEventLoop::quit);
        job->start(file.fileName());
        if (message.isEmpty()) loop.exec();
        check(!message.isEmpty() && success == (scenario == Success), "final state");
        check(network.restores == (scenario <= CleanupFailure ? 1 : 0), "never replay an ambiguous restore");
        check(network.deletes == (scenario == Existing ? 0 : 1), "cleanup on both success and failure");
        if (scenario == Existing) check(network.calls == 1, "preserve existing temporary file");
        else {
            check(!names.contains(network.name), "unique names across attempts");
            names.insert(network.name);
        }
        if (scenario == CleanupFailure)
            check(message.contains("678") && message.contains(network.name), "show partial success and remaining copy");
        if (scenario == Rejected)
            check(message.contains(QStringLiteral("上限")) && message.contains(QStringLiteral("已删除")), "retain failure after cleanup");
        check(file.open(QIODevice::ReadOnly) && file.readAll() == "sample-zip", "local file unchanged");
        file.close();
    }
    fprintf(stdout, "PASS: cloud restore and cleanup, 9 offline scenarios\n");
    for (auto target : {DropTarget::Single, DropTarget::DefaultFirst, DropTarget::Selected, DropTarget::SecondRow})
        testRestoreDrop(file.fileName(), target);
    fprintf(stdout, "PASS: first account fallback, explicit selection, ZIP drop on row, cleanup and busy guards\n");
}
