#include "JinsuiRestoreWidget.h"
#include "Common/LocalSqlInstances.h"
#include "Common/RestorePreferences.h"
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
    auto* intro = new QLabel(QStringLiteral("选择或拖入航天金穗财税通 .001 / .001.temp 备份，读取后恢复全部年度到一个新数据库。"), this);
    intro->setWordWrap(true); layout->addWidget(intro);
    auto* source = new QHBoxLayout;
    m_source = new QLineEdit(this); m_source->setObjectName("jinsuiSource"); m_source->setAcceptDrops(false);
    m_browse = new QPushButton(QStringLiteral("选择备份"), this);
    source->addWidget(m_source, 1); source->addWidget(m_browse); layout->addLayout(source);
    m_read = new QPushButton(QStringLiteral("1. 读取备份"), this); m_read->setObjectName("jinsuiAnalyze"); layout->addWidget(m_read);
    m_summary = new QLabel(this); m_summary->setObjectName("jinsuiSummary"); m_summary->setTextFormat(Qt::PlainText);
    m_summary->setWordWrap(true); layout->addWidget(m_summary);
    auto* form = new QFormLayout; form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    m_database = new QLineEdit(this); m_database->setObjectName("jinsuiDatabase"); m_database->setMaxLength(128);
    form->addRow(QStringLiteral("新数据库名称"), m_database);
    m_target = new QComboBox(this); m_target->setObjectName("jinsuiTargetServer");
    m_scan = new QPushButton(QStringLiteral("刷新实例"), this);
    auto scan = [this]() {
        const auto selected = m_target->currentData().toString(); m_target->clear();
        for (const auto& server : LocalSqlInstances::discover()) m_target->addItem(LocalSqlInstances::label(server), server);
        const int index = m_target->findData(selected); if (index >= 0) m_target->setCurrentIndex(index);
    };
    scan();
    auto* targets = new QHBoxLayout; targets->addWidget(m_target, 1); targets->addWidget(m_scan);
    form->addRow(QStringLiteral("本地实例（Windows 身份验证）"), targets); layout->addLayout(form);
    auto* note = new QLabel(QStringLiteral("此备份不含完整建表结构。恢复将按数据重建表，保留中文、数值和全部年度；不恢复原软件的索引、约束、存储过程或空表，不保证能在原软件中直接打开。已有数据库拒绝覆盖。"), this);
    note->setWordWrap(true); layout->addWidget(note);
    m_log = new QPlainTextEdit(this); m_log->setObjectName("jinsuiLog"); m_log->setReadOnly(true); layout->addWidget(m_log);
    auto* actions = new QHBoxLayout;
    m_back = new QPushButton(QStringLiteral("返回"), this);
    m_stop = new QPushButton(QStringLiteral("取消"), this);
    m_restore = new QPushButton(QStringLiteral("2. 恢复到本地实例"), this); m_restore->setObjectName("jinsuiRestore");
    actions->addWidget(m_back); actions->addStretch(); actions->addWidget(m_stop); actions->addWidget(m_restore); layout->addLayout(actions);
    connect(m_scan, &QPushButton::clicked, this, scan);
    connect(m_source, &QLineEdit::textChanged, this, &JinsuiRestoreWidget::invalidate);
    connect(m_browse, &QPushButton::clicked, this, [this]() {
        const auto path = QFileDialog::getOpenFileName(this, QStringLiteral("选择航天金穗财税通备份"), RestorePreferences::backupDirectory(),
            QStringLiteral("账套备份 (*.001 *.temp);;所有文件 (*)"));
        if (!path.isEmpty()) { m_source->setText(path); RestorePreferences::setBackupDirectory(QFileInfo(path).absolutePath()); }
    });
    connect(m_read, &QPushButton::clicked, this, &JinsuiRestoreWidget::readBackup);
    connect(m_restore, &QPushButton::clicked, this, &JinsuiRestoreWidget::restoreBackup);
    connect(m_stop, &QPushButton::clicked, this, [this]() { if (m_cancel) m_cancel->store(true); m_stop->setEnabled(false); });
    connect(m_back, &QPushButton::clicked, this, &JinsuiRestoreWidget::backToMain);
    connect(this, &JinsuiRestoreWidget::operationLog, m_log, &QPlainTextEdit::appendPlainText);
    setBusy(false);
}
JinsuiRestoreWidget::~JinsuiRestoreWidget() { if (m_worker) { m_cancel->store(true); m_worker->wait(); } }
void JinsuiRestoreWidget::invalidate() { m_analysis = {}; m_summary->clear(); m_restore->setEnabled(false); }
void JinsuiRestoreWidget::setBusy(bool busy) {
    setProperty("sessionBusyJinsuiRestore", busy); setAcceptDrops(!busy);
    for (auto* widget : QList<QWidget*>{m_source,m_database,m_target,m_scan,m_browse,m_read,m_back}) widget->setEnabled(!busy);
    m_stop->setEnabled(busy); m_restore->setEnabled(!busy && m_analysis.success);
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
        if (result->success) m_database->setText(JinsuiBackupRestorer::recommendedDatabase(*result));
        setBusy(false); emit operationFinished(result->success);
    });
    connect(m_worker, &QThread::finished, m_worker, &QObject::deleteLater); m_worker->start();
}
void JinsuiRestoreWidget::restoreBackup() {
    if (m_worker || !m_analysis.success) return;
    const auto drivers = T3BackupRestorer::availableDrivers();
    if (drivers.isEmpty() || m_target->currentData().toString().isEmpty()) { m_log->appendPlainText(QStringLiteral("请选择本地实例并安装 32 位 SQL Server ODBC 驱动。")); return; }
    T3SqlConnection connection; connection.server = m_target->currentData().toString(); connection.driver = drivers.first();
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
        setBusy(false); emit operationFinished(ok);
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
