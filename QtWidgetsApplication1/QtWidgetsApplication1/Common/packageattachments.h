#pragma once
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QJsonDocument>
#include <QJsonObject>
#include <functional>

namespace PackageAttachments {
inline QString beside(const QString &zip)
{
    QDir dir = QFileInfo(zip).absoluteDir();
    if (!dir.exists("AttachmentMigration")) dir.cdUp();
    return dir.absoluteFilePath("AttachmentMigration");
}

// No credentials in command line, environment, temporary files or logs.
// Inspection cannot request the financial upload callback.
inline QJsonObject run(const QJsonObject &input,
    const std::function<QJsonObject(const QJsonObject &)> &submit = {}, int idleMs = 600000)
{
    QProcess p;
    const auto fail = [](const QString &reason) { return QJsonObject{{"ok",false},{"error",reason}}; };
    p.start(QCoreApplication::applicationDirPath() + "/PackageAttachments.exe", QStringList{});
    if (!p.waitForStarted(10000)) return fail(QStringLiteral("缺少附件组件，请检查工作助手安装目录。"));
    const auto send = [&p](const QJsonObject &msg) {
        p.write(QJsonDocument(msg).toJson(QJsonDocument::Compact) + '\n');
    };
    send(input);
    bool submitted = false;
    for (;;) {
        while (!p.canReadLine() && p.state()!=QProcess::NotRunning)
            if (!p.waitForReadyRead(idleMs)) break;
        if (!p.canReadLine()) {
            p.kill(); p.waitForFinished();
            return fail(QStringLiteral("附件组件超时或退出，请检查 .NET 8 x64 运行时及任务记录。"));
        }
        const auto msg = QJsonDocument::fromJson(p.readLine()).object();
        if (!msg.value("finance").toBool()) {
            p.closeWriteChannel();
            p.waitForFinished(5000);
            return msg;
        }
        if (submitted || !submit || input.value("action")!="upload") {
            p.kill(); p.waitForFinished();
            return fail(QStringLiteral("附件流程状态异常。"));
        }
        submitted = true;
        send(submit(msg));
    }
}
}
