#pragma once

#include <QWidget>

class QPushButton;
class QLineEdit;
class QPlainTextEdit;
class QThread;

class LixinRestoreWidget : public QWidget
{
    Q_OBJECT
public:
    explicit LixinRestoreWidget(QWidget* parent = nullptr);
    ~LixinRestoreWidget() override;

signals:
    void backToMain();
    void progress(int current, int total, const QString& table);

protected:
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private:
    void convert();
    QLineEdit* m_source;
    QLineEdit* m_output;
    QPlainTextEdit* m_log;
    QPushButton* m_open;
    QThread* m_worker = nullptr;
    QString m_resultDirectory;
};
