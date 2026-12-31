#pragma once
#include <QWidget>
#include <QJsonArray>
#include "Common/LocalToolServer.h"

class GlobalData;
class QComboBox;
class QTabWidget;
class QTableWidget;
class QLineEdit;
class QPushButton;
class QLabel;
class QPlainTextEdit;

class AttachmentRetryPage final : public QWidget
{
public:
    explicit AttachmentRetryPage(GlobalData *session, QWidget *parent);
    void enter(const QString &id);
    void handle(QJsonObject request, LocalToolServer::Reply reply);
private:
    void dispatch(QJsonObject request, LocalToolServer::Reply reply, bool gui);
    void run(QString op, QJsonObject extra = {});
    void resetTarget();
    void invalidate();
    void render(const QString &op, const QJsonObject &data);
    void chooseFile(int row);
    QJsonObject plan() const;
    QJsonObject condition() const;
    GlobalData *session;
    QString scope, review;
    QComboBox *product, *history, *requests, *kind, *side;
    QLineEdit *match, *id, *cache, *external;
    QList<QLineEdit *> fields;
    QLabel *target, *notice;
    QTabWidget *tabs;
    QTableWidget *missing, *added, *all;
    QPlainTextEdit *report, *receipt;
    QPushButton *apply;
    QJsonObject snapshot;
};
