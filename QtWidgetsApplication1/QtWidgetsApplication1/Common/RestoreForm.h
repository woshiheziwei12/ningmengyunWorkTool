#pragma once
#include "RestorePreferences.h"
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>

namespace RestoreForm {
// The browse folder is shared by all formats. It is separate from the SQL
// staging preference and the directory used to retain dropped input files.
class BackupDirectory : public QWidget
{
public:
    BackupDirectory(QWidget* parent, const QString& prefix, QLineEdit* source, bool acceptsFolder = false)
        : QWidget(parent), m_label(new QLabel(this))
    {
        auto* row = new QHBoxLayout(this);
        row->setContentsMargins(0, 0, 0, 0);
        m_label->setObjectName(prefix + "SharedInput");
        m_label->setTextFormat(Qt::PlainText);
        m_label->setWordWrap(true);
        auto* choose = new QPushButton(QStringLiteral("选择备份包目录"), this);
        choose->setProperty("grayButton", true);
        row->addWidget(m_label, 1);
        row->addWidget(choose);
        connect(choose, &QPushButton::clicked, this, [this]() {
            const auto path = QFileDialog::getExistingDirectory(this, QStringLiteral("选择备份包目录"),
                RestorePreferences::backupDirectory());
            if (!path.isEmpty()) save(path);
        });
        connect(source, &QLineEdit::editingFinished, this, [this, source, acceptsFolder]() {
            const QFileInfo file(source->text().trimmed());
            if (file.isFile()) save(file.absolutePath());
            else if (acceptsFolder && file.isDir()) save(file.absoluteFilePath());
        });
        refresh();
    }
    void save(const QString& path) { RestorePreferences::setBackupDirectory(path); refresh(); }
protected:
    void showEvent(QShowEvent* event) override { QWidget::showEvent(event); refresh(); }
private:
    void refresh()
    {
        m_label->setText(QStringLiteral("备份包目录：%1").arg(QDir::toNativeSeparators(RestorePreferences::backupDirectory())));
    }
    QLabel* m_label;
};

inline void configureLog(QPlainTextEdit* log)
{
    log->setReadOnly(true);
    log->setAcceptDrops(false);
    log->viewport()->setAcceptDrops(false);
    log->setMinimumHeight(160);
}
}
