#include "LixinRestoreWidget.h"
#include "Common/LixinBackupConverter.h"
#include "Common/RestoreForm.h"
#include "Common/repairinputfileutils.h"
#include <QDesktopServices>
#include <QDragEnterEvent>
#include <QFileDialog>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QThread>
#include <QVBoxLayout>
#include <memory>

LixinRestoreWidget::LixinRestoreWidget(QWidget* parent) : QWidget(parent)
{
    setObjectName("lixinRestorePage");
    setAcceptDrops(true);
    auto* layout = new QVBoxLayout(this);
    layout->setSpacing(12);
    auto* intro = new QLabel(QStringLiteral("选择或拖入利信单账套 .LBK 备份，生成导账用的两个 MDB 文件。无需安装利信或连接 SQL Server。"), this);
    intro->setWordWrap(true);
    layout->addWidget(intro);

    auto* form = new QFormLayout;
    form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    auto addPath = [&](const QString& label, QLineEdit*& edit, const QString& action) {
        auto* row = new QHBoxLayout;
        edit = new QLineEdit(this);
        edit->setAcceptDrops(false);
        auto* button = new QPushButton(action, this);
        button->setProperty("grayButton", true);
        row->addWidget(edit, 1);
        row->addWidget(button);
        form->addRow(label, row);
        return button;
    };
    auto* browse = addPath(QStringLiteral("备份包"), m_source, QStringLiteral("选择备份"));
    auto* directory = new RestoreForm::BackupDirectory(this, "lixin", m_source);
    layout->addWidget(directory);
    m_source->setPlaceholderText(QStringLiteral("选择或拖入备份包"));
    auto* choose = addPath(QStringLiteral("输出目录"), m_output, QStringLiteral("选择目录"));
    m_source->setObjectName("lixinSource");
    m_output->setObjectName("lixinOutput");
    m_output->setPlaceholderText(QStringLiteral("默认使用备份所在目录"));
    layout->addLayout(form);
    auto* note = new QLabel(QStringLiteral("将新建“备份文件名_MDB”子目录，不覆盖已有文件。转换仅重建导账数据，不保证原软件可直接打开。"), this);
    note->setWordWrap(true);
    layout->addWidget(note);
    m_log = new QPlainTextEdit(this);
    RestoreForm::configureLog(m_log);
    layout->addWidget(m_log, 1);

    auto* actions = new QHBoxLayout;
    auto* back = new QPushButton(QStringLiteral("返回"), this);
    m_open = new QPushButton(QStringLiteral("打开结果目录"), this);
    m_open->setEnabled(false);
    auto* start = new QPushButton(QStringLiteral("转换为 MDB"), this);
    start->setObjectName("lixinConvert");
    start->setProperty("flatGreen", true);
    back->setProperty("grayButton", true);
    m_open->setProperty("grayButton", true);
    actions->addWidget(back);
    actions->addStretch();
    actions->addWidget(m_open);
    actions->addWidget(start);
    layout->addLayout(actions);
    connect(back, &QPushButton::clicked, this, &LixinRestoreWidget::backToMain);
    connect(browse, &QPushButton::clicked, this, [this, directory]() {
        const auto path = QFileDialog::getOpenFileName(this, QStringLiteral("选择利信备份"),
            RestorePreferences::backupDirectory(), QStringLiteral("利信备份 (*.lbk *.LBK)"));
        if (!path.isEmpty()) {
            m_source->setText(QDir::toNativeSeparators(path));
            directory->save(QFileInfo(path).absolutePath());
        }
    });
    connect(choose, &QPushButton::clicked, this, [this]() {
        const auto path = QFileDialog::getExistingDirectory(this, QStringLiteral("选择输出目录"),
            m_output->text().isEmpty() ? QFileInfo(m_source->text()).absolutePath() : m_output->text());
        if (!path.isEmpty()) m_output->setText(QDir::toNativeSeparators(path));
    });
    for (auto* edit : {m_source, m_output}) {
        connect(edit, &QLineEdit::textChanged, this, [this]() {
            m_open->setEnabled(false);
            m_log->clear();
        });
    }
    connect(m_open, &QPushButton::clicked, this, [this]() {
        QDesktopServices::openUrl(QUrl::fromLocalFile(m_resultDirectory));
    });
    connect(start, &QPushButton::clicked, this, &LixinRestoreWidget::convert);
    connect(this, &LixinRestoreWidget::progress, this, [this](int current, int total, const QString& table) {
        m_log->setPlainText(QStringLiteral("正在转换第 %1 / %2 张表  %3").arg(current + 1).arg(total).arg(table));
    });
}

LixinRestoreWidget::~LixinRestoreWidget()
{
    if (m_worker) m_worker->wait();
}

void LixinRestoreWidget::convert()
{
    if (m_worker) return;
    const auto source = m_source->text().trimmed();
    auto output = m_output->text().trimmed();
    if (output.isEmpty()) output = QFileInfo(source).absolutePath();
    setProperty("sessionBusyLixin", true);
    setAcceptDrops(false);
    setEnabled(false);
    m_log->setPlainText(QStringLiteral("正在读取备份…"));
    auto result = std::make_shared<LixinBackup::Result>();
    m_worker = QThread::create([this, result, source, output]() {
        *result = LixinBackup::convert(source, output, [this](int current, int total, const QString& name) {
            emit progress(current, total, name);
        });
    });
    connect(m_worker, &QThread::finished, this, [this, result]() {
        m_worker = nullptr;
        setEnabled(true);
        setAcceptDrops(true);
        setProperty("sessionBusyLixin", false);
        m_open->setEnabled(result->error.isEmpty());
        if (!result->error.isEmpty()) {
            m_log->setPlainText(result->error);
            return;
        }
        m_resultDirectory = QFileInfo(result->mainFile).absolutePath();
        m_log->setPlainText(QStringLiteral("已转换 %1（%2）\n已核对 %3 张表，科目余额 %4 条，凭证 %5 张，分录 %6 条。")
            .arg(result->accountName, result->accountId).arg(result->tables).arg(result->balances)
            .arg(result->vouchers).arg(result->entries));
        if (!result->emptyTables.isEmpty())
            m_log->appendPlainText(QStringLiteral("备份缺少以下辅助核算表，已补建空表，未补造数据：%1").arg(result->emptyTables.join("、")));
        m_log->appendPlainText(QStringLiteral("\n请将两个文件保留在同一目录，在导账工具中选择利信财务软件并读取 LexsenMain.mdb。\n%1\n%2")
            .arg(QDir::toNativeSeparators(result->mainFile), QDir::toNativeSeparators(result->accountFile)));
    });
    connect(m_worker, &QThread::finished, m_worker, &QObject::deleteLater);
    m_worker->start();
}

static QString droppedBackup(const QMimeData* mime)
{
    const auto urls = mime->urls();
    if (urls.size() != 1 || !urls.first().isLocalFile()) return {};
    const QFileInfo file(urls.first().toLocalFile());
    return file.isFile() && file.suffix().toLower() == "lbk" ? file.absoluteFilePath() : QString();
}

void LixinRestoreWidget::dragEnterEvent(QDragEnterEvent* event)
{
    if (!m_worker && event->possibleActions().testFlag(Qt::CopyAction) && !droppedBackup(event->mimeData()).isEmpty()) {
        event->setDropAction(Qt::CopyAction);
        event->accept();
    }
}

void LixinRestoreWidget::dropEvent(QDropEvent* event)
{
    if (m_worker || !event->possibleActions().testFlag(Qt::CopyAction)) return;
    const auto path = droppedBackup(event->mimeData());
    if (path.isEmpty()) return;
    const auto copy = RepairInputFileUtils::copyDroppedFile(path, this);
    if (copy.isEmpty()) return;
    m_source->setText(QDir::toNativeSeparators(copy));
    event->setDropAction(Qt::CopyAction);
    event->accept();
}
