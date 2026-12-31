#include "BackupRestoreWidget.h"
#include "T3RestoreWidget.h"
#include "BakRestoreWidget.h"
#include "U8RestoreWidget.h"
#include "TPlusRestoreWidget.h"
#include "KisProRestoreWidget.h"
#include "InspurRestoreWidget.h"
#include "XinZhongDaRestoreWidget.h"
#include "JinsuiRestoreWidget.h"
#include "LixinRestoreWidget.h"
#include "RunHengRestoreWidget.h"
#include "SudaBackupWidget.h"
#include <QComboBox>
#include <QEvent>
#include <QLabel>
#include <QSignalBlocker>
#include <QStyledItemDelegate>
#include <QTabWidget>
#include <QTabBar>
#include <QVBoxLayout>
#include <type_traits>

BackupRestoreWidget::BackupRestoreWidget(QWidget* parent) : QWidget(parent)
{
    setObjectName(QStringLiteral("backupRestorePage"));
    m_layout = new QVBoxLayout(this);
    m_layout->setContentsMargins(24, 20, 24, 20);
    m_layout->setSpacing(12);
    auto* title = new QLabel(QStringLiteral("恢复备份包"), this);
    title->setObjectName(QStringLiteral("labelPageTitle"));
    m_layout->addWidget(title);
    auto* row = new QHBoxLayout;
    row->addWidget(new QLabel(QStringLiteral("备份类型"), this));
    m_software = new QComboBox(this);
    m_software->setObjectName(QStringLiteral("restoreSoftware"));
    m_software->setItemDelegate(new QStyledItemDelegate(m_software));
    m_software->addItem(QStringLiteral("用友 T3/T6"), 20);
    m_software->addItem(QStringLiteral("用友 U8"), 22);
    m_software->addItem(QStringLiteral("畅捷通 T+"), 25);
    m_software->addItem(QStringLiteral("金蝶 KIS 专业版"), 26);
    m_software->addItem(QStringLiteral("浪潮"), 27);
    m_software->addItem(QStringLiteral("新中大"), 28);
    m_software->addItem(QStringLiteral("航天信息 A6（DAT / BAK）"), 35);
    m_software->addItem(QStringLiteral("航天金穗财税通"), 32);
    m_software->addItem(QStringLiteral("利信（LBK 转 MDB）"), 33);
    m_software->addItem(QStringLiteral("润衡主管会计 / 轻松会计（ACD）"), 36);
    m_software->addItem(QStringLiteral("企友 3E（ZIP / BAK 恢复与控制库重建）"), 34);
    m_software->addItem(QStringLiteral("速达 3000（自动识别版本）"), 19);
    m_software->addItem(QStringLiteral("速达 5000"), 31);
    m_software->addItem(QStringLiteral("BAK 文件恢复"), 29);
    row->addWidget(m_software, 1);
    m_layout->addLayout(row);
    auto* hint = new QLabel(QStringLiteral("选择对应备份类型或“BAK 文件恢复”，再按下方步骤处理。切换类型会清空当前表单；任务执行期间不可切换。"), this);
    hint->setWordWrap(true);
    m_layout->addWidget(hint);
    connect(m_software, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this]() { changeSoftware(); });
    changeSoftware();
}

bool BackupRestoreWidget::isBusy() const
{
    if (!m_page) return false;
    QList<QWidget*> pages{m_page};
    if (auto* tabs = qobject_cast<QTabWidget*>(m_page))
        for (int i = 0; i < tabs->count(); ++i) pages.append(tabs->widget(i));
    for (auto* page : pages)
        for (const auto& name : page->dynamicPropertyNames())
            if (name.startsWith("sessionBusy") && page->property(name.constData()).toBool()) return true;
    return false;
}

bool BackupRestoreWidget::eventFilter(QObject* watched, QEvent* event)
{
    if (event->type() == QEvent::DynamicPropertyChange) {
        const bool busy = isBusy();
        m_software->setEnabled(!busy);
        if (auto* tabs = qobject_cast<QTabWidget*>(m_page)) tabs->tabBar()->setEnabled(!busy);
    }
    return QWidget::eventFilter(watched, event);
}

void BackupRestoreWidget::selectSoftware(int legacyFunctionId)
{
    if (isBusy()) return;
    const int index = m_software->findData(legacyFunctionId == 30 ? 19 : legacyFunctionId);
    if (index >= 0) m_software->setCurrentIndex(index);
}

void BackupRestoreWidget::changeSoftware()
{
    if (isBusy()) {
        const QSignalBlocker blocker(m_software);
        m_software->setCurrentIndex(m_currentSoftware);
        return;
    }
    if (m_page) {
        m_page->removeEventFilter(this);
        m_layout->removeWidget(m_page);
        delete m_page;
        m_page = nullptr;
    }
    // Preserve each software's parser and control-database rules.
    auto attach = [this](auto* page) {
        m_page = page;
        using Page = std::remove_pointer_t<decltype(page)>;
        connect(page, &Page::backToMain, this, &BackupRestoreWidget::backToMain);
    };
    switch (m_software->currentData().toInt()) {
    case 22: attach(new U8RestoreWidget(this)); break;
    case 25: attach(new TPlusRestoreWidget(this)); break;
    case 26: attach(new KisProRestoreWidget(this)); break;
    case 27: attach(new InspurRestoreWidget(this)); break;
    case 28: attach(new XinZhongDaRestoreWidget(this)); break;
    case 32: attach(new JinsuiRestoreWidget(this)); break;
    case 33: attach(new LixinRestoreWidget(this)); break;
    case 36: attach(new RunHengRestoreWidget(this)); break;
    case 34: attach(new BakRestoreWidget(this, BakRestoreWidget::Mode::Qiyou3E)); break;
    case 35: attach(new BakRestoreWidget(this, BakRestoreWidget::Mode::AisinoA6)); break;
    case 19:
    case 31: {
        const bool suda5000 = m_software->currentData().toInt() == 31;
        auto* tabs = new QTabWidget(this);
        tabs->setObjectName(suda5000 ? QStringLiteral("suda5000Tabs") : QStringLiteral("suda3000Tabs"));
        auto* restore = new BakRestoreWidget(tabs, suda5000 ? BakRestoreWidget::Mode::Suda5000 : BakRestoreWidget::Mode::Suda3000);
        auto* unpack = new SudaBackupWidget(tabs);
        tabs->addTab(restore, suda5000 ? QStringLiteral("恢复并登记账套") : QStringLiteral("恢复并识别版本"));
        tabs->addTab(unpack, QStringLiteral("仅解包为 BAK"));
        connect(restore, &BakRestoreWidget::backToMain, this, &BackupRestoreWidget::backToMain);
        connect(unpack, &SudaBackupWidget::backToMain, this, &BackupRestoreWidget::backToMain);
        m_page = tabs;
        restore->installEventFilter(this);
        unpack->installEventFilter(this);
        break;
    }
    case 29: attach(new BakRestoreWidget(this)); break;
    default: attach(new T3RestoreWidget(this)); break;
    }
    m_currentSoftware = m_software->currentIndex();
    if (auto* layout = m_page->layout()) layout->setContentsMargins(0, 0, 0, 0);
    if (auto* title = m_page->findChild<QLabel*>(QStringLiteral("labelPageTitle"))) title->hide();
    m_page->installEventFilter(this);
    m_layout->addWidget(m_page);
}
