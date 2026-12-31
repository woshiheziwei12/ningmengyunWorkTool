#pragma once
#include "Common/JinsuiBackupRestorer.h"
#include <QWidget>
#include <atomic>
#include <memory>
class LogicalRestoreTarget;
class QProgressBar;
namespace RestoreForm { class BackupDirectory; }
class QLineEdit;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QThread;
class JinsuiRestoreWidget : public QWidget {
    Q_OBJECT
public:
    explicit JinsuiRestoreWidget(QWidget* parent = nullptr);
    ~JinsuiRestoreWidget() override;
signals:
    void backToMain();
    void operationLog(const QString& message);
    void operationFinished(bool success);
protected:
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;
private:
    void readBackup();
    void restoreBackup();
    void setBusy(bool busy);
    void invalidate();
    QLineEdit *m_source, *m_database;
    LogicalRestoreTarget* m_target;
    RestoreForm::BackupDirectory* m_directory;
    QProgressBar* m_progress;
    QLabel* m_summary;
    QPlainTextEdit* m_log;
    QPushButton *m_browse, *m_read, *m_restore, *m_stop, *m_back;
    QThread* m_worker = nullptr;
    std::shared_ptr<std::atomic_bool> m_cancel;
    JinsuiBackupAnalysis m_analysis;
};
