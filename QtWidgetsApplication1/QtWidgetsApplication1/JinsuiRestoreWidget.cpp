#include "JinsuiRestoreWidget.h"
#include "Common/LogicalRestoreTarget.h"
#include "Common/RestoreForm.h"
#include <QProgressBar>
#include "Common/repairinputfileutils.h"
#include <QComboBox>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QThread>
#include <QUrl>
#include <QVBoxLayout>

JinsuiRestoreWidget::JinsuiRestoreWidget(QWidget* parent) : QWidget(parent) {
    setObjectName("jinsuiRestorePage"); setAcceptDrops(true);
    auto* layout = new QVBoxLayout(this);
    layout->setSpacing(12);
    auto* intro = new QLabel(QStringLiteral("选择或拖入航天金穗财税通 .001 / .001.temp 备份，读取后恢复全部年度到一个新数据库。"), this);
    intro->setWordWrap(true); layout->addWidget(intro);
    auto* source = new QHBoxLayout;
    m_source = new QLineEdit(this); m_source->setObjectName("jinsuiSource"); m_source->setAcceptDrops(false);
    m_source->setPlaceholderText(QStringLiteral("选择或拖入备份包"));
    m_directory = new RestoreForm::BackupDirectory(this, "jinsui", m_source);
    layout->addWidget(m_directory);
    source->addWidget(new QLabel(QStringLiteral("备份包"), this));
    m_browse = new QPushButton(QStringLiteral("选择备份"), this);
    source->addWidget(m_source, 1); source->addWidget(m_browse); layout->addLayout(source);
    m_read = new QPushButton(QStringLiteral("1. 读取备份"), this); m_read->setObjectName("jinsuiAnalyze"); layout->addWidget(m_read);
    m_summary = new QLabel(this); m_summary->setObjectName("jinsuiSummary"); m_summary->setTextFormat(Qt::PlainText);
    m_summary->setWordWrap(true); layout->addWidget(m_summary);
    m_target = new LogicalRestoreTarget(this, "jinsui", true);
    m_target->started = [this]() { setBusy(true); };
    m_target->finished = [this](bool ok) { setBusy(false); emit operationFinished(ok); };
    layout->addWidget(m_target);
    auto* form = new QFormLayout; form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    m_database = new QLineEdit(this); m_database->setObjectName("jinsuiDatabase"); m_database->setMaxLength(128);
    form->addRow(QStringLiteral("新数据库名称"), m_database);
    m_database->setAcceptDrops(false);
    layout->addLayout(form);
    auto* note = new QLabel(QStringLiteral("此备份不含完整建表结构。恢复将按数据重建表，保留中文、数值和全部年度；不恢复原软件的索引、约束、存储过程或空表，不保证能在原软件中直接打开。已有数据库拒绝覆盖。"), this);
    note->setWordWrap(true); layout->addWidget(note);
    m_progress = new QProgressBar(this); layout->addWidget(m_progress);
    m_log = new QPlainTextEdit(this); m_log->setObjectName("jinsuiLog"); RestoreForm::configureLog(m_log); layout->addWidget(m_log);
    auto* actions = new QHBoxLayout;
    m_back = new QPushButton(QStringLiteral("返回"), this);
    m_stop = new QPushButton(QStringLiteral("取消"), this);
    m_restore = new QPushButton(QStringLiteral("3. 恢复到本地实例"), this); m_restore->setObjectName("jinsuiRestore");
    for (auto* button : {m_browse,m_back,m_stop}) button->setProperty("grayButton", true);
    for (auto* button : {m_read,m_restore}) button->setProperty("flatGreen", true);
    actions->addWidget(m_back); actions->addStretch(); actions->addWidget(m_stop); actions->addWidget(m_restore); layout->addLayout(actions);
    connect(m_source, &QLineEdit::textChanged, this, &JinsuiRestoreWidget::invalidate);
    connect(m_browse, &QPushButton::clicked, this, [this]() {
        const auto path = QFileDialog::getOpenFileName(this, QStringLiteral("选择航天金穗财税通备份"), RestorePreferences::backupDirectory(),
            QStringLiteral("账套备份 (*.001 *.temp);;所有文件 (*)"));
        if (!path.isEmpty()) { m_source->setText(QDir::toNativeSeparators(path)); m_directory->save(QFileInfo(path).absolutePath()); }
    });
    connect(m_read, &QPushButton::clicked, this, &JinsuiRestoreWidget::readBackup);
    connect(m_restore, &QPushButton::clicked, this, &JinsuiRestoreWidget::restoreBackup);
    connect(m_stop, &QPushButton::clicked, this, [this]() { m_target->cancel(); if (m_cancel) m_cancel->store(true); m_stop->setEnabled(false); });
    connect(m_back, &QPushButton::clicked, this, &JinsuiRestoreWidget::backToMain);
    connect(this, &JinsuiRestoreWidget::operationLog, m_log, &QPlainTextEdit::appendPlainText);
    invalidate(); setBusy(false);
}
JinsuiRestoreWidget::~JinsuiRestoreWidget() { if (m_worker) { m_cancel->store(true); m_worker->wait(); } }
void JinsuiRestoreWidget::invalidate() {
    m_analysis = {}; m_target->reset(); m_database->clear(); m_progress->setValue(0);
    m_summary->setText(QStringLiteral("读取后显示账套、年度和数据行数。")); m_restore->setEnabled(false);
}
void JinsuiRestoreWidget::setBusy(bool busy) {
    setProperty("sessionBusyJinsuiRestore", busy); setAcceptDrops(!busy);
    for (auto* widget : QList<QWidget*>{m_source,m_database,m_target,m_directory,m_browse,m_read,m_back}) widget->setEnabled(!busy);
    m_stop->setEnabled(busy); m_restore->setEnabled(!busy && m_analysis.success && m_target->ready());
    m_progress->setRange(0, busy ? 0 : 1);
    m_progress->setValue(m_restore->isEnabled() ? 1 : 0);
}
void JinsuiRestoreWidget::readBackup() {
    if (m_worker) return;
    const auto path = m_source->text().trimmed(); invalidate(); m_log->clear();
    m_cancel = std::make_shared<std::atomic_bool>(false); const auto cancel = m_cancel;
    auto result = std::make_shared<JinsuiBackupAnalysis>(); setBusy(true);
    m_worker = QThread::create([path, result, cancel]() { *result = JinsuiBackupRestorer::analyze(path, [cancel]() { return cancel->load(); }); });
    connect(m_worker, &QThread::finished, this, [this, result]() {
        m_worker = nullptr; m_analysis = *result;
        m_summary->setText(result->success ? QStringLiteral("%1（账套 %2），版本 %3\n年度：%4；%5 张表，%6 行数据。")
            .arg(result->accountName, result->accountCode, result->version, result->years.join("、")).arg(result->tables.size()).arg(result->rowCount) : result->error);
        if (result->success && !m_cancel->load()) {
            m_database->setText(JinsuiBackupRestorer::recommendedDatabase(*result));
            m_target->match();
            return;
        }
        m_analysis.success = false;
        setBusy(false); emit operationFinished(false);
    });
    connect(m_worker, &QThread::finished, m_worker, &QObject::deleteLater); m_worker->start();
}
void JinsuiRestoreWidget::restoreBackup() {
    if (m_worker || !m_analysis.success) return;
    if (!m_target->ready()) return;
    const auto connection = m_target->connection();
    const auto analysis = m_analysis; const auto database = m_database->text().trimmed();
    m_cancel = std::make_shared<std::atomic_bool>(false); const auto cancel = m_cancel;
    auto result = std::make_shared<T3RestoreResult>(); setBusy(true);
    m_worker = QThread::create([this, connection, analysis, database, cancel, result]() {
        *result = JinsuiBackupRestorer::restore(connection, analysis, database, [cancel]() { return cancel->load(); },
            [this](const QString& text) { emit operationLog(text); });
    });
    connect(m_worker, &QThread::finished, this, [this, result, database]() {
        m_worker = nullptr; const bool ok = result->error.isEmpty() && !result->stopped && result->items.value(0).success;
        m_log->appendPlainText(ok ? QStringLiteral("恢复成功：%1；全部数据表行数已核对。").arg(database) : result->error);
        if (ok) m_analysis.success = false;
        setBusy(false); m_progress->setValue(ok ? 1 : 0); emit operationFinished(ok);
    });
    connect(m_worker, &QThread::finished, m_worker, &QObject::deleteLater); m_worker->start();
}
static QString droppedFile(const QMimeData* data) {
    const auto urls = data->urls();
    if (urls.size() == 1 && urls.first().isLocalFile() && QFileInfo(urls.first().toLocalFile()).isFile()) return urls.first().toLocalFile();
    return {};
}
void JinsuiRestoreWidget::dragEnterEvent(QDragEnterEvent* event) {
    if (!m_worker && event->possibleActions().testFlag(Qt::CopyAction) && !droppedFile(event->mimeData()).isEmpty()) {
        event->setDropAction(Qt::CopyAction); event->accept();
    }
}
void JinsuiRestoreWidget::dropEvent(QDropEvent* event) {
    if (m_worker || !event->possibleActions().testFlag(Qt::CopyAction)) return;
    const auto path = droppedFile(event->mimeData()); if (path.isEmpty()) return;
    const auto retained = RepairInputFileUtils::copyDroppedFile(path, this); if (retained.isEmpty()) return;
    m_source->setText(retained); event->setDropAction(Qt::CopyAction); event->accept();
}
