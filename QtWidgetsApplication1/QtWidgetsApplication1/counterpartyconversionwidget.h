#pragma once
#include <QWidget>
#include <QStringList>

class RepairPathConfigWidget;
class RepairInputFilePickerWidget;
class QPushButton;
class QTextEdit;
class QLabel;

class CounterpartyConversionWidget : public QWidget
{
    Q_OBJECT
public:
    explicit CounterpartyConversionWidget(QWidget *parent = nullptr);
    void refreshInputFiles();
signals:
    void backToMain();
protected:
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dropEvent(QDropEvent *event) override;
private:
    void processFiles(const QStringList &paths);
    RepairPathConfigWidget *m_paths;
    RepairInputFilePickerWidget *m_files;
    QPushButton *m_browse;
    QLabel *m_status;
    QTextEdit *m_log;
    bool m_running = false;
};
