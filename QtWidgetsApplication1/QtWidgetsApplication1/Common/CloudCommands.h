#pragma once

#include "LocalToolServer.h"
#include "subjectbalanceimport.h"
#include <QElapsedTimer>

class GlobalData;

// One request at a time per signed-in workspace. Only the desktop sees credentials.
class CloudCommands final : public QObject
{
public:
    CloudCommands(GlobalData *global, LocalToolServer::Handler packages, QObject *parent);
    void handle(QJsonObject request, LocalToolServer::Reply reply);

private:
    using Reply = LocalToolServer::Reply;
    void accounts(QJsonObject request, Reply reply);
    void balances(const QJsonObject &request, Reply reply);
    void queryBalance(const QJsonObject &record, Reply reply);
    void latestImport(QJsonObject request, Reply reply);
    QJsonArray balanceTasks() const;
    QJsonObject latestTask() const;
    BalanceImportSession session() const;

    GlobalData *m_global;
    LocalToolServer::Handler m_packages;
    BalanceImportRequirements m_requirements;
    QJsonObject m_preview;
    QElapsedTimer m_age;
    QJsonArray m_unsaved;
};
