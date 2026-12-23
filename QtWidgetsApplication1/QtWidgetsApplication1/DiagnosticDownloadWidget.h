#pragma once
#include "Common/LocalToolServer.h"
#include <QWidget>

class WecomBrowser;
class QDateEdit;
class QLineEdit;
class QTableWidget;
class QTabWidget;
class QCheckBox;
class QLabel;
class QPlainTextEdit;
class QPushButton;

class DiagnosticDownloadWidget : public QWidget
{
public:
    explicit DiagnosticDownloadWidget(QWidget *parent = nullptr);
    std::function<WecomBrowser *()> createDocumentPeer;
    void dispatch(const QJsonObject &request, LocalToolServer::Reply reply);

private:
    void showEvent(QShowEvent *event) override;
    QWidget *dailyPage();
    void refreshDay();
    void filterRows();
    void selectionChanged();
    void populate(const QJsonArray &rows);
    void reportBatch(const QJsonObject &data);
    QTabWidget *m_tabs;
    QTableWidget *m_table;
    QDateEdit *m_date;
    QLineEdit *m_phone;
    QLabel *m_count;
    QCheckBox *m_all;
    QPushButton *m_batch;
    bool m_loaded = false;
    bool m_followToday = true;
    void run(std::function<QJsonObject()> job, LocalToolServer::Reply reply);
    void display(const QJsonObject &result);
    QLabel *m_status;
    QPlainTextEdit *m_result;
    QPushButton *m_open;
    QString m_folder;
};
