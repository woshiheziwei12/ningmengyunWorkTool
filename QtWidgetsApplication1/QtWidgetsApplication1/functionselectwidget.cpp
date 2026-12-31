#include "functionselectwidget.h"
#include "DailyReading.h"
#include "WorkspaceArt.h"
#include <QApplication>
#include <QTimer>
#include <QShortcut>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QLabel>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QStackedWidget>
#include <QLineEdit>
#include <QFrame>
#include <QResizeEvent>

QString FunctionSelectWidget::categoryTitle(int category)
{
    static const QStringList titles = {QStringLiteral("工作台"), QStringLiteral("云端账套"),
        QStringLiteral("科目整理"), QStringLiteral("凭证修复"), QStringLiteral("文件处理"),
        QStringLiteral("查询与会话")};
    return titles.value(category);
}

QString FunctionSelectWidget::categoryDescription(int category)
{
    static const QStringList descriptions = {QString(),
        QStringLiteral("备份下载与恢复、专业版上传、导账与清理"),
        QStringLiteral("整理科目编码、名称和层级关系"),
        QStringLiteral("修复日期、编号和辅助核算异常"),
        QStringLiteral("恢复备份包、转换格式与修复账套"),
        QStringLiteral("查询 JSON、企微文档、问题资料、会话与网络抓包")};
    return descriptions.value(category);
}

int FunctionSelectWidget::categoryForFunction(int id)
{
    switch (id) {
    case 1: case 2: case 10: case 24: case 32: case 33: return 1;
    case 5: case 6: case 9: case 13: case 16: case 17: case 29: return 2;
    case 11: case 12: case 14: case 15: case 23: return 3;
    case 3: case 18: case 19: case 20: case 21: case 22: case 25: case 26: case 27: return 4;
    case 7: case 8: case 28: case 30: case 31: return 5;
    default: return 0;
    }
}

namespace {
using WorkspaceArt::Symbol;

QPushButton *makeCard(QWidget *canvas, const QString &name, const QString &title, const QString &description,
                      Symbol icon, const QString &accent, const QString &badge, bool shortcut = false, int count = 0)
{
    auto *card = new QPushButton(canvas);
    card->setObjectName(name);
    card->setProperty("functionCard", true);
    card->setProperty("accent", accent);
    card->setCursor(Qt::PointingHandCursor);
    card->setFocusPolicy(Qt::StrongFocus);
    card->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Minimum);
    card->setAccessibleName(title);
    card->setToolTip(title + "\n" + description);
    card->hide();
    auto *body = new QVBoxLayout(card);
    const int pad = shortcut ? 14 : 18;
    body->setContentsMargins(pad, pad, pad, pad);
    body->setSpacing(10);
    auto *row = new QHBoxLayout;
    row->setSpacing(11);
    auto *mark = WorkspaceArt::symbolLabel(card, icon, 21);
    mark->setFixedSize(38, 38);
    mark->setProperty("cardIcon", true);
    mark->setProperty("accent", accent);
    row->addWidget(mark);
    auto *label = new QLabel(title, card);
    label->setProperty("cardTitle", true);
    label->setWordWrap(true);
    row->addWidget(label, 1);
    if (count > 0) {
        card->setProperty("categoryCard", true);
        auto *number = new QLabel(QStringLiteral("%1 项").arg(count), card);
        number->setProperty("cardCount", true);
        row->addWidget(number);
    }
    auto *arrow = WorkspaceArt::symbolLabel(card, Symbol::Chevron, 15);
    arrow->setProperty("cardArrow", true);
    row->addWidget(arrow);
    body->addLayout(row);
    if (!shortcut) {
        // Keep the full compatibility list in search and hover text.
        const bool localRestore = name == "btnBackupRestore" || name == "btnBackupRestoreResult";
        auto *detail = new QLabel(localRestore ? QStringLiteral("恢复多种财务软件备份，支持 BAK、T3、U8、金蝶、速达等") : description, card);
        detail->setProperty("cardDescription", true);
        detail->setAlignment(Qt::AlignLeft | Qt::AlignTop);
        detail->setWordWrap(true);
        body->addWidget(detail, 1);
        if (!badge.isEmpty()) {
            auto *tag = new QLabel(badge, card);
            tag->setProperty("cardBadge", true);
            tag->setProperty("accent", accent);
            body->addWidget(tag, 0, Qt::AlignLeft);
        }
    }
    for (auto *child : card->findChildren<QLabel*>())
        child->setAttribute(Qt::WA_TransparentForMouseEvents);
    return card;
}
}

FunctionSelectWidget::FunctionSelectWidget(GlobalData *globalData, QWidget *parent)
    : QWidget(parent)
{
    Q_UNUSED(globalData);
    setObjectName("functionSelectPage");
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    m_pages = new QStackedWidget(this);
    m_pages->setObjectName("categoryPages");
    root->addWidget(m_pages);
    for (int category = 0; category <= 5; ++category) {
        CategoryPage page;
        auto *scroll = new QScrollArea(m_pages);
        page.scroll = scroll;
        scroll->setObjectName(QString("categoryScroll%1").arg(category));
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        auto *canvas = new QWidget(scroll);
        canvas->setObjectName("dashboardCanvas");
        auto *layout = new QVBoxLayout(canvas);
        layout->setContentsMargins(26, 22, 26, 24);
        layout->setSpacing(18);
        auto *hero = new WorkspaceArt::Banner(canvas);
        auto *heroLayout = new QVBoxLayout(hero);
        const int verticalMargin = category ? 16 : 12;
        heroLayout->setContentsMargins(28, verticalMargin, 28, verticalMargin);
        heroLayout->setSpacing(category ? 6 : 8);
        heroLayout->addStretch();
        page.summary = new QLabel(hero);
        page.summary->setObjectName(category ? "categorySummary" : "workspaceSummary");
        if (!category) {
            m_readingTitle = new QLabel(hero);
            m_readingTitle->setObjectName("labelFuncTitle");
            heroLayout->addWidget(m_readingTitle);
            page.summary->setWordWrap(true);
        }
        heroLayout->addWidget(page.summary);
        heroLayout->addSpacing(category ? 9 : 6);
        auto *search = new QLineEdit(hero);
        page.search = search;
        search->setObjectName(QString("toolSearch%1").arg(category));
        search->setProperty("toolSearch", true);
        search->setPlaceholderText(category ? QStringLiteral("搜索当前分类") : QStringLiteral("搜索工具，如备份、科目"));
        search->setClearButtonEnabled(true);
        search->setAccessibleName(search->placeholderText());
        search->setTextMargins(29, 0, 0, 0);
        auto *searchRow = new QHBoxLayout(search);
        searchRow->setContentsMargins(13, 0, 10, 0);
        auto *lens = WorkspaceArt::symbolLabel(search, Symbol::Search, 18);
        lens->setObjectName("searchIcon");
        searchRow->addWidget(lens);
        searchRow->addStretch();
        auto *hint = new QLabel(QStringLiteral("Ctrl + K"), search);
        hint->setObjectName("searchHint");
        hint->setAttribute(Qt::WA_TransparentForMouseEvents);
        searchRow->addWidget(hint, 0, Qt::AlignVCenter);
        heroLayout->addWidget(search);
        heroLayout->addStretch();
        layout->addWidget(hero);
        page.heading = new QLabel(canvas);
        page.heading->setProperty("sectionTitle", true);
        if (!category) {
            page.shortcutsHeading = new QLabel(QStringLiteral("常用工具"), canvas);
            page.shortcutsHeading->setProperty("sectionTitle", true);
        }
        page.grid = new QGridLayout;
        page.grid->setSpacing(14);
        layout->addLayout(page.grid);
        page.empty = new QLabel(QStringLiteral("没有找到匹配的工具\n换个关键词，或按 Esc 清空搜索"), canvas);
        page.empty->setObjectName("emptySearchState");
        page.empty->setAlignment(Qt::AlignCenter);
        layout->addWidget(page.empty);
        layout->addStretch();
        m_categories.append(page);
        scroll->setWidget(canvas);
        m_pages->addWidget(scroll);
        connect(search, &QLineEdit::textChanged, this, [this, category, hint, scroll](const QString &text) {
            hint->setVisible(text.isEmpty());
            scroll->verticalScrollBar()->setValue(0);
            if (category == currentCategory()) reflowCards();
        });
        auto *clear = new QShortcut(QKeySequence(Qt::Key_Escape), search, nullptr, nullptr, Qt::WidgetShortcut);
        connect(clear, &QShortcut::activated, search, &QLineEdit::clear);
    }

    auto *focusSearch = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_K), this);
    connect(focusSearch, &QShortcut::activated, this, [this]() {
        auto &page = m_categories[currentCategory()];
        page.scroll->verticalScrollBar()->setValue(0);
        page.search->setFocus(Qt::ShortcutFocusReason);
        page.search->selectAll();
    });

    auto addTool = [this](int id, const QString &title, const QString &description, Symbol icon,
                          const QString &name, const QString &accent, const QString &badge) {
        const int category = categoryForFunction(id);
        const bool quick = id == 2 || id == 3 || id == 10 || id == 20;
        for (int target : {category, 0}) {
            auto &page = m_categories[target];
            const QString tag = accent == "danger" ? QStringLiteral("高风险") :
                (target || id==31 ? badge : categoryTitle(category));
            auto *card = makeCard(page.grid->parentWidget(), target ? name : name + "Result",
                                  title, description, icon, accent, tag);
            card->setProperty("functionId", id);
            page.cards.append(card);
            connect(card, &QPushButton::clicked, this, [this, id]() { emit functionSelected(id); });
        }
        if (quick) {
            auto *card = makeCard(m_categories[0].grid->parentWidget(), name + "Shortcut",
                                  title, description, icon, accent, {}, true);
            card->setProperty("functionId", id);
            card->setProperty("quickAccess", true);
            m_shortcuts.append(card);
            connect(card, &QPushButton::clicked, this, [this, id]() { emit functionSelected(id); });
        }
    };
    addTool(29, QStringLiteral("往来单位转客户/供应商"),
        QStringLiteral("拆分往来单位，同名合并，按预付/应付科目分配供应商，其余分配客户"),
        Symbol::Contacts, "btnCounterpartyConversion", "violet", QStringLiteral("本地工具"));
    addTool(1, QStringLiteral("删除账套"),
        QStringLiteral("批量选择并移除不再使用的云端账套"),
        Symbol::Trash, "btnDeleteAccount", "danger", QStringLiteral("高风险"));
    addTool(2, QStringLiteral("备份下载"),
        QStringLiteral("将云端账套下载到本地，便于归档留存"),
        Symbol::Download, "btnBackupAccount", "green", QStringLiteral("常用"));
    addTool(32, QStringLiteral("恢复为新账套"),
        QStringLiteral("上传柠檬云 ZIP 备份包并新建账套，恢复成功或失败均清理云端副本"),
        Symbol::Restore, "btnCloudBackupRestore", "blue", QStringLiteral("云端任务"));
    addTool(3, QStringLiteral("修复账套"),
        QStringLiteral("依次处理科目编码冲突、同级重名和辅助核算非必录"),
        Symbol::Repair, "btnRepairAccount", "blue", QStringLiteral("本地工具"));
    addTool(13, QStringLiteral("空科目名称修复"),
        QStringLiteral("科目名称为空时，自动使用科目编码填充"),
        Symbol::Edit, "btnEmptySubjectName", "green", QStringLiteral("本地工具"));
    addTool(12, QStringLiteral("凭证日期异常修复"),
        QStringLiteral("将不存在的凭证日期自动调整为当月最后一天"),
        Symbol::Calendar, "btnVoucherDateRepair", "blue", QStringLiteral("本地工具"));
    addTool(5, QStringLiteral("科目编码冲突处理"),
        QStringLiteral("定位重复科目编码并完成冲突修正"),
        Symbol::Number, "btnSubjectCodeConflict", "violet", QStringLiteral("本地工具"));
    addTool(6, QStringLiteral("同级科目重名处理"),
        QStringLiteral("检查并整理同级科目中的名称重复"),
        Symbol::Copy, "btnSiblingNameDuplicate", "violet", QStringLiteral("本地工具"));
    addTool(7, QStringLiteral("复制登录 Cookie"),
        QStringLiteral("一键复制当前会话的登录凭证"),
        Symbol::Key, "btnCopyNingMengCookie", "green", QStringLiteral("快捷"));
    addTool(8, QStringLiteral("JSON 数据查询"),
        QStringLiteral("从本地 JSON 中快速检索业务数据"),
        Symbol::Code, "btnJsonQuery", "gold", QStringLiteral("查询"));
    addTool(9, QStringLiteral("科目编码添加分隔符"),
        QStringLiteral("批量规范科目编码的层级格式"),
        Symbol::Hierarchy, "btnSubjectCodeSeparator", "pink", QStringLiteral("本地工具"));
    addTool(10, QStringLiteral("上传专业版账套"),
        QStringLiteral("上传专业版压缩包并跟踪导入结果"),
        Symbol::Upload, "btnImportPackageUpload", "violet", QStringLiteral("云端任务"));
    addTool(33, QStringLiteral("附件补传"),
        QStringLiteral("按导入记录补齐缺件或为单据新增附件"),
        Symbol::Upload, "btnAttachmentRetry", "violet", QStringLiteral("内部工具"));
    addTool(11, QStringLiteral("辅助核算补非必录"),
        QStringLiteral("补齐凭证辅助核算的非必录配置"),
        Symbol::Check, "btnAllowNullAaType", "green", QStringLiteral("本地工具"));
    addTool(14, QStringLiteral("凭证余额科目编码修复"),
        QStringLiteral("根据科目编码前缀层级，统一凭证和余额的科目位数"),
        Symbol::Link, "btnReferenceAccountCodeRepair", "pink", QStringLiteral("本地工具"));
    addTool(15, QStringLiteral("凭证非末级科目转换"),
        QStringLiteral("重算科目层级与末级标记，确认并转换非末级凭证"),
        Symbol::Hierarchy, "btnNonLeafVoucherRepair", "violet", QStringLiteral("本地工具"));
    addTool(16, QStringLiteral("科目名称两侧空格清理"),
        QStringLiteral("去除科目名称左右两侧的空白字符，保留名称中间内容"),
        Symbol::Clean, "btnTrimSubjectName", "green", QStringLiteral("本地工具"));
    addTool(17, QStringLiteral("会计科目合并"),
        QStringLiteral("自由选择同父级科目，递归合并子科目、期初余额和凭证引用"),
        Symbol::Merge, "btnSubjectMerge", "violet", QStringLiteral("本地工具"));
    addTool(18, QStringLiteral("Access 2003 批量转换"),
        QStringLiteral("调用本机 Access 2003，将 AIS、AIY、MDB 批量转换为 Jet 4.0"),
        Symbol::Database, "btnAccess2003Converter", "blue", QStringLiteral("本地工具"));
    addTool(20, QStringLiteral("恢复备份包"),
        QStringLiteral("利信 LBK 转 MDB、企友 3E 控制库重建，恢复 BAK、用友 T3/T6、U8、畅捷通 T+、金蝶专业版、浪潮、新中大、航天信息 A6、航天金穗和速达备份。速达 3000 自动识别版本，速达 5000 支持 SDF 恢复并登记账套"),
        Symbol::Restore, "btnBackupRestore", "gold", QStringLiteral("数据库工具"));
    addTool(21, QString::fromUtf8(u8"选择删除数据库"),
        QString::fromUtf8(u8"勾选本地或 211 实例中的数据库进行删除，支持全选"),
        Symbol::Trash, "btnDatabaseCleanup", "danger", QString::fromUtf8(u8"数据库工具"));
    addTool(23, QStringLiteral("凭证编号修复"),
        QStringLiteral("整数小数转整数，非整数按当月最大编号递增，并显示修改明细"),
        Symbol::Number, "btnVoucherGroupNumRepair", "blue", QStringLiteral("本地工具"));
    addTool(24, QStringLiteral("科目余额表导账"),
        QStringLiteral("按来源软件上传余额、科目、凭证等原始表格，自动查询导账结果"),
        Symbol::Table, "btnSubjectBalanceImport", "blue", QStringLiteral("云端任务"));
    addTool(28, QStringLiteral("企业微信文档读写"),
        QStringLiteral("用当前账号在线查看和编辑文档，读取工作表并导出 JSON"),
        Symbol::Document, "btnWecomDocument", "gold", QStringLiteral("在线文档"));
    addTool(30, QStringLiteral("问题资料下载"),
        QStringLiteral("按问题编号下载企微附件、截图和遥测排查包"),
        Symbol::Download, "btnDiagnosticDownloads", "blue", QStringLiteral("导账排查"));
    addTool(31, QStringLiteral("网络抓包"),
        QStringLiteral("使用 LemonCapture 调试 HTTP 和 HTTPS 请求，查看最近 7 天的导出记录"),
        Symbol::Link, "btnLemonCapture", "green", QStringLiteral("以管理员权限打开"));
    const QStringList accents = {"", "blue", "violet", "pink", "green", "gold"};
    for (int i = 1; i <= 5; ++i) {
        auto &page = m_categories[i];
        const int count = page.cards.size();
        page.summary->setText(categoryDescription(i));
        auto *card = makeCard(m_categories[0].grid->parentWidget(), QString("categoryCard%1").arg(i),
            categoryTitle(i), categoryDescription(i), WorkspaceArt::categoryIcon(i), accents[i], {}, false, count);
        m_sections.append(card);
        connect(card, &QPushButton::clicked, this, [this, i]() { showCategory(i); });
    }
    QWidget *previous = m_categories[0].search;
    for (auto *button : m_shortcuts + m_sections) {
        QWidget::setTabOrder(previous, button);
        previous = button;
    }
    showCategory(0);
    // The workspace can stay open overnight, including in the system tray.
    auto *timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, &FunctionSelectWidget::updateDailyReading);
    timer->start(60000);
    connect(qApp, &QApplication::applicationStateChanged, this, &FunctionSelectWidget::updateDailyReading);
}

void FunctionSelectWidget::updateDailyReading()
{
    auto story = DailyReading::forDate(QDate::currentDate());
    auto *label = m_categories[0].summary;
    const auto metrics = label->fontMetrics();
    const int width = label->width();
    if (metrics.horizontalAdvance(story.text) > width) {
        // Prefer two complete phrases to a short tail on the second line.
        int best = 0;
        for (int i = 1; i < story.text.size(); ++i) {
            if (!QStringLiteral("。！？，").contains(story.text.at(i - 1))) continue;
            if (qAbs(2 * i - story.text.size()) < qAbs(2 * best - story.text.size())
                && metrics.horizontalAdvance(story.text.left(i)) <= width
                && metrics.horizontalAdvance(story.text.mid(i)) <= width)
                best = i;
        }
        if (best) story.text.insert(best, '\n');
    }
    m_readingTitle->setText(story.title);
    label->setText(story.text);
}

int FunctionSelectWidget::currentCategory() const { return m_pages->currentIndex(); }

void FunctionSelectWidget::showCategory(int category)
{
    if (category < 0 || category >= m_categories.size()) return;
    m_pages->setCurrentIndex(category);
    reflowCards();
    emit categoryChanged(category);
}

void FunctionSelectWidget::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    reflowCards();
}

void FunctionSelectWidget::reflowCards()
{
    const int category = currentCategory();
    if (category < 0 || category >= m_categories.size()) return;
    auto &page = m_categories[category];
    const QString query = page.search->text().trimmed();
    const bool home = category == 0 && query.isEmpty();
    const bool small = height() < 560;
    const bool tall = height() >= 800;
    if (category) {
        page.search->parentWidget()->setFixedHeight(tall ? 156 : 132);
        page.search->setFixedWidth(qBound(290, int(width() * .42), 480));
    } else {
        const int textWidth = qBound(330, int(width() * .47), 510);
        page.summary->setFixedWidth(textWidth);
        page.search->setFixedWidth(textWidth);
        page.search->parentWidget()->setFixedHeight(small ? 176 : tall ? 224 : 188);
        auto *layout = page.scroll->widget()->layout();
        layout->setContentsMargins(26, small ? 12 : 22, 26, 24);
        layout->setSpacing(small ? 8 : 18);
        page.grid->setVerticalSpacing(small ? 8 : 14);
        updateDailyReading();
    }
    auto *grid = page.grid;
    while (auto *item = grid->takeAt(0)) delete item;
    // Twelve equal tracks allow four shortcuts and two balanced rows of categories.
    for (int col = 0; col < 12; ++col) grid->setColumnStretch(col, 1);
    int row = 0;
    auto arrange = [&](const QVector<QPushButton*> &cards, int columns, int minHeight, bool balanceLast) {
        for (int pos = 0; pos < cards.size();) {
            const int count = qMin(columns, cards.size() - pos);
            const int span = 12 / (balanceLast ? count : columns);
            for (int i = 0; i < count; ++i) {
                auto *card = cards[pos++];
                card->setMinimumHeight(minHeight);
                grid->addWidget(card, row, i * span, 1, span);
                card->show();
            }
            ++row;
        }
    };
    if (category == 0) {
        page.shortcutsHeading->setVisible(home);
        if (!home) {
            for (auto *button : m_sections) button->hide();
            for (auto *button : m_shortcuts) button->hide();
        }
    }
    QVector<QPushButton*> matches;
    for (auto *card : page.cards) {
        if (!home && (query.isEmpty() || card->toolTip().contains(query, Qt::CaseInsensitive)))
            matches.append(card);
        else card->hide();
    }
    if (home) {
        grid->addWidget(page.shortcutsHeading, row++, 0, 1, 12);
        arrange(m_shortcuts, width() >= 916 ? 4 : width() >= 490 ? 2 : 1, small ? 68 : tall ? 90 : 76, true);
        page.heading->setText(QStringLiteral("功能分类"));
        grid->addWidget(page.heading, row++, 0, 1, 12);
        arrange(m_sections, width() >= 930 ? 3 : width() >= 610 ? 2 : 1, tall ? 144 : 118, true);
    } else {
        page.heading->setText((query.isEmpty() ? QStringLiteral("全部工具") : QStringLiteral("搜索结果"))
            + QStringLiteral("  ·  %1").arg(matches.size()));
        grid->addWidget(page.heading, row++, 0, 1, 12);
        int columns = width() >= 970 ? 3 : width() >= 610 ? 2 : 1;
        if (matches.size() == 4 || matches.size() == 2) columns = qMin(columns, 2);
        arrange(matches, columns, tall ? 178 : 156, matches.size() == 5);
    }
    page.empty->setVisible(!home && matches.isEmpty());
}
