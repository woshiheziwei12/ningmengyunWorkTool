#include "RunHengRestoreWidget.h"
#include "Common/RunHengBackupConverter.h"
#include "Common/RestoreForm.h"
#include "Common/repairinputfileutils.h"
#include <QDesktopServices>
#include <QDragEnterEvent>
#include <QFormLayout>
#include <QMimeData>
#include <QThread>
#include <memory>

RunHengRestoreWidget::RunHengRestoreWidget(QWidget* parent)
    : QWidget(parent)
{
    setObjectName("runHengRestorePage");
    setAcceptDrops(true);
    auto* layout = new QVBoxLayout(this);
    layout->setSpacing(12);
    auto* intro = new QLabel(QStringLiteral("选择或拖入润衡主管会计 / 轻松会计的单账套 ACD 备份，生成导账用的 "
                                            "rhsj\\Rhzw01.db。无需安装原软件或连接 SQL Server。"),
        this);
    intro->setWordWrap(true);
    layout->addWidget(intro);
    m_form = new QWidget(this);
    auto* form = new QFormLayout(m_form);
    form->setContentsMargins(0, 0, 0, 0);
    form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    auto addPath = [&](const QString& title, const QString& action, const QString& name, QLineEdit*& edit) {
        auto* row = new QHBoxLayout;
        edit = new QLineEdit(m_form);
        edit->setObjectName(name);
        edit->setAcceptDrops(false);
        auto* button = new QPushButton(action, m_form);
        button->setObjectName(name + "Browse");
        button->setProperty("grayButton", true);
        row->addWidget(edit, 1);
        row->addWidget(button);
        form->addRow(title, row);
        return button;
    };
    auto* browse = addPath(QStringLiteral("备份包"), QStringLiteral("选择备份"), "runHengSource", m_source);
    auto* folder = new RestoreForm::BackupDirectory(m_form, "runHeng", m_source);
    form->insertRow(0, folder);
    auto* choose = addPath(QStringLiteral("输出目录"), QStringLiteral("选择目录"), "runHengOutput", m_output);
    m_source->setPlaceholderText(QStringLiteral("原文件名以 ZW 和两位账套编号开头"));
    m_output->setPlaceholderText(QStringLiteral("默认使用备份所在目录"));
    layout->addWidget(m_form);
    auto* note = new QLabel(
        QStringLiteral(
            "新建“备份文件名_RunHeng”目录，保留全部凭证及原状态。现有导账工具只采集分录状态为 2 的凭证。"),
        this);
    note->setWordWrap(true);
    layout->addWidget(note);
    m_log = new QPlainTextEdit(this);
    m_log->setObjectName("runHengLog");
    RestoreForm::configureLog(m_log);
    layout->addWidget(m_log, 1);
    auto* actions = new QHBoxLayout;
    m_back = new QPushButton(QStringLiteral("返回"), this);
    m_open = new QPushButton(QStringLiteral("打开结果目录"), this);
    m_start = new QPushButton(QStringLiteral("恢复为导账数据库"), this);
    m_back->setObjectName("runHengBack");
    m_open->setObjectName("runHengOpen");
    m_start->setObjectName("runHengRestore");
    m_start->setProperty("flatGreen", true);
    m_back->setProperty("grayButton", true);
    m_open->setProperty("grayButton", true);
    m_open->setEnabled(false);
    actions->addWidget(m_back);
    actions->addStretch();
    actions->addWidget(m_open);
    actions->addWidget(m_start);
    layout->addLayout(actions);
    connect(m_back, &QPushButton::clicked, this, &RunHengRestoreWidget::backToMain);
    connect(browse, &QPushButton::clicked, this, [this, folder] {
        const auto file = QFileDialog::getOpenFileName(this, QStringLiteral("选择润衡备份"),
            RestorePreferences::backupDirectory(), QStringLiteral("润衡备份 (*.acd *.ACD)"));
        if (!file.isEmpty()) {
            m_source->setText(QDir::toNativeSeparators(file));
            folder->save(QFileInfo(file).absolutePath());
        }
    });
    connect(choose, &QPushButton::clicked, this, [this] {
        const auto path = QFileDialog::getExistingDirectory(this, QStringLiteral("选择输出目录"),
            m_output->text().isEmpty() ? QFileInfo(m_source->text()).absolutePath() : m_output->text());
        if (!path.isEmpty())
            m_output->setText(QDir::toNativeSeparators(path));
    });
    for (auto* edit : { m_source, m_output })
        connect(edit, &QLineEdit::textChanged, this, [this] {
            m_open->setEnabled(false);
            m_log->clear();
        });
    connect(m_open, &QPushButton::clicked, this,
        [this] { QDesktopServices::openUrl(QUrl::fromLocalFile(m_directory)); });
    connect(m_start, &QPushButton::clicked, this, &RunHengRestoreWidget::restore);
    connect(this, &RunHengRestoreWidget::progress, this, [this](int n, int total, const QString& activity) {
        if (!m_cancel)
            m_log->setPlainText(QStringLiteral("%1 / %2    %3").arg(n + 1).arg(total).arg(activity));
    });
}

RunHengRestoreWidget::~RunHengRestoreWidget()
{
    m_cancel = true;
    if (m_worker)
        m_worker->wait();
}

void RunHengRestoreWidget::restore()
{
    if (m_worker) {
        m_cancel = true;
        m_start->setEnabled(false);
        m_log->setPlainText(QStringLiteral("正在取消并关闭本次数据库…"));
        return;
    }
    const auto input = m_source->text().trimmed();
    auto output = m_output->text().trimmed();
    if (output.isEmpty())
        output = QFileInfo(input).absolutePath();
    m_cancel = false;
    setProperty("sessionBusyRunHeng", true);
    setAcceptDrops(false);
    m_form->setEnabled(false);
    m_back->setEnabled(false);
    m_open->setEnabled(false);
    m_start->setText(QStringLiteral("取消恢复"));
    m_log->setPlainText(QStringLiteral("正在读取备份并核对表结构…"));
    auto r = std::make_shared<RunHengBackup::Result>();
    m_worker = QThread::create([this, r, input, output] {
        *r = RunHengBackup::convert(
            input, output, [this](int n, int total, const QString& name) { emit progress(n, total, name); },
            &m_cancel);
    });
    connect(m_worker, &QThread::finished, this, [this, r] {
        m_worker = nullptr;
        m_form->setEnabled(true);
        m_back->setEnabled(true);
        m_start->setEnabled(true);
        m_start->setText(QStringLiteral("恢复为导账数据库"));
        setAcceptDrops(true);
        setProperty("sessionBusyRunHeng", false);
        if (!r->error.isEmpty()) {
            m_log->setPlainText(r->error);
            return;
        }
        m_directory = r->directory;
        m_open->setEnabled(true);
        m_log->setPlainText(
            QStringLiteral("已恢复 %1（%2），启用日期 %3。\n"
                           "12 张表已重新打开并核对。科目 %4 个，历年期初 %5 条，凭证 %6 张，分录 %7 条。\n"
                           "凭证主表状态 2 有 %8 张，状态 0 有 %9 张，均按原值保留。\n\n")
                .arg(r->accountName, r->accountId, r->startDate)
                .arg(r->subjects)
                .arg(r->balances)
                .arg(r->vouchers)
                .arg(r->entries)
                .arg(r->statusTwo)
                .arg(r->statusZero)
            + QStringLiteral("在导账工具中选择“润衡主管会计/轻松会计”，选择以下目录（含 rhsj）：\n")
            + QDir::toNativeSeparators(r->directory));
    });
    connect(m_worker, &QThread::finished, m_worker, &QObject::deleteLater);
    m_worker->start();
}

static QString droppedAcd(const QMimeData* data)
{
    const auto urls = data->urls();
    if (urls.size() != 1 || !urls.first().isLocalFile())
        return {};
    const QFileInfo file(urls.first().toLocalFile());
    return file.isFile() && file.suffix().toLower() == "acd" ? file.absoluteFilePath() : QString();
}

void RunHengRestoreWidget::dragEnterEvent(QDragEnterEvent* event)
{
    if (!m_worker && event->possibleActions().testFlag(Qt::CopyAction)
        && !droppedAcd(event->mimeData()).isEmpty()) {
        event->setDropAction(Qt::CopyAction);
        event->accept();
    }
}

void RunHengRestoreWidget::dropEvent(QDropEvent* event)
{
    if (m_worker || !event->possibleActions().testFlag(Qt::CopyAction))
        return;
    const auto path = droppedAcd(event->mimeData());
    if (path.isEmpty())
        return;
    const auto copy = RepairInputFileUtils::copyDroppedFile(path, this);
    if (copy.isEmpty())
        return;
    m_source->setText(QDir::toNativeSeparators(copy));
    event->setDropAction(Qt::CopyAction);
    event->accept();
}
