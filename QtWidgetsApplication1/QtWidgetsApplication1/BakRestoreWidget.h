#pragma once

#include "Common/BakBackupRestorer.h"
#include <QWidget>
#include <atomic>
#include <memory>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;
class QTableWidget;
class QThread;
namespace RestoreForm { class BackupDirectory; }

class BakRestoreWidget : public QWidget
{
    Q_OBJECT
public:
    enum class Mode { Bak, Suda3000, Suda5000, Qiyou3E, AisinoA6 };
    explicit BakRestoreWidget(QWidget* parent = nullptr, Mode mode = Mode::Bak);
    ~BakRestoreWidget() override;
signals:
    void backToMain();
    void operationLog(const QString& message);
    void operationFinished(bool success);
protected:
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;
private:
    const Mode m_mode;
    bool isSuda() const { return m_mode == Mode::Suda3000 || m_mode == Mode::Suda5000; }
    friend void runBakRestoreTests();
    enum Column { Selected, File, Database, SourceVersion, InternalVersion,
        CompatibilityLevel, BackupType, BackupDate, TargetDatabase, Status, ColumnCount };
    T3SqlConnection connectionOptions() const;
    QVector<BakRestoreSelection> selections() const;
    bool eligible(int row) const;
    QVector<Qt::CheckState> defaultChecks(bool singleFile) const;
    void invalidateAnalysis();
    void setBusy(bool busy, bool restoring = false);
    void updateSelectionState();
    void renderEntries(bool preserveSelection);
    void updateTargetPaths();
    void targetChanged();
    void testConnection();
    void readBackups();
    void restoreSelected();
    void finishRestore(const QVector<BakRestoreSelection>& selected, const T3RestoreResult& result);
    QComboBox* m_target;
    QComboBox* m_driver;
    QCheckBox* m_trust;
    QCheckBox* m_remoteAgent = nullptr;
    RestoreForm::BackupDirectory* m_backupDirectory;
    QLabel* m_auth;
    QLabel* m_summary;
    QLabel* m_selectionSummary;
    QLineEdit* m_source;
    QLineEdit* m_staging;
    QLineEdit* m_dataDirectory;
    QLineEdit* m_logDirectory;
    QPushButton* m_fileButton;
    QPushButton* m_directoryButton;
    QPushButton* m_stagingButton;
    QPushButton* m_readButton;
    QPushButton* m_testButton;
    QPushButton* m_selectAllButton;
    QPushButton* m_restoreButton;
    QPushButton* m_stopButton;
    QPushButton* m_backButton;
    QTableWidget* m_table;
    QPlainTextEdit* m_log;
    QProgressBar* m_progress;
    BakBackupBatch m_batch;
    QThread* m_worker = nullptr;
    std::shared_ptr<std::atomic_bool> m_stop;
    bool m_busy = false;
};
