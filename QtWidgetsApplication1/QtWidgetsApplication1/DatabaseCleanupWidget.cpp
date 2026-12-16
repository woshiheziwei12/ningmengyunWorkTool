#include "DatabaseCleanupWidget.h"
#include "Common/SqlTargetSelector.h"
#include <QComboBox>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QThread>
#include <QVBoxLayout>
#include <exception>

namespace {
bool confirmDeletion(QWidget* parent, const QString& title, const QString& message,
    const QStringList& details, const QString& action)
{
    QMessageBox dialog(QMessageBox::Warning, title, message, QMessageBox::NoButton, parent);
    dialog.setTextFormat(Qt::PlainText);
    dialog.setDetailedText(details.join('\n'));
    auto* remove = dialog.addButton(action, QMessageBox::DestructiveRole);
    remove->setProperty("dangerButton", true);
    auto* cancel = dialog.addButton(QStringLiteral("取消"), QMessageBox::RejectRole);
    dialog.setDefaultButton(cancel);
    dialog.setEscapeButton(cancel);
    dialog.exec();
    return dialog.clickedButton() == remove;
}
}

DatabaseCleanupWidget::DatabaseCleanupWidget(QWidget* parent) : QWidget(parent),
    m_discoverLocal(LocalSqlInstances::discover), m_openLocal(DatabaseCleaner::openLocalSession)
{
    setObjectName("databaseCleanupPage");
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(24, 20, 24, 20);
    layout->setSpacing(12);
    auto* title = new QLabel(QString::fromUtf8(u8"选择删除数据库"), this);
    title->setObjectName("labelPageTitle");
    layout->addWidget(title);
    auto* intro = new QLabel(QStringLiteral("可读取单个实例的清单后勾选删除，也可一次清空所有本地实例的非系统数据库。批量清空不受下拉框选择影响，不含 211。"), this);
    intro->setWordWrap(true);
    layout->addWidget(intro);
    m_target = new QComboBox(this);
    m_target->setObjectName("cleanupTarget");
    SqlTargetSelector::populate(m_target);
    layout->addWidget(SqlTargetSelector::control(m_target));
    auto* note = new QLabel(QString::fromUtf8(u8"保留 master、tempdb、model、msdb、Resource 及复制分发数据库。删除会断开目标库连接并回滚未提交事务，数据只能通过已有备份恢复。"), this);
    note->setWordWrap(true);
    layout->addWidget(note);
    m_refresh = new QPushButton(QString::fromUtf8(u8"读取 / 刷新数据库清单"), this);
    m_refresh->setObjectName("cleanupRefresh");
    m_refresh->setProperty("grayButton", true);
    m_clearLocal = new QPushButton(QStringLiteral("一键清空所有本地实例的非系统数据库"), this);
    m_clearLocal->setObjectName("cleanupClearAllLocal");
    m_clearLocal->setProperty("dangerButton", true);
    auto* readRow = new QHBoxLayout;
    readRow->addWidget(m_refresh, 1);
    readRow->addWidget(m_clearLocal);
    layout->addLayout(readRow);
    m_status = new QLabel(this);
    m_status->setObjectName("cleanupStatus");
    m_status->setTextFormat(Qt::PlainText);
    m_status->setWordWrap(true);
    layout->addWidget(m_status);
    auto* selectionRow = new QHBoxLayout;
    m_selectAll = new QPushButton(QString::fromUtf8(u8"全选"), this);
    m_selectAll->setObjectName("cleanupSelectAll");
    m_selectAll->setProperty("grayButton", true);
    m_selection = new QLabel(this);
    m_selection->setObjectName("cleanupSelectionCount");
    selectionRow->addWidget(m_selectAll);
    selectionRow->addWidget(m_selection);
    selectionRow->addStretch();
    layout->addLayout(selectionRow);
    m_table = new QTableWidget(0, 4, this);
    m_table->setObjectName("cleanupDatabases");
    m_table->setHorizontalHeaderLabels({QString::fromUtf8(u8"选择 / 数据库"), QString::fromUtf8(u8"状态"),
        QString::fromUtf8(u8"类型"), QString::fromUtf8(u8"处理结果")});
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    m_table->verticalHeader()->hide();
    m_table->setMinimumHeight(240);
    layout->addWidget(m_table, 1);
    auto* actions = new QHBoxLayout;
    auto* back = new QPushButton(QString::fromUtf8(u8"返回"), this);
    back->setObjectName("btnBackToMain");
    back->setProperty("grayButton", true);
    actions->addWidget(back);
    actions->addStretch();
    m_stop = new QPushButton(QString::fromUtf8(u8"停止后续删除"), this);
    m_stop->setObjectName("cleanupStop");
    m_stop->setProperty("grayButton", true);
    m_delete = new QPushButton(QString::fromUtf8(u8"删除所选数据库"), this);
    m_delete->setObjectName("cleanupDelete");
    m_delete->setProperty("dangerButton", true);
    actions->addWidget(m_stop);
    actions->addWidget(m_delete);
    layout->addLayout(actions);
    connect(back, &QPushButton::clicked, this, &DatabaseCleanupWidget::backToMain);
    connect(m_target, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this]() { invalidate(); });
    connect(m_refresh, &QPushButton::clicked, this, &DatabaseCleanupWidget::refresh);
    connect(m_clearLocal, &QPushButton::clicked, this, &DatabaseCleanupWidget::scanAllLocal);
    connect(m_delete, &QPushButton::clicked, this, &DatabaseCleanupWidget::removeSelected);
    connect(m_table, &QTableWidget::itemChanged, this, [this](QTableWidgetItem* item) {
        if (item->column() == 0) updateSelection();
    });
    connect(m_selectAll, &QPushButton::clicked, this, [this]() {
        if (m_busy || !m_loaded) return;
        const bool allChecked = selectedCatalog().databases.size() == m_catalog.databases.size();
        {
            const QSignalBlocker blocker(m_table);
            for (int row = 0; row < m_table->rowCount(); ++row)
                m_table->item(row, 0)->setCheckState(allChecked ? Qt::Unchecked : Qt::Checked);
        }
        updateSelection();
    });
    connect(m_stop, &QPushButton::clicked, this, [this]() {
        if (m_cancel) m_cancel->store(true);
        m_stop->setEnabled(false);
        m_status->setText(QStringLiteral("已请求停止，当前操作结束后不再继续。"));
    });
    connect(this, &DatabaseCleanupWidget::itemFinished, this, [this](const QString& endpoint, const QString& name, bool success, const QString& error) {
        for (int row = 0; row < m_table->rowCount(); ++row) {
            const auto* item = m_table->item(row, 0);
            if (item->text() != name || item->data(Qt::UserRole).toString() != endpoint) continue;
            const QString text = success ? QString::fromUtf8(u8"已删除") : QString::fromUtf8(u8"失败：%1").arg(error);
            m_table->setItem(row, 3, new QTableWidgetItem(text));
            m_table->item(row, 3)->setToolTip(text);
            break;
        }
    });
    invalidate();
}
DatabaseCleanupWidget::~DatabaseCleanupWidget()
{
    if (m_worker) {
        if (m_cancel) m_cancel->store(true);
        m_worker->wait();
    }
}
void DatabaseCleanupWidget::setBusy(bool busy)
{
    setProperty("sessionBusysetBusy", busy);
    m_busy = busy;
    m_target->setEnabled(!busy);
    m_clearLocal->setEnabled(!busy);
    m_refresh->setEnabled(!busy && SqlTargetSelector::hasTarget(m_target));
    {
        const QSignalBlocker blocker(m_table);
        for (int row = 0; row < m_table->rowCount(); ++row) {
            auto* item = m_table->item(row, 0);
            if (item) item->setFlags((!busy && m_loaded)
                ? item->flags() | Qt::ItemIsUserCheckable : item->flags() & ~Qt::ItemIsUserCheckable);
        }
    }
    updateSelection();
    m_stop->setEnabled(busy && static_cast<bool>(m_cancel));
}
DatabaseCleaner::Catalog DatabaseCleanupWidget::selectedCatalog() const
{
    auto selected = m_catalog;
    selected.databases.clear();
    for (int row = 0; row < m_table->rowCount() && row < m_catalog.databases.size(); ++row) {
        const auto* item = m_table->item(row, 0);
        if (item && item->checkState() == Qt::Checked) selected.databases.append(m_catalog.databases.at(row));
    }
    return selected;
}
void DatabaseCleanupWidget::updateSelection()
{
    const int count = selectedCatalog().databases.size();
    const int total = m_catalog.databases.size();
    m_selection->setText(QString::fromUtf8(u8"已选择 %1 / %2 个数据库").arg(count).arg(total));
    m_selectAll->setText(count > 0 && count == total ? QString::fromUtf8(u8"取消全选") : QString::fromUtf8(u8"全选"));
    m_selectAll->setEnabled(!m_busy && m_loaded && total > 0);
    m_delete->setEnabled(!m_busy && m_loaded && count > 0);
    if (!m_busy && m_loaded) {
        for (int row = 0; row < m_table->rowCount(); ++row) {
            auto* item = m_table->item(row, 0);
            auto* result = m_table->item(row, 3);
            if (item && result) result->setText(item->checkState() == Qt::Checked
                ? QString::fromUtf8(u8"已选择") : QString::fromUtf8(u8"未选择"));
        }
    }
}
void DatabaseCleanupWidget::displayCatalog(const DatabaseCleaner::Catalog& catalog)
{
    const QSignalBlocker blocker(m_table);
    m_catalog = catalog;
    m_loaded = catalog.error.isEmpty();
    m_table->setRowCount(0);
    m_table->setRowCount(catalog.databases.size());
    for (int row = 0; row < catalog.databases.size(); ++row) {
        const auto& database = catalog.databases.at(row);
        const QStringList values = {database.name, database.state, database.sourceId
            ? QString::fromUtf8(u8"数据库快照") : QString::fromUtf8(u8"用户数据库"), QString::fromUtf8(u8"未选择")};
        for (int col = 0; col < values.size(); ++col) {
            auto* item = new QTableWidgetItem(values.at(col));
            item->setToolTip(values.at(col));
            if (col == 0) item->setCheckState(Qt::Unchecked);
            m_table->setItem(row, col, item);
        }
    }
    m_status->setText(!m_loaded ? QString::fromUtf8(u8"读取失败：%1").arg(catalog.error)
        : QString::fromUtf8(u8"实例：%1；共 %2 个非系统数据库%3").arg(catalog.server).arg(catalog.databases.size())
            .arg(catalog.databases.isEmpty() ? QString::fromUtf8(u8"，无需删除。") : QString::fromUtf8(u8"，请勾选要删除的数据库。")));
    setBusy(false);
}
void DatabaseCleanupWidget::invalidate()
{
    m_loaded = false;
    m_catalog = {};
    m_table->setRowCount(0);
    m_table->horizontalHeaderItem(0)->setText(QStringLiteral("选择 / 数据库"));
    m_table->horizontalHeaderItem(1)->setText(QStringLiteral("状态"));
    m_selectAll->show();
    m_selection->show();
    m_stop->setText(QStringLiteral("停止后续删除"));
    m_status->setText(QString::fromUtf8(u8"请读取所选实例的数据库清单。"));
    setBusy(false);
}
void DatabaseCleanupWidget::refresh()
{
    if (m_worker || !SqlTargetSelector::hasTarget(m_target)) return;
    invalidate();
    const auto target = SqlTargetSelector::isRemote(m_target) ? DatabaseCleaner::Target::Server211 : DatabaseCleaner::Target::Local;
    const QString localInstance = target == DatabaseCleaner::Target::Local ? m_target->currentData().toString() : QStringLiteral(".");
    auto result = std::make_shared<DatabaseCleaner::Catalog>();
    m_cancel.reset();
    setBusy(true);
    m_status->setText(QString::fromUtf8(u8"正在连接并读取数据库清单……"));
    m_worker = QThread::create([target, localInstance, result]() {
        try { *result = DatabaseCleaner::inspect(target, localInstance); }
        catch (const std::exception&) { result->error = QString::fromUtf8(u8"读取数据库清单时发生异常。"); }
    });
    connect(m_worker, &QThread::finished, this, [this, result]() {
        m_worker->deleteLater();
        m_worker = nullptr;
        displayCatalog(*result);
    });
    m_worker->start();
}
void DatabaseCleanupWidget::removeSelected()
{
    if (m_worker || !m_loaded || m_catalog.databases.isEmpty()) return;
    const auto confirmed = selectedCatalog();
    if (confirmed.databases.isEmpty()) return;
    QStringList names;
    for (const auto& database : confirmed.databases) names.append(database.name);
    const QString message = QStringLiteral("目标：%1\n实际实例：%2\n\n将删除勾选的 %3 个数据库，断开连接并回滚未提交事务。此操作不可撤销。")
        .arg(DatabaseCleaner::targetLabel(confirmed.target, confirmed.localInstance), confirmed.server).arg(confirmed.databases.size());
    if (!confirmDeletion(this, QStringLiteral("确认删除数据库"), message, names, QStringLiteral("确认删除所选"))) return;
    for (int row = 0; row < m_table->rowCount(); ++row)
        m_table->item(row, 3)->setText(m_table->item(row, 0)->checkState() == Qt::Checked
            ? QString::fromUtf8(u8"待删除") : QString::fromUtf8(u8"未选择，保留"));
    executeRemoval({confirmed}, false);
}

void DatabaseCleanupWidget::scanAllLocal()
{
    if (m_busy || m_worker) return;
    invalidate();
    m_cancel = std::make_shared<std::atomic_bool>(false);
    const auto stop = m_cancel;
    auto catalogs = std::make_shared<QVector<DatabaseCleaner::Catalog>>();
    setBusy(true);
    m_stop->setText(QStringLiteral("停止扫描"));
    m_status->setText(QStringLiteral("正在扫描所有本地 SQL Server 实例并读取清单……"));
    m_worker = QThread::create([discover = m_discoverLocal, open = m_openLocal, catalogs, stop]() {
        QStringList seen;
        for (const auto& endpoint : discover()) {
            if (stop->load()) break;
            if (!LocalSqlInstances::isLocalEndpoint(endpoint) || seen.contains(endpoint, Qt::CaseInsensitive)) continue;
            seen.append(endpoint);
            DatabaseCleaner::Catalog catalog;
            try {
                catalog = open(endpoint)->read();
                if (catalog.target != DatabaseCleaner::Target::Local || catalog.localInstance != endpoint || catalog.server.isEmpty()) {
                    if (catalog.error.isEmpty()) catalog.error = QStringLiteral("无法核实本地实例身份。");
                }
            } catch (const std::exception&) { catalog.error = QStringLiteral("读取清单时发生异常。"); }
            catalog.localInstance = endpoint;
            catalogs->append(catalog);
        }
    });
    connect(m_worker, &QThread::finished, this, [this, catalogs, stop]() {
        m_worker->deleteLater();
        m_worker = nullptr;
        m_cancel.reset();
        m_stop->setText(QStringLiteral("停止后续删除"));
        m_stop->setEnabled(false);
        if (stop->load()) {
            m_status->setText(QStringLiteral("已停止扫描，未删除任何数据库。"));
            setBusy(false);
            return;
        }
        confirmAllLocal(*catalogs);
    });
    m_worker->start();
}

void DatabaseCleanupWidget::confirmAllLocal(const QVector<DatabaseCleaner::Catalog>& catalogs)
{
    m_selectAll->hide();
    m_selection->hide();
    m_table->horizontalHeaderItem(0)->setText(QStringLiteral("数据库"));
    m_table->horizontalHeaderItem(1)->setText(QStringLiteral("本地实例"));
    QVector<DatabaseCleaner::Catalog> confirmed;
    QStringList summary, details;
    int total = 0;
    int skipped = 0;
    const auto addRow = [this](const QString& endpoint, const QString& name, const QString& type, const QString& status) {
        const int row = m_table->rowCount();
        m_table->insertRow(row);
        const QStringList values = {name, endpoint, type, status};
        for (int column = 0; column < values.size(); ++column) {
            auto* item = new QTableWidgetItem(values.at(column));
            item->setToolTip(item->text());
            if (column == 0) item->setData(Qt::UserRole, endpoint);
            m_table->setItem(row, column, item);
        }
    };
    for (const auto& catalog : catalogs) {
        const auto& endpoint = catalog.localInstance;
        if (!catalog.error.isEmpty()) {
            ++skipped;
            summary << endpoint + QStringLiteral("：跳过（读取失败）");
            details << endpoint + QStringLiteral("：") + catalog.error;
            addRow(endpoint, "—", "—", QStringLiteral("跳过：") + catalog.error);
            continue;
        }
        const int count = catalog.databases.size();
        summary << QStringLiteral("%1（%2）：%3 个").arg(endpoint, catalog.server).arg(count);
        details << summary.last();
        if (!count) {
            addRow(endpoint, "—", "—", QStringLiteral("无需清理"));
            continue;
        }
        confirmed.append(catalog);
        total += count;
        for (const auto& database : catalog.databases) {
            details << QStringLiteral("    ") + database.name;
            addRow(endpoint, database.name, database.sourceId ? QStringLiteral("数据库快照") : QStringLiteral("用户数据库"),
                QStringLiteral("待确认"));
        }
    }
    if (!total) {
        m_status->setText(catalogs.isEmpty() ? QStringLiteral("未发现本地 SQL Server 实例。")
            : QStringLiteral("未找到可删除的数据库，跳过 %1 个实例。").arg(skipped));
        setBusy(false);
        return;
    }
    const QString scope = QStringLiteral("将删除 %1 个本地实例中的 %2 个非系统数据库，跳过 %3 个实例。")
        .arg(confirmed.size()).arg(total).arg(skipped);
    m_status->setText(scope);
    const bool accepted = confirmDeletion(this, QStringLiteral("确认清空本地非系统数据库"),
        scope + QStringLiteral("\n不含 211。将断开连接并回滚未提交事务，删除不可撤销。\n\n") + summary.join('\n'),
        details, QStringLiteral("确认清空本地数据库"));
    for (int row = 0; row < m_table->rowCount(); ++row) {
        auto* item = m_table->item(row, 3);
        if (item->text() == QStringLiteral("待确认")) {
            item->setText(accepted ? QStringLiteral("待删除") : QStringLiteral("已取消"));
            item->setToolTip(item->text());
        }
    }
    if (!accepted) {
        m_status->setText(QStringLiteral("已取消，未删除任何数据库。"));
        setBusy(false);
        return;
    }
    executeRemoval(confirmed, true, skipped);
}

void DatabaseCleanupWidget::executeRemoval(const QVector<DatabaseCleaner::Catalog>& confirmed, bool allLocal, int skipped)
{
    m_loaded = false;
    m_cancel = std::make_shared<std::atomic_bool>(false);
    const auto stop = m_cancel;
    auto results = std::make_shared<QVector<DatabaseCleaner::Result>>();
    setBusy(true);
    m_status->setText(QStringLiteral("正在核对清单并删除数据库……"));
    m_worker = QThread::create([this, confirmed, results, stop, allLocal, open = m_openLocal]() {
        const auto cancel = [stop]() { return stop->load(); };
        for (const auto& catalog : confirmed) {
            if (cancel()) break;
            const QString endpoint = allLocal ? catalog.localInstance : QString();
            const auto progress = [this, endpoint](const DatabaseCleaner::ItemResult& item) {
                emit itemFinished(endpoint, item.name, item.success, item.error);
            };
            DatabaseCleaner::Result result;
            try {
                if (!allLocal) result = DatabaseCleaner::removeSelected(catalog, cancel, progress);
                else if (catalog.target == DatabaseCleaner::Target::Local && LocalSqlInstances::isLocalEndpoint(endpoint)) {
                    auto session = open(endpoint);
                    result = DatabaseCleaner::removeSelected(*session, catalog, cancel, progress);
                } else result.error = QStringLiteral("拒绝清理非本地实例。");
            } catch (const std::exception&) { result.error = QStringLiteral("清理发生异常，请刷新清单核实当前状态。"); }
            results->append(result);
        }
    });
    connect(m_worker, &QThread::finished, this, [this, confirmed, results, stop, allLocal, skipped]() {
        m_worker->deleteLater();
        m_worker = nullptr;
        m_cancel.reset();
        int success = 0, failed = 0, pending = 0;
        QStringList reports;
        for (int i = 0; i < results->size(); ++i) {
            const auto& result = results->at(i);
            for (const auto& item : result.items) item.success ? ++success : ++failed;
            const QString prefix = allLocal ? confirmed.at(i).localInstance + QStringLiteral("：") : QString();
            reports << prefix + (result.error.isEmpty()
                ? QStringLiteral("剩余 %1 个非系统数据库。").arg(result.remaining.size()) : result.error);
        }
        for (int row = 0; row < m_table->rowCount(); ++row) {
            auto* item = m_table->item(row, 3);
            if (item->text() == QStringLiteral("待删除")) {
                ++pending;
                item->setText(QStringLiteral("未执行"));
                item->setToolTip(item->text());
            }
        }
        QString status = QStringLiteral("%1：成功 %2 个，失败 %3 个，未执行 %4 个。")
            .arg(stop->load() ? QStringLiteral("已停止") : QStringLiteral("处理结束")).arg(success).arg(failed).arg(pending);
        if (skipped) status += QStringLiteral("另有 %1 个实例读取失败，已跳过。").arg(skipped);
        if (!reports.isEmpty()) status += '\n' + reports.join('\n');
        if (!allLocal) status += QStringLiteral("再次操作前请刷新清单。");
        m_status->setText(status);
        setBusy(false);
    });
    m_worker->start();
}
