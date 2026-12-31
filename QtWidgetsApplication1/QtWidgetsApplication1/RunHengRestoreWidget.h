#pragma once
#include <QWidget>
#include <atomic>

class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QThread;

class RunHengRestoreWidget : public QWidget
{
    Q_OBJECT
public:
    explicit RunHengRestoreWidget(QWidget* parent = nullptr);
    ~RunHengRestoreWidget() override;
signals:
    void backToMain();
    void progress(int current, int total, const QString& activity);

protected:
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private:
    void restore();
    QWidget* m_form;
    QLineEdit *m_source, *m_output;
    QPlainTextEdit* m_log;
    QPushButton *m_back, *m_start, *m_open;
    QString m_directory;
    QThread* m_worker = nullptr;
    std::atomic_bool m_cancel { false };
};
