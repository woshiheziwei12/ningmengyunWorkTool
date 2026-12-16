#include "counterpartyconversionwidget.h"
#include "Common/counterpartyconversion.h"
#include "Common/repairinputfileutils.h"
#include "Common/repairinputfilepickerwidget.h"
#include "Common/repairpathconfigwidget.h"
#include "Common/repairpathsettings.h"
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QLabel>
#include <QMimeData>
#include <QPushButton>
#include <QSharedPointer>
#include <QTextEdit>
#include <QThread>
#include <QUrl>
#include <QVBoxLayout>

namespace {
bool supported(const QString &path)
{
    const QFileInfo file(path);
    return file.isFile() && (file.suffix().compare("zip", Qt::CaseInsensitive) == 0
        || file.suffix().compare("json", Qt::CaseInsensitive) == 0);
}
}

CounterpartyConversionWidget::CounterpartyConversionWidget(QWidget *parent) : QWidget(parent)
{
    setAcceptDrops(true);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(24, 20, 24, 20);
    auto *title = new QLabel(QStringLiteral("往来单位转客户/供应商"), this);
    title->setObjectName("labelPageTitle");
    layout->addWidget(title);
    auto *description = new QLabel(QStringLiteral(
        "将往来单位明细分别合并到客户和供应商，同名单位复用。科目名称包含“预付”或“应付”时改为供应商，其他科目改为客户；"
        "同步更新期初、凭证等数据中的相关引用，删除往来单位类别。金额、年份不变，生成新文件并保留原文件及 ZIP 中的其他附件。"), this);
    description->setWordWrap(true);
    layout->addWidget(description);
    m_paths = new RepairPathConfigWidget(this);
    m_paths->setPathsChangedCallback([this] { refreshInputFiles(); });
    layout->addWidget(m_paths);
    m_files = new RepairInputFilePickerWidget({"*.zip", "*.json"}, this);
    m_files->setProcessCallback([this](const QStringList &paths) { processFiles(paths); });
    layout->addWidget(m_files);
    auto *drop = new QLabel(QStringLiteral("拖入 AccountSet.json 或导账 ZIP，留存后自动转换"), this);
    drop->setObjectName("labelRepairDropArea");
    drop->setWordWrap(true);
    drop->setMinimumHeight(80);
    drop->setAlignment(Qt::AlignCenter);
    layout->addWidget(drop);
    m_browse = new QPushButton(QStringLiteral("选择文件并转换"), this);
    m_browse->setObjectName("btnConvertCounterparty");
    layout->addWidget(m_browse);
    connect(m_browse, &QPushButton::clicked, this, [this] {
        const auto paths = QFileDialog::getOpenFileNames(this, QStringLiteral("选择导账包"),
            RepairPathSettings::inputDir(), QStringLiteral("导账数据 (*.zip *.json)"));
        processFiles(paths);
    });
    m_status = new QLabel(QStringLiteral("等待选择文件"), this);
    m_status->setWordWrap(true);
    layout->addWidget(m_status);
    m_log = new QTextEdit(this);
    m_log->setObjectName("counterpartyConversionLog");
    m_log->setReadOnly(true);
    layout->addWidget(m_log, 1);
    auto *back = new QPushButton(QStringLiteral("返回科目整理"), this);
    connect(back, &QPushButton::clicked, this, &CounterpartyConversionWidget::backToMain);
    layout->addWidget(back);
}

void CounterpartyConversionWidget::refreshInputFiles()
{
    if (!m_running) { m_paths->refreshPaths(); m_files->refreshFiles(); }
}

void CounterpartyConversionWidget::processFiles(const QStringList &paths)
{
    if (m_running || paths.isEmpty()) return;
    m_running = true;
    setProperty("sessionBusyCounterpartyConversion", true);
    m_files->setRunning(true);
    m_paths->setEnabled(false);
    m_browse->setEnabled(false);
    m_status->setText(QStringLiteral("正在转换 %1 个文件…").arg(paths.size()));
    const QString output = RepairPathSettings::outputDir();
    auto results = QSharedPointer<QList<CounterpartyConversion::Result>>::create();
    auto *thread = QThread::create([paths, output, results] {
        for (const auto &path : paths) results->append(CounterpartyConversion::convertFile(path, output));
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    connect(thread, &QThread::finished, this, [this, paths, results] {
        int failed = 0, changed = 0;
        for (int i = 0; i < results->size(); ++i) {
            const auto &r = results->at(i);
            QString message;
            if (!r.ok) { ++failed; message = QStringLiteral("失败：%1").arg(r.error); }
            else if (!r.changed) message = QStringLiteral("未找到往来单位类别，无需转换，未生成新文件。");
            else {
                ++changed;
                message = QStringLiteral("完成：%1\n往来单位 %2 个；新增明细 %3 个，合并同名 %4 个；客户科目 %5 个，供应商科目 %6 个；同步更新引用 %7 行。金额、年份未修改。")
                    .arg(r.outputPath).arg(r.sourceItems).arg(r.createdItems).arg(r.mergedItems)
                    .arg(r.customerAccounts).arg(r.supplierAccounts).arg(r.changedReferenceRows);
                for (auto it = r.changedReferenceLists.constBegin(); it != r.changedReferenceLists.constEnd(); ++it)
                    message += QStringLiteral("\n%1：更新 %2 行").arg(it.key()).arg(it.value().toInt());
            }
            m_log->append((QFileInfo(paths[i]).fileName() + '\n' + message).toHtmlEscaped().replace('\n', "<br>"));
        }
        m_status->setText(QStringLiteral("处理结束：已转换 %1 个，无需转换 %2 个，失败 %3 个。")
            .arg(changed).arg(paths.size() - changed - failed).arg(failed));
        m_running = false;
        setProperty("sessionBusyCounterpartyConversion", false);
        m_files->setRunning(false);
        m_paths->setEnabled(true);
        m_browse->setEnabled(true);
    });
    thread->start();
}

void CounterpartyConversionWidget::dragEnterEvent(QDragEnterEvent *event)
{
    if (m_running || !(event->possibleActions() & Qt::CopyAction)) return;
    for (const auto &url : event->mimeData()->urls()) {
        if (url.isLocalFile() && supported(url.toLocalFile())) {
            event->setDropAction(Qt::CopyAction); event->accept(); return;
        }
    }
}
void CounterpartyConversionWidget::dropEvent(QDropEvent *event)
{
    if (m_running || !(event->possibleActions() & Qt::CopyAction)) return;
    QStringList paths;
    for (const auto &url : event->mimeData()->urls()) {
        if (!url.isLocalFile() || !supported(url.toLocalFile())) continue;
        const QString retained = RepairInputFileUtils::copyDroppedFile(url.toLocalFile(), this);
        if (!retained.isEmpty()) paths.append(retained);
    }
    if (paths.isEmpty()) return;
    event->setDropAction(Qt::CopyAction); event->accept();
    refreshInputFiles();
    processFiles(paths);
}
