#pragma once
#include "Common/LocalToolServer.h"
#include <QElapsedTimer>
#include <QMap>
#include <QTimer>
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
    void ensureDay();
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
    QPushButton *m_today;
    QPushButton *m_refresh;
    QPushButton *m_download;
    QPushButton *m_pickAttachment;
    QWidget *m_settings;
    bool m_loaded = false;
    bool m_followToday = true;
    bool m_listing = false;
    bool m_dayPending = false;
    QString m_listError;
    struct Job {
        QJsonObject request;
        QElapsedTimer elapsed;
        QString label;
        QString stage;
        QString bytes;
        qint64 lastProgress = 0;
        bool overlaps(const QJsonObject &other) const;
        QString progressText() const;
    };
    // Only the GUI thread reads or mutates active jobs. IDs outlive queued callbacks.
    static constexpr int MaxJobs = 4;
    QMap<quint64, Job> m_jobs;
    quint64 m_nextJobId = 0;
    bool m_configuring = false;
    bool canStart() const;
    void updateControls();
    void startWorker(std::function<QJsonObject()> job, LocalToolServer::Reply reply);
    void updateProgress();
    void setStage(quint64 id, const QString &stage);
    QJsonObject status(const QJsonObject &request) const;
    QTimer m_tick;
    void display(const QJsonObject &result);
    QLabel *m_status;
    QPlainTextEdit *m_result;
    QPushButton *m_open;
    QString m_folder;
};
