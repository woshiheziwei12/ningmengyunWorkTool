#pragma once
#include "SqlRestoreRouting.h"
#include "SqlTargetSelector.h"
#include <QCheckBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QThread>
#include <atomic>

// Shared target controls for formats which rebuild tables from logical data.
// Changing the target never reparses the package or resets year selections.
class LogicalRestoreTarget : public QGroupBox
{
public:
    LogicalRestoreTarget(QWidget* parent, const QString& prefix, bool localOnly)
        : QGroupBox(QStringLiteral("2. 确认恢复实例（读取后自动匹配，可改选）"), parent)
    {
        auto* form = new QFormLayout(this);
        form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        form->setRowWrapPolicy(QFormLayout::WrapLongRows);
        m_target->setObjectName(prefix + "TargetServer");
        m_target->setProperty("localOnly", localOnly);
        SqlTargetSelector::populate(m_target);
        m_driver->setObjectName(prefix + "Driver");
        m_driver->addItems(T3BackupRestorer::availableDrivers());
        m_trust->setChecked(true);
        m_test->setObjectName(prefix + "TestConnection");
        m_test->setProperty("grayButton", true);
        m_message->setWordWrap(true);
        m_message->setTextFormat(Qt::PlainText);
        auto* selector = SqlTargetSelector::control(m_target);
        selector->setMinimumHeight(selector->sizeHint().height());
        form->addRow(QStringLiteral("恢复到"), selector);
        form->addRow(QStringLiteral("验证方式"), m_auth);
        form->addRow(QStringLiteral("ODBC 驱动"), m_driver);
        form->addRow(m_trust);
        form->addRow(m_test);
        form->addRow(m_message);
        connect(m_target, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this]() { changed(); });
        connect(m_driver, &QComboBox::currentTextChanged, this, [this]() { changed(); });
        connect(m_trust, &QCheckBox::toggled, this, [this]() { changed(); });
        connect(m_test, &QPushButton::clicked, this, [this]() { check(false); });
        changed();
    }
    ~LogicalRestoreTarget() override { cancel(); if (m_thread) m_thread->wait(); }
    std::function<void()> started;
    std::function<void(bool)> finished;
    bool ready() const { return m_ready && SqlTargetSelector::hasTarget(m_target); }
    void reset()
    {
        m_read = m_ready = false;
        m_message->setText(QStringLiteral("数据重建需要 SQL Server 2008 或更高版本。"));
    }
    void match() { m_read = true; check(true); }
    void cancel() { if (m_stop) m_stop->store(true); }
    T3SqlConnection connection() const
    {
        T3SqlConnection options;
        options.server = m_target->currentData().toString();
        options.windowsAuthentication = !SqlTargetSelector::isRemote(m_target);
        if (!options.windowsAuthentication) SqlServerCredentials::apply211(options);
        options.driver = m_driver->currentText();
        options.trustServerCertificate = m_trust->isChecked();
        return options;
    }
private:
    void changed()
    {
        m_auth->setText(SqlTargetSelector::isRemote(m_target) ? QStringLiteral("本机配置的 SQL Server 账号")
                                                              : QStringLiteral("Windows 身份验证"));
        m_test->setEnabled(SqlTargetSelector::hasTarget(m_target));
        if (m_thread) return;
        m_ready = false;
        if (!m_read) { reset(); return; }
        if (SqlTargetSelector::hasTarget(m_target)) check(false);
        else {
            m_message->setText(QStringLiteral("请选择恢复实例，已读取的备份信息保留。"));
            finished(false);
        }
    }
    void check(bool automatic)
    {
        if (m_thread) return;
        m_ready = false;
        QStringList endpoints;
        for (int i = 0; i < m_target->count(); ++i) endpoints.append(m_target->itemData(i).toString());
        const auto options = connection();
        const auto candidates = automatic ? SqlRestoreRouting::candidates(options, endpoints)
                                          : QVector<T3SqlConnection>{options};
        m_message->setText(automatic ? QStringLiteral("正在匹配恢复实例…") : QStringLiteral("正在测试连接…"));
        started();
        m_stop = std::make_shared<std::atomic_bool>(false);
        const auto stop = m_stop;
        const auto result = std::make_shared<SqlRestoreRouting::LogicalMatch>();
        m_thread = QThread::create([candidates, stop, result]() {
            try { *result = SqlRestoreRouting::matchLogical(candidates, [stop]() { return stop->load(); }); }
            catch (...) { result->error = QStringLiteral("测试实例连接时发生异常。"); }
        });
        m_thread->setParent(this);
        connect(m_thread, &QThread::finished, this, [this, result, stop]() {
            SqlTargetSelector::updateVersionLabels(m_target);
            const int index = m_target->findData(result->endpoint);
            if (stop->load()) result->error = QStringLiteral("已取消实例匹配。");
            if (result->error.isEmpty() && index < 0) result->error = QStringLiteral("匹配实例已不在列表中，请重新扫描。");
            if (result->error.isEmpty()) m_target->setCurrentIndex(index);
            m_ready = result->error.isEmpty();
            m_message->setText(m_ready ? QStringLiteral("已选择兼容实例：%1（%2 / %3）。").arg(result->endpoint,
                SqlBackupCompatibility::versionName(SqlBackupCompatibility::engineVersion(result->version)), result->version)
                : result->error);
            m_thread = nullptr;
            finished(m_ready);
        });
        connect(m_thread, &QThread::finished, m_thread, &QObject::deleteLater);
        m_thread->start();
    }
    QComboBox* m_target = new QComboBox(this);
    QComboBox* m_driver = new QComboBox(this);
    QLabel* m_auth = new QLabel(this);
    QLabel* m_message = new QLabel(this);
    QCheckBox* m_trust = new QCheckBox(QStringLiteral("信任服务器证书（适用于本机或自签名证书）"), this);
    QPushButton* m_test = new QPushButton(QStringLiteral("测试连接"), this);
    QThread* m_thread = nullptr;
    std::shared_ptr<std::atomic_bool> m_stop;
    bool m_read = false;
    bool m_ready = false;
};
