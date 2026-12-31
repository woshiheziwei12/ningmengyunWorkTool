#include "BakRestoreWidget.h"
#include "Common/RestoreForm.h"
#include "Common/SqlRestoreRouting.h"
#include "Common/SqlTargetSelector.h"
#include "Common/repairinputfileutils.h"
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QMessageBox>
#include <QMimeData>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHash>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QSet>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QThread>
#include <QVBoxLayout>
#include <algorithm>

namespace {
QLineEdit* namedEdit(QWidget* parent, const char* name, const QString& placeholder)
{
    auto* edit = new QLineEdit(parent);
    edit->setObjectName(QString::fromLatin1(name));
    edit->setPlaceholderText(placeholder);
    edit->setAcceptDrops(false);
    return edit;
}
QTableWidgetItem* textItem(const QString& text)
{
    auto* item = new QTableWidgetItem(text);
    item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
    item->setToolTip(text);
    return item;
}
QString entryError(const BakBackupEntry& entry)
{
    if (!entry.readError.isEmpty()) return entry.readError;
    if (!entry.analysis.error.isEmpty()) return entry.analysis.error;
    if (entry.backupType != 1) return QStringLiteral("仅支持恢复完整数据库备份");
    if (!entry.analysis.success) return QStringLiteral("尚未通过目标实例校验");
    return QStringLiteral("版本兼容，可选择恢复");
}
}

BakRestoreWidget::BakRestoreWidget(QWidget* parent, Mode mode) : QWidget(parent), m_mode(mode)
{
    const bool suda = isSuda();
    const bool qiyou = mode == Mode::Qiyou3E;
    const bool a6 = mode == Mode::AisinoA6;
    const bool localPicker = qiyou || a6;
    setObjectName(qiyou ? QStringLiteral("qiyouRestorePage") : mode == Mode::Suda5000 ? QStringLiteral("suda5000RestorePage") : suda ? QStringLiteral("suda3000RestorePage") : QStringLiteral("bakRestorePage"));
    if (a6) setObjectName(QStringLiteral("aisinoA6RestorePage"));
    setAcceptDrops(true);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(24, 20, 24, 20);
    layout->setSpacing(12);
    auto* title = new QLabel(mode == Mode::Suda5000 ? QStringLiteral("速达 5000 恢复") : suda ? QStringLiteral("速达 3000 恢复") : QStringLiteral("BAK 文件恢复"), this);
    title->setObjectName(QStringLiteral("labelPageTitle"));
    layout->addWidget(title);
    auto* intro = new QLabel(suda ? QStringLiteral("选择或拖入速达备份。读取后会自动选择兼容的 SQL Server 实例并填入默认目录。勾选备份集并恢复后，将识别速达版本并登记账套。")
        : QStringLiteral("选择或拖入 BAK 文件或目录。读取后自动匹配兼容实例，再勾选要恢复的备份。目录扫描包含子目录，不进入目录链接。"), this);
    if (qiyou) {
        title->setText(QStringLiteral("企友 3E 恢复与控制库重建"));
        intro->setText(QStringLiteral("选择或拖入企友 3E 的 ZIP 或 BAK。勾选要恢复的业务库，工具将在本机重建导账用控制库 CF3E_Admin，登记并核对账套列表。"));
    } else if (a6) {
        title->setText(QStringLiteral("航天信息 A6 恢复"));
        intro->setText(QStringLiteral("选择或拖入航天 A6 的 DAT 或 BAK 备份。恢复到本机 SQL Server 后，工具会核对总账启用年月，并在 acc_sys 中登记账套供导账工具选择。"));
    }
    intro->setWordWrap(true);
    layout->addWidget(intro);

    auto* sourceRow = new QHBoxLayout;
    m_source = namedEdit(this, "bakSource", suda ? QStringLiteral("速达备份文件（.SDF、.SDB、.SDQ、.BAK）") : QStringLiteral("BAK 文件或包含 BAK 的目录"));
    m_backupDirectory = new RestoreForm::BackupDirectory(this, "bak", m_source, mode == Mode::Bak);
    layout->addWidget(m_backupDirectory);
    if (a6) m_source->setPlaceholderText(QStringLiteral("航天信息 A6 备份（.dat、.bak）"));
    if (qiyou) m_source->setPlaceholderText(QStringLiteral("企友 3E 备份（.zip、.bak）"));
    m_fileButton = new QPushButton(QStringLiteral("选择备份"), this);
    m_fileButton->setObjectName(QStringLiteral("bakChooseFile"));
    m_directoryButton = new QPushButton(QStringLiteral("选择目录"), this);
    m_directoryButton->setObjectName(QStringLiteral("bakChooseDirectory"));
    m_directoryButton->setVisible(mode == Mode::Bak);
    sourceRow->addWidget(new QLabel(QStringLiteral("备份包"), this));
    sourceRow->addWidget(m_source, 1);
    sourceRow->addWidget(m_fileButton);
    sourceRow->addWidget(m_directoryButton);
    layout->addLayout(sourceRow);

    auto* stagingRow = new QHBoxLayout;
    stagingRow->addWidget(new QLabel(QStringLiteral("备份暂存"), this));
    m_staging = namedEdit(this, "bakStaging", localPicker ? QStringLiteral("本机留空使用 D:\\Backup，也可填写可读的 UNC 共享目录")
        : QStringLiteral("本机留空使用 D:\\Backup；211 自动使用共享目录"));
    RestorePreferences::bindStaging(m_staging);
    m_stagingButton = new QPushButton(QStringLiteral("选择暂存目录"), this);
    stagingRow->addWidget(m_staging, 1);
    stagingRow->addWidget(m_stagingButton);
    layout->addLayout(stagingRow);
    auto* stagingHint = new QLabel(QStringLiteral("本机优先直接读取源文件；无法访问时使用暂存目录。恢复到 211 时自动使用 \\\\192.168.1.211\\hzw，也可指定 SQL Server 能读取的 UNC 共享目录。修改暂存目录后可重新校验目标。"), this);
    if (localPicker) stagingHint->setText(QStringLiteral("本机 SQL Server 无法直接读取备份时，使用上方暂存目录。可填写 SQL Server 可读的共享路径。"));
    stagingHint->setWordWrap(true);
    layout->addWidget(stagingHint);
    if (!localPicker) {
        m_remoteAgent = new QCheckBox(QStringLiteral("优先使用 211 助手（本机压缩上传，211 校验并解压）"), this);
        m_remoteAgent->setObjectName("bakRemoteAgent");
        m_remoteAgent->setChecked(true);
        layout->addWidget(m_remoteAgent);
    }
    m_readButton = new QPushButton(QStringLiteral("1. 读取备份与版本"), this);
    m_readButton->setObjectName(QStringLiteral("bakRead"));
    m_readButton->setProperty("flatGreen", true);
    layout->addWidget(m_readButton);

    auto* targetBox = new QGroupBox(QStringLiteral("2. 确认恢复实例（读取后自动匹配，可改选）"), this);
    auto* form = new QFormLayout(targetBox);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    m_target = new QComboBox(this);
    m_target->setObjectName(QStringLiteral("bakTargetServer"));
    if (localPicker) m_target->setProperty("localOnly", true);
    SqlTargetSelector::populate(m_target);
    form->addRow(QStringLiteral("恢复到"), SqlTargetSelector::control(m_target));
    m_auth = new QLabel(this);
    form->addRow(QStringLiteral("验证方式"), m_auth);
    m_driver = new QComboBox(this);
    m_driver->setObjectName(QStringLiteral("bakDriver"));
    m_driver->addItems(T3BackupRestorer::availableDrivers());
    form->addRow(QStringLiteral("ODBC 驱动"), m_driver);
    m_trust = new QCheckBox(QStringLiteral("信任服务器证书（适用于本机或自签名证书）"), this);
    m_trust->setChecked(true);
    form->addRow(m_trust);
    m_testButton = new QPushButton(QStringLiteral("测试连接"), this);
    m_testButton->setObjectName(QStringLiteral("bakTestConnection"));
    form->addRow(m_testButton);
    m_summary = new QLabel(QStringLiteral("读取备份后显示来源版本、兼容版本和自动选择的实例。"), this);
    m_summary->setObjectName(QStringLiteral("bakSummary"));
    m_summary->setWordWrap(true);
    m_summary->setTextFormat(Qt::PlainText);
    layout->addWidget(m_summary);
    layout->addWidget(targetBox);

    auto* selectionRow = new QHBoxLayout;
    m_selectAllButton = new QPushButton(QStringLiteral("全选可恢复项"), this);
    m_selectAllButton->setObjectName(QStringLiteral("bakSelectAll"));
    m_selectionSummary = new QLabel(this);
    m_selectionSummary->setObjectName(QStringLiteral("bakSelectionSummary"));
    m_selectionSummary->setWordWrap(true);
    selectionRow->addWidget(m_selectAllButton);
    selectionRow->addWidget(m_selectionSummary, 1);
    layout->addLayout(selectionRow);
    m_table = new QTableWidget(0, ColumnCount, this);
    m_table->setObjectName(QStringLiteral("bakEntries"));
    m_table->setHorizontalHeaderLabels({QStringLiteral("恢复"), QStringLiteral("BAK 文件 / 备份集"),
        QStringLiteral("原数据库"), QStringLiteral("来源 SQL Server 版本"), QStringLiteral("内部版本"),
        QStringLiteral("兼容级别"), QStringLiteral("备份类型"), QStringLiteral("备份时间"),
        QStringLiteral("目标数据库名（可修改）"), QStringLiteral("状态 / 目标兼容性")});
    if (a6) m_table->horizontalHeaderItem(File)->setText(QStringLiteral("账套名称 / 备份集"));
    const int widths[] = {60, 240, 205, 250, 85, 85, 110, 165, 230, 320};
    for (int column = 0; column < ColumnCount; ++column) m_table->setColumnWidth(column, widths[column]);
    m_table->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    m_table->horizontalHeader()->setStretchLastSection(true);
    m_table->verticalHeader()->setDefaultSectionSize(38);
    m_table->setMinimumHeight(190);
    m_table->setAcceptDrops(false);
    m_table->viewport()->setAcceptDrops(false);
    if (mode != Mode::Bak) {
        m_table->horizontalHeaderItem(Status)->setText(QStringLiteral("状态"));
        if (!a6) m_table->horizontalHeaderItem(File)->setText(QStringLiteral("备份文件 / 备份集"));
        auto* details = new QCheckBox(QStringLiteral("显示版本详情"), this);
        details->setObjectName("bakShowVersions");
        selectionRow->addWidget(details);
        const auto showDetails = [this](bool show) {
            auto* header = m_table->horizontalHeader();
            header->setStretchLastSection(show);
            for (int column = SourceVersion; column <= BackupType; ++column)
                m_table->setColumnHidden(column, !show);
            header->setSectionResizeMode(show ? QHeaderView::Interactive : QHeaderView::Stretch);
            header->setSectionResizeMode(Selected, QHeaderView::Fixed);
            m_table->setColumnWidth(Selected, 72);
        };
        connect(details, &QCheckBox::toggled, this, showDetails);
        showDetails(false);
    }
    m_table->setWordWrap(false);
    m_table->setAlternatingRowColors(true);
    layout->addWidget(m_table);

    auto* paths = new QFormLayout;
    paths->setRowWrapPolicy(QFormLayout::WrapLongRows);
    m_dataDirectory = namedEdit(this, "bakDataDirectory", QStringLiteral("留空使用所选实例的默认数据目录"));
    m_logDirectory = namedEdit(this, "bakLogDirectory", QStringLiteral("留空使用所选实例的默认日志目录"));
    paths->addRow(QStringLiteral("服务器数据目录"), m_dataDirectory);
    paths->addRow(QStringLiteral("服务器日志目录"), m_logDirectory);
    layout->addLayout(paths);
    auto* note = new QLabel(suda ? QStringLiteral("目标业务库名使用“前缀_账套标识”。识别成功后登记到同前缀控制库并回读确认。无法唯一识别时保留业务库并提示原因。")
        : QStringLiteral("按原始备份内容恢复数据库，不添加软件账套登记。同名数据库拒绝覆盖；可修改目标库名。读取失败、差异备份和日志备份保留在清单中，仅完整数据库备份可勾选。"), this);
    if (qiyou) note->setText(QStringLiteral("同一备份已恢复时，只核对或补建控制库。来源不符的同名库不覆盖。账套名取自业务库 Sys_Zt，仅登记到本工具的 CF3E_Admin.dbo.Zt_Gl，供导账选账。"));
    if (a6) note->setText(QStringLiteral("账套名取自备份描述，缺失时使用原库名。同一备份已恢复时只核对或补建登记，不覆盖已有库。仅向本工具创建的 acc_sys.dbo.accinfo 写入新登记。"));
    note->setWordWrap(true);
    layout->addWidget(note);
    m_progress = new QProgressBar(this);
    m_progress->setRange(0, 1);
    m_progress->setValue(0);
    layout->addWidget(m_progress);
    m_log = new QPlainTextEdit(this);
    m_log->setObjectName(QStringLiteral("bakRestoreLog"));
    RestoreForm::configureLog(m_log);
    layout->addWidget(m_log);
    auto* actions = new QHBoxLayout;
    m_backButton = new QPushButton(QStringLiteral("返回"), this);
    m_stopButton = new QPushButton(QStringLiteral("取消读取"), this);
    m_stopButton->setObjectName(QStringLiteral("bakStop"));
    m_restoreButton = new QPushButton(localPicker ? QStringLiteral("3. 恢复并登记控制库") : QStringLiteral("3. 恢复所选数据库"), this);
    m_restoreButton->setObjectName(QStringLiteral("bakRestore"));
    m_restoreButton->setProperty("flatGreen", true);
    actions->addWidget(m_backButton);
    actions->addStretch();
    actions->addWidget(m_stopButton);
    actions->addWidget(m_restoreButton);
    layout->addLayout(actions);
    for (auto* button : {m_fileButton, m_directoryButton, m_stagingButton, m_testButton,
            m_selectAllButton, m_backButton, m_stopButton}) button->setProperty("grayButton", true);

    connect(this, &BakRestoreWidget::operationLog, m_log, &QPlainTextEdit::appendPlainText);
    connect(m_fileButton, &QPushButton::clicked, this, [this,suda,qiyou,a6]() {
        const QString path = QFileDialog::getOpenFileName(this, m_fileButton->text(), RestorePreferences::backupDirectory(),
            a6 ? QStringLiteral("航天信息 A6 备份 (*.dat *.bak)") :
            qiyou ? QStringLiteral("企友 3E 备份 (*.zip *.bak)") : suda ? QStringLiteral("速达备份 (*.bak *.sdb *.sdq *.sdf);;所有文件 (*)") : QStringLiteral("SQL Server 备份 (*.bak *.BAK)"));
        if (!path.isEmpty()) {
            m_backupDirectory->save(QFileInfo(path).absolutePath());
            m_source->setText(QDir::toNativeSeparators(path));
        }
    });
    connect(m_directoryButton, &QPushButton::clicked, this, [this]() {
        const QString path = QFileDialog::getExistingDirectory(this, QStringLiteral("选择包含 BAK 的目录"), RestorePreferences::backupDirectory());
        if (!path.isEmpty()) {
            m_backupDirectory->save(path);
            m_source->setText(QDir::toNativeSeparators(path));
        }
    });
    connect(m_stagingButton, &QPushButton::clicked, this, [this]() {
        const QString path = QFileDialog::getExistingDirectory(this, QStringLiteral("选择备份暂存目录"), m_staging->text());
        if (!path.isEmpty()) m_staging->setText(QDir::toNativeSeparators(path));
    });
    connect(m_source, &QLineEdit::textChanged, this, &BakRestoreWidget::invalidateAnalysis);
    connect(m_readButton, &QPushButton::clicked, this, &BakRestoreWidget::readBackups);
    connect(m_testButton, &QPushButton::clicked, this, &BakRestoreWidget::testConnection);
    connect(m_target, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &BakRestoreWidget::targetChanged);
    connect(m_driver, &QComboBox::currentTextChanged, this, &BakRestoreWidget::targetChanged);
    connect(m_trust, &QCheckBox::toggled, this, &BakRestoreWidget::targetChanged);
    connect(m_table, &QTableWidget::itemChanged, this, [this]() { updateSelectionState(); });
    connect(m_selectAllButton, &QPushButton::clicked, this, [this]() {
        bool allChecked = true;
        for (int row = 0; row < m_table->rowCount(); ++row)
            if (eligible(row) && m_table->item(row, Selected)->checkState() != Qt::Checked) allChecked = false;
        const QSignalBlocker blocker(m_table);
        for (int row = 0; row < m_table->rowCount(); ++row) {
            if (allChecked) m_table->item(row, Selected)->setCheckState(Qt::Unchecked);
            else if (eligible(row)) m_table->item(row, Selected)->setCheckState(Qt::Checked);
        }
        updateSelectionState();
    });
    connect(m_restoreButton, &QPushButton::clicked, this, &BakRestoreWidget::restoreSelected);
    connect(m_backButton, &QPushButton::clicked, this, &BakRestoreWidget::backToMain);
    connect(m_stopButton, &QPushButton::clicked, this, [this]() {
        if (m_stop) m_stop->store(true);
        m_stopButton->setEnabled(false);
        m_log->appendPlainText(QStringLiteral("已请求停止；正在恢复的数据库会完成后再停止后续项。"));
    });
    targetChanged();
    setBusy(false);
}

BakRestoreWidget::~BakRestoreWidget()
{
    if (m_worker) {
        if (m_stop) m_stop->store(true);
        m_worker->wait();
    }
}

T3SqlConnection BakRestoreWidget::connectionOptions() const
{
    T3SqlConnection options;
    options.server = m_target->currentData().toString();
    options.windowsAuthentication = !SqlTargetSelector::isRemote(m_target);
    if (!options.windowsAuthentication) SqlServerCredentials::apply211(options);
    options.driver = m_driver->currentText();
    options.trustServerCertificate = m_trust->isChecked();
    return options;
}

bool BakRestoreWidget::eligible(int row) const
{
    if (row < 0 || row >= m_batch.entries.size()) return false;
    const auto& entry = m_batch.entries.at(row);
    return entry.analysis.success && BakBackupRestorer::isRestorable(entry);
}

QVector<Qt::CheckState> BakRestoreWidget::defaultChecks(bool singleFile) const
{
    QVector<Qt::CheckState> checks(m_batch.entries.size(), Qt::Unchecked);
    QHash<QString, int> latestByDatabase;
    for (int row = 0; row < m_batch.entries.size(); ++row) {
        if (!eligible(row)) continue;
        if (singleFile) {
            const auto& backup = m_batch.entries.at(row).analysis.sets.first();
            const QString name = backup.databaseName.toCaseFolded();
            const int previous = latestByDatabase.value(name, -1);
            if (previous >= 0) {
                const auto& other = m_batch.entries.at(previous).analysis.sets.first();
                // HEADERONLY finish times use the sortable yyyy-MM-dd HH:mm:ss format.
                if (backup.backupDate < other.backupDate ||
                    (backup.backupDate == other.backupDate && backup.position <= other.position)) continue;
                checks[previous] = Qt::Unchecked;
            }
            latestByDatabase.insert(name, row);
        }
        checks[row] = Qt::Checked;
    }
    return checks;
}

QVector<BakRestoreSelection> BakRestoreWidget::selections() const
{
    QVector<BakRestoreSelection> result;
    for (int row = 0; row < m_table->rowCount(); ++row) {
        const auto* check = m_table->item(row, Selected);
        const auto* name = m_table->item(row, TargetDatabase);
        if (check && name && check->checkState() == Qt::Checked) result.append({row, name->text()});
    }
    return result;
}

void BakRestoreWidget::invalidateAnalysis()
{
    if (m_busy) return;
    m_batch = BakBackupBatch();
    m_table->setRowCount(0);
    m_summary->setText(QStringLiteral("读取备份后显示来源版本、兼容版本和自动选择的实例。"));
    m_progress->setValue(0);
    updateSelectionState();
}

void BakRestoreWidget::setBusy(bool busy, bool restoring)
{
    m_busy = busy;
    setProperty("sessionBusyBakRestore", busy);
    setAcceptDrops(!busy);
    m_backupDirectory->setEnabled(!busy);
    if (m_remoteAgent) m_remoteAgent->setEnabled(!busy && SqlTargetSelector::isRemote(m_target));
    for (QWidget* widget : QList<QWidget*>{m_source, m_fileButton, m_directoryButton, m_staging,
            m_stagingButton, m_readButton, m_target, m_driver, m_trust, m_table,
            m_dataDirectory, m_logDirectory, m_backButton}) widget->setEnabled(!busy);
    m_testButton->setEnabled(!busy && SqlTargetSelector::hasTarget(m_target));
    m_stopButton->setEnabled(busy);
    m_stopButton->setText(restoring ? QStringLiteral("停止后续恢复") : QStringLiteral("取消读取"));
    m_progress->setRange(0, busy ? 0 : 1);
    updateSelectionState();
}

void BakRestoreWidget::updateSelectionState()
{
    if (!m_table) return;
    int available = 0, checkedAvailable = 0;
    const QSignalBlocker blocker(m_table);
    for (int row = 0; row < m_table->rowCount(); ++row) {
        auto* check = m_table->item(row, Selected);
        if (check) {
            // An invalid selection may be cleared, but an invalid unchecked row cannot be selected.
            check->setFlags(eligible(row) || check->checkState() == Qt::Checked
                ? Qt::ItemIsEnabled | Qt::ItemIsUserCheckable : Qt::NoItemFlags);
        }
        if (eligible(row)) {
            ++available;
            if (check && check->checkState() == Qt::Checked) ++checkedAvailable;
        }
    }
    const auto selected = selections();
    const QString validation = selected.isEmpty() ? QString() : BakBackupRestorer::validateSelections(m_batch, selected);
    m_selectAllButton->setEnabled(!m_busy && (available > 0 || !selected.isEmpty()));
    m_selectAllButton->setText((available > 0 && checkedAvailable == available) || (available == 0 && !selected.isEmpty())
        ? QStringLiteral("取消全选") : QStringLiteral("全选可恢复项"));
    QString summary = QStringLiteral("共 %1 项，可恢复 %2 项，已选 %3 项").arg(m_batch.entries.size()).arg(available).arg(selected.size());
    if (!validation.isEmpty()) summary += QStringLiteral("；") + validation;
    m_selectionSummary->setText(summary);
    m_restoreButton->setEnabled(!m_busy && !selected.isEmpty() && validation.isEmpty()
        && checkedAvailable == selected.size() && SqlTargetSelector::hasTarget(m_target));
}

void BakRestoreWidget::renderEntries(bool preserveSelection)
{
    QSet<QString> files;
    for (const auto& entry : m_batch.entries) files.insert(entry.sourcePath);
    QVector<Qt::CheckState> checks;
    QStringList names;
    if (preserveSelection) {
        for (int row = 0; row < m_table->rowCount(); ++row) {
            checks.append(m_table->item(row, Selected) ? m_table->item(row, Selected)->checkState() : Qt::Unchecked);
            names.append(m_table->item(row, TargetDatabase) ? m_table->item(row, TargetDatabase)->text() : QString());
        }
    } else {
        checks = defaultChecks(files.size() == 1);
    }
    const QSignalBlocker blocker(m_table);
    m_table->setRowCount(m_batch.entries.size());
    const QFileInfo source(m_source->text().trimmed());
    const QDir sourceDirectory(source.isDir() ? source.absoluteFilePath() : source.absolutePath());
    int readCount = 0;
    for (int row = 0; row < m_batch.entries.size(); ++row) {
        const auto& entry = m_batch.entries.at(row);
        const bool known = entry.readError.isEmpty() && entry.analysis.sets.size() == 1;
        if (known) ++readCount;
        const T3BackupSet backup = entry.analysis.sets.isEmpty() ? T3BackupSet() : entry.analysis.sets.first();
        auto* check = new QTableWidgetItem;
        check->setFlags(eligible(row) ? Qt::ItemIsEnabled | Qt::ItemIsUserCheckable : Qt::NoItemFlags);
        // Keep the user's selection across target checks, including temporarily incompatible rows.
        check->setCheckState(row < checks.size() ? checks.at(row) : Qt::Unchecked);
        m_table->setItem(row, Selected, check);
        QString fileLabel = QDir::toNativeSeparators(sourceDirectory.relativeFilePath(entry.sourcePath));
        if (!entry.qiyouFileName.isEmpty()) fileLabel = entry.qiyouFileName;
        if (entry.aisinoA6 && known) fileLabel = entry.a6AccountName();
        if (backup.position > 0) fileLabel += QStringLiteral("  [#%1]").arg(backup.position);
        m_table->setItem(row, File, textItem(fileLabel));
        m_table->item(row, File)->setToolTip(QDir::toNativeSeparators(entry.sourcePath));
        m_table->setItem(row, Database, textItem(backup.databaseName.isEmpty() ? QStringLiteral("未读取") : backup.databaseName));
        m_table->setItem(row, SourceVersion, textItem(BakBackupRestorer::sourceVersionText(entry)));
        m_table->setItem(row, InternalVersion, textItem(backup.databaseVersion > 0 ? QString::number(backup.databaseVersion) : QStringLiteral("未知")));
        m_table->setItem(row, CompatibilityLevel, textItem(entry.compatibilityLevel > 0 ? QString::number(entry.compatibilityLevel) : QStringLiteral("未知")));
        m_table->setItem(row, BackupType, textItem(entry.backupTypeDescription.isEmpty() ? QStringLiteral("未知") : entry.backupTypeDescription));
        m_table->setItem(row, BackupDate, textItem(backup.backupDate.isEmpty() ? QStringLiteral("未知") : backup.backupDate));
        auto* target = new QTableWidgetItem(row < names.size() ? names.at(row) : backup.databaseName);
        target->setFlags(known && entry.backupType == 1 ? Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsEditable
            : Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        target->setToolTip(target->text());
        m_table->setItem(row, TargetDatabase, target);
        m_table->setItem(row, Status, textItem(entryError(entry)));
    }
    QString summary = m_mode != Mode::Bak ? QStringLiteral("已读取 %1 个备份集。").arg(readCount)
        : QStringLiteral("已列出 %1 个 BAK 文件、%2 个条目，已读取 %3 个备份集的版本。").arg(files.size()).arg(m_batch.entries.size()).arg(readCount);
    if (m_batch.error.isEmpty()) {
        QVector<T3BackupSet> sets;
        for (const auto& entry : m_batch.entries)
            if (BakBackupRestorer::isRestorable(entry)) sets.append(entry.analysis.sets.first());
        if (!sets.isEmpty()) summary += SqlBackupCompatibility::summary(sets);
        if (!m_batch.targetEndpoint.isEmpty() && !m_batch.targetInfo.version.isEmpty())
            summary += QStringLiteral("\n已选择实例：%1（%2 / %3）。").arg(m_batch.targetEndpoint,
                SqlBackupCompatibility::versionName(SqlBackupCompatibility::engineVersion(m_batch.targetInfo.version)),
                m_batch.targetInfo.version);
    }
    if (!m_batch.error.isEmpty()) summary += QStringLiteral("\n") + m_batch.error;
    m_summary->setText(summary);
    updateSelectionState();
}

void BakRestoreWidget::updateTargetPaths()
{
    if (!m_dataDirectory->isModified() || m_dataDirectory->text().trimmed().isEmpty())
        m_dataDirectory->setText(m_batch.targetInfo.dataDirectory);
    if (!m_logDirectory->isModified() || m_logDirectory->text().trimmed().isEmpty())
        m_logDirectory->setText(m_batch.targetInfo.logDirectory);
}

void BakRestoreWidget::targetChanged()
{
    if (m_busy) return;
    if (m_remoteAgent) m_remoteAgent->setEnabled(SqlTargetSelector::isRemote(m_target));
    m_auth->setText(SqlTargetSelector::isRemote(m_target) ? QStringLiteral("本机配置的 SQL Server 账号") : QStringLiteral("Windows 身份验证"));
    m_testButton->setEnabled(SqlTargetSelector::hasTarget(m_target));
    m_dataDirectory->setText({});
    m_logDirectory->setText({});
    m_batch.targetInfo = {};
    m_batch.targetEndpoint.clear();
    if (!m_batch.entries.isEmpty()) testConnection();
    else updateSelectionState();
}

void BakRestoreWidget::testConnection()
{
    if (m_busy) return;
    const auto options = connectionOptions();
    const auto original = m_batch;
    const QString staging = m_staging->text().trimmed();
    const bool useAgent = m_remoteAgent && m_remoteAgent->isChecked();
    if (!SqlTargetSelector::hasTarget(m_target)) {
        for (auto& entry : m_batch.entries) {
            entry.analysis.success = false;
            entry.analysis.error = QStringLiteral("请选择恢复实例，已读取的备份信息保留。");
        }
        renderEntries(true);
        updateTargetPaths();
        return;
    }
    const auto result = std::make_shared<BakBackupBatch>();
    const auto error = std::make_shared<QString>();
    m_stop = std::make_shared<std::atomic_bool>(false);
    const auto stop = m_stop;
    setBusy(true);
    m_log->appendPlainText(QStringLiteral("正在校验恢复实例，保留清单、勾选与目标库名……"));
    m_worker = QThread::create([this, options, original, staging, result, error, stop, useAgent]() {
        try {
            *result = BakBackupRestorer::validateTarget(original, options, staging,
                [stop]() { return stop->load(); }, [this](const QString& text) { emit operationLog(text); }, useAgent);
        } catch (...) { *error = QStringLiteral("目标校验发生异常，原清单已保留。"); }
    });
    m_worker->setParent(this);
    connect(m_worker, &QThread::finished, this, [this, original, result, error, stop]() {
        m_worker = nullptr;
        m_batch = error->isEmpty() ? *result : original;
        if (!error->isEmpty() || stop->load()) {
            m_batch.targetInfo = {};
            m_batch.error = stop->load() ? QStringLiteral("已取消目标校验，清单已保留。") : *error;
            for (auto& entry : m_batch.entries) { entry.analysis.success = false; entry.analysis.error = m_batch.error; }
        }
        updateTargetPaths();
        if (!original.entries.isEmpty()) {
            renderEntries(true);
        } else if (m_batch.error.isEmpty()) {
            m_log->appendPlainText(QStringLiteral("连接成功：%1 / SQL Server %2").arg(m_batch.targetInfo.name, m_batch.targetInfo.version));
        }
        if (!m_batch.error.isEmpty()) m_log->appendPlainText(m_batch.error);
        SqlTargetSelector::updateVersionLabels(m_target);
        setBusy(false);
        emit operationFinished(m_batch.error.isEmpty() && (m_batch.entries.isEmpty() ||
            std::any_of(m_batch.entries.cbegin(), m_batch.entries.cend(), [](const BakBackupEntry& entry) { return entry.analysis.success; })));
    });
    connect(m_worker, &QThread::finished, m_worker, &QObject::deleteLater);
    m_worker->start();
}

static QString droppedBackup(const QMimeData* mime, bool generic)
{
    const auto urls = mime->urls();
    if (urls.size() != 1 || !urls.first().isLocalFile()) return {};
    const QFileInfo file(urls.first().toLocalFile());
    if (generic && file.isDir()) return file.absoluteFilePath();
    if (generic && file.suffix().compare("bak", Qt::CaseInsensitive) != 0) return {};
    return file.isFile() ? file.absoluteFilePath() : QString();
}

void BakRestoreWidget::dragEnterEvent(QDragEnterEvent* event)
{
    if (!m_busy && event->possibleActions().testFlag(Qt::CopyAction)
        && !droppedBackup(event->mimeData(), m_mode == Mode::Bak).isEmpty()) {
        event->setDropAction(Qt::CopyAction);
        event->accept();
    }
}

void BakRestoreWidget::dropEvent(QDropEvent* event)
{
    const QString file = droppedBackup(event->mimeData(), m_mode == Mode::Bak);
    if (m_busy || file.isEmpty() || !event->possibleActions().testFlag(Qt::CopyAction)) return;
    const QString saved = QFileInfo(file).isDir() ? file : RepairInputFileUtils::copyDroppedFile(file, this);
    if (saved.isEmpty()) return;
    m_source->setText(QDir::toNativeSeparators(saved));
    event->setDropAction(Qt::CopyAction);
    event->accept();
}

void BakRestoreWidget::readBackups()
{
    if (m_busy) return;
    const QFileInfo sourceInfo(m_source->text().trimmed());
    if (!sourceInfo.exists()) { m_log->appendPlainText(QStringLiteral("请选择存在的备份文件或目录。")); return; }
    m_backupDirectory->save(sourceInfo.isDir() ? sourceInfo.absoluteFilePath() : sourceInfo.absolutePath());
    const QString source = sourceInfo.absoluteFilePath();
    const QString staging = m_staging->text().trimmed();
    auto options = connectionOptions();
    QStringList endpoints;
    for (int index = 0; index < m_target->count(); ++index) endpoints.append(m_target->itemData(index).toString());
    const auto candidates = SqlRestoreRouting::candidates(options, endpoints);
    const bool useAgent = m_remoteAgent && m_remoteAgent->isChecked();
    const auto result = std::make_shared<BakBackupBatch>();
    m_stop = std::make_shared<std::atomic_bool>(false);
    const auto stop = m_stop;
    invalidateAnalysis();
    m_log->clear();
    setBusy(true);
    m_worker = QThread::create([this, candidates, source, staging, useAgent, result, stop]() {
        try {
            const auto cancel = [stop]() { return stop->load(); };
            const auto progress = [this](const QString& text) { emit operationLog(text); };
            *result = m_mode == Mode::Qiyou3E ? BakBackupRestorer::readQiyou(candidates, source, staging, cancel, progress)
                : m_mode == Mode::AisinoA6 ? BakBackupRestorer::readAisinoA6(candidates, source, staging, cancel, progress)
                : isSuda() ? BakBackupRestorer::readSuda(candidates, source, staging, cancel, progress, useAgent)
                : BakBackupRestorer::read(candidates, source, staging, cancel, progress, useAgent);
            if (cancel() || result->entries.isEmpty()) return;
            *result = BakBackupRestorer::matchTarget(*result, candidates, staging, cancel, progress, useAgent);
        } catch (...) {
            result->error = QStringLiteral("读取备份发生异常，请检查目录、文件及 SQL Server 连接。");
            for (auto& entry : result->entries) { entry.analysis.success = false; entry.analysis.error = result->error; }
        }
    });
    m_worker->setParent(this);
    connect(m_worker, &QThread::finished, this, [this, result, stop]() {
        m_worker = nullptr;
        m_batch = *result;
        if (!stop->load() && !m_batch.targetEndpoint.isEmpty() && m_target->currentData().toString() != m_batch.targetEndpoint) {
            const int index = m_target->findData(m_batch.targetEndpoint);
            if (index >= 0) {
                m_target->setCurrentIndex(index); // The page is busy, so this does not trigger a second validation.
                m_dataDirectory->setText({});
                m_logDirectory->setText({});
            } else {
                m_batch.error = QStringLiteral("匹配实例已不在列表中，请重新扫描并读取。");
                m_batch.targetInfo = {};
                for (auto& entry : m_batch.entries) { entry.analysis.success = false; entry.analysis.error = m_batch.error; }
            }
        }
        m_auth->setText(SqlTargetSelector::isRemote(m_target) ? QStringLiteral("本机配置的 SQL Server 账号") : QStringLiteral("Windows 身份验证"));
        if (stop->load()) {
            m_batch.targetInfo = {};
            m_batch.error = QStringLiteral("已取消读取；已取得的信息保留，请重新读取后恢复。");
            for (auto& entry : m_batch.entries) entry.analysis.success = false;
        }
        SqlTargetSelector::updateVersionLabels(m_target);
        renderEntries(false);
        updateTargetPaths();
        if (!m_batch.error.isEmpty()) m_log->appendPlainText(m_batch.error);
        setBusy(false);
        m_progress->setValue(!stop->load() && !m_batch.entries.isEmpty() ? 1 : 0);
        emit operationFinished(!stop->load() && m_batch.error.isEmpty() &&
            std::any_of(m_batch.entries.cbegin(), m_batch.entries.cend(),
                [](const BakBackupEntry& entry) { return entry.analysis.success; }));
    });
    connect(m_worker, &QThread::finished, m_worker, &QObject::deleteLater);
    m_worker->start();
}

void BakRestoreWidget::restoreSelected()
{
    if (m_busy) return;
    const auto selected = selections();
    const QString validation = BakBackupRestorer::validateSelections(m_batch, selected);
    if (!validation.isEmpty()) { m_log->appendPlainText(validation); return; }
    const QString data = m_dataDirectory->text().trimmed(), logs = m_logDirectory->text().trimmed();
    const auto options = connectionOptions();
    const auto batch = m_batch;
    const auto result = std::make_shared<T3RestoreResult>();
    m_stop = std::make_shared<std::atomic_bool>(false);
    const auto stop = m_stop;
    setBusy(true, true);
    m_worker = QThread::create([this, options, batch, selected, data, logs, result, stop]() {
        try {
            *result = BakBackupRestorer::restore(options, batch, selected, data, logs,
                [stop]() { return stop->load(); }, [this](const QString& text) { emit operationLog(text); }, isSuda(), m_mode == Mode::Suda5000);
        } catch (...) { result->error = QStringLiteral("恢复发生异常，请检查目标数据库状态；已恢复的数据库予以保留。"); }
    });
    m_worker->setParent(this);
    connect(m_worker, &QThread::finished, this, [this, selected, result]() {
        m_worker = nullptr;
        finishRestore(selected, *result);
    });
    connect(m_worker, &QThread::finished, m_worker, &QObject::deleteLater);
    m_worker->start();
}

void BakRestoreWidget::finishRestore(const QVector<BakRestoreSelection>& selected, const T3RestoreResult& result)
{
    int success = 0;
    QStringList details, editions;
    for (int index = 0; index < result.items.size(); ++index) {
        const auto& item = result.items.at(index);
        if (item.success) ++success;
        if (m_mode == Mode::Suda3000 && item.sudaRegistration.contains("edition")) {
            const auto edition = item.sudaRegistration.value("edition").toString();
            const auto label = edition == "pro" ? QStringLiteral("专业版（Pro） / 3000.NET")
                : edition == "standard" ? QStringLiteral("标准版（Std）")
                : edition == "ambiguous" ? QStringLiteral("两种版本的结构均匹配，无法确定版本")
                : QStringLiteral("未识别出版本");
            editions.append(QStringLiteral("%1  ·  %2").arg(item.database, label));
        }
        const QString message = (m_mode == Mode::Qiyou3E || m_mode == Mode::AisinoA6) && item.success
            ? (item.databaseRestored ? QStringLiteral("%1 已恢复，已在 %2 中登记并核对。")
                                     : QStringLiteral("%1 沿用已有业务库，%2 登记已核对。")).arg(item.database,
                m_mode == Mode::AisinoA6 ? QStringLiteral("acc_sys") : QStringLiteral("CF3E_Admin"))
            : item.sudaRegistration.value("message").toString();
        if (!message.isEmpty()) details.append(message);
        else if (!item.error.isEmpty()) details.append(item.error);
        m_log->appendPlainText(QStringLiteral("%1：%2").arg(item.database,
            !message.isEmpty() ? message : item.success ? QStringLiteral("恢复成功") : item.error));
        if (index < selected.size()) {
            const int row = selected.at(index).entryIndex;
            if (row >= 0 && row < m_batch.entries.size()) {
                m_batch.entries[row].analysis.success = false;
                m_batch.entries[row].analysis.error = !message.isEmpty() ? message : item.success ? QStringLiteral("已恢复，同名数据库不能再次覆盖")
                    : (item.databaseRestored ? QStringLiteral("数据库已恢复并保留，请检查：") : QStringLiteral("恢复失败："))
                        + (item.error.isEmpty() ? QStringLiteral("请检查服务器状态后重新校验目标。") : item.error);
            }
        }
    }
    if (!result.error.isEmpty()) m_log->appendPlainText(result.error);
    const bool ok = result.error.isEmpty() && !result.stopped && success == selected.size();
    m_log->appendPlainText(QStringLiteral("恢复结束：成功 %1 / 选择 %2。%3").arg(success).arg(selected.size())
        .arg(result.stopped ? QStringLiteral("已停止后续恢复。") : QString()));
    renderEntries(true);
    setBusy(false);
    m_progress->setValue(ok ? 1 : 0);
    if (m_mode != Mode::Bak) {
        if (!result.error.isEmpty() && !details.contains(result.error)) details.append(result.error);
        if (result.stopped) details.append(QStringLiteral("已停止后续恢复。"));
        if (details.isEmpty()) details.append(QStringLiteral("未取得恢复结果，请检查恢复日志。"));
        m_summary->setText(details.join('\n'));
    }
    if (!editions.isEmpty()) {
        auto* notice = new QMessageBox(ok ? QMessageBox::Information : QMessageBox::Warning,
            QStringLiteral("速达 3000 版本识别结果"), editions.join('\n'), QMessageBox::Ok, this);
        notice->setTextFormat(Qt::PlainText);
        notice->setInformativeText(ok ? QStringLiteral("已登记并核对账套。")
                                      : QStringLiteral("恢复或登记未全部完成，请查看详细信息。"));
        notice->setDetailedText(m_summary->text());
        notice->setAttribute(Qt::WA_DeleteOnClose);
        notice->open();
    }
    emit operationFinished(ok);
}
