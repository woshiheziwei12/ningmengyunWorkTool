#include "DiagnosticDownloadWidget.h"
#include "Common/DiagnosticDownloads.h"
#include "Common/WecomBrowser.h"
#include "Common/WecomDataOperation.h"
#include <QSemaphore>
#include <QSet>
#include <QElapsedTimer>
#include <QComboBox>
#include <QApplication>
#include <QCheckBox>
#include <QDateEdit>
#include <QHeaderView>
#include <QPointer>
#include <QRegExpValidator>
#include <QRegularExpression>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QTabWidget>
#include <QDesktopServices>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QInputDialog>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QThread>
#include <QUrl>
#include <QVBoxLayout>

DiagnosticDownloadWidget::DiagnosticDownloadWidget(QWidget *parent) : QWidget(parent)
{
    auto *layout = new QVBoxLayout(this);
    layout->setSpacing(12);
    m_tabs = new QTabWidget;
    m_tabs->addTab(dailyPage(),QStringLiteral("按日期查包"));
    auto *precise = new QWidget;
    auto *details = new QVBoxLayout(precise);
    m_tabs->addTab(precise,QStringLiteral("按包名、问题编号或任务号下载"));
    layout->addWidget(m_tabs,1);
    auto *search = new QHBoxLayout;
    auto *mode = new QComboBox;
    mode->addItems({QStringLiteral("手动反馈包名"),QStringLiteral("问题编号"),QStringLiteral("自动反馈任务号")});
    auto *id = new QLineEdit;
    const QStringList prompts{QStringLiteral("粘贴截图中的完整文件名，如 手机号_导账排查文件_年月日时分秒.zip"),
                              QStringLiteral("输入客服登记的问题编号，例如 3900"),QStringLiteral("输入遥测中的 importId")};
    id->setPlaceholderText(prompts.first());
    m_download = new QPushButton(QStringLiteral("下载资料"));
    search->addWidget(mode);
    search->addWidget(id,1);
    m_pickAttachment = new QPushButton(QStringLiteral("单独下载附件…"));
    m_pickAttachment->hide();
    search->addWidget(m_pickAttachment);
    search->addWidget(m_download);
    details->addLayout(search);
    auto *hint = new QLabel(QStringLiteral("按编号使用「在线读写」保存的个人企微会话。可单独选择一个附件，重新下载时自动续传已校验的分段。按包名下载仅需遥测登录。"));
    hint->setWordWrap(true);
    details->addWidget(hint);
    m_result = new QPlainTextEdit;
    m_result->setReadOnly(true);
    m_result->setMaximumBlockCount(1000);
    m_result->setPlaceholderText(QStringLiteral("下载完成后可在这里查看每份资料的结果。"));
    m_result->setMinimumHeight(112);
    details->addWidget(m_result,1);
    auto *summary = new QHBoxLayout;
    m_status = new QLabel;
    m_status->setObjectName("diagnosticsStatus");
    m_status->setTextFormat(Qt::PlainText);
    m_status->setWordWrap(true);
    connect(&m_tick,&QTimer::timeout,this,&DiagnosticDownloadWidget::updateProgress);
    m_open = new QPushButton(QStringLiteral("打开目录"));
    m_open->setEnabled(false);
    summary->addWidget(m_status,1);
    summary->addWidget(m_open);
    layout->addLayout(summary);

    m_settings = new QGroupBox(QStringLiteral("遥测登录  ·  当前 Windows 用户加密保存"));
    auto *form = new QFormLayout(m_settings);
    auto *origin = new QLineEdit;
    auto *username = new QLineEdit;
    auto *password = new QLineEdit;
    password->setObjectName("diagnosticsPassword");
    password->setEchoMode(QLineEdit::Password);
    password->setPlaceholderText(QStringLiteral("仅首次保存或更新时填写"));
    form->addRow(QStringLiteral("服务地址"),origin);
    auto *credentials = new QHBoxLayout;
    credentials->addWidget(username);
    credentials->addWidget(password);
    username->setPlaceholderText(QStringLiteral("管理台账号"));
    form->addRow(QStringLiteral("账号 / 密码"),credentials);
    auto *buttons = new QHBoxLayout;
    auto *forget = new QPushButton(QStringLiteral("清除本地配置"));
    auto *save = new QPushButton(QStringLiteral("验证并保存"));
    buttons->addStretch();
    buttons->addWidget(forget);
    buttons->addWidget(save);
    form->addRow(buttons);
    layout->addWidget(m_settings);
    const auto current = DiagnosticDownloads::settingsSummary();
    origin->setText(current["origin"].toString("https://acc-import-telemetry.ningmengyun.com"));
    username->setText(current["username"].toString());
    m_status->setText(current["configured"].toBool() ? QStringLiteral("已保存遥测配置")
        : current["message"].toString(QStringLiteral("未配置遥测，仍可获取企微资料。")));
    connect(save,&QPushButton::clicked,this,[=] {
        const auto host = origin->text(), user = username->text(), secret = password->text();
        password->clear();
        m_configuring = true;
        updateControls();
        m_status->setText(QStringLiteral("正在验证遥测登录"));
        startWorker([=] { return DiagnosticDownloads::configure(host,user,secret); }, [this](const QJsonObject &reply) {
            m_configuring = false;
            updateControls();
            display(reply);
            if (!reply["ok"].toBool()) {
                if (m_dayPending && isVisible() && m_tabs->currentIndex() == 0) ensureDay();
                return;
            }
            m_loaded = false;
            m_listError.clear();
            populate({});
            m_open->setEnabled(false);
            if (m_tabs->currentIndex() == 0) ensureDay();
        });
    });
    connect(forget,&QPushButton::clicked,this,[=] {
        if (!DiagnosticDownloads::forget()) { m_status->setText(QStringLiteral("清除配置失败。")); return; }
        m_loaded = false;
        m_listError.clear();
        populate({});
        m_phone->clear();
        m_open->setEnabled(false);
        m_result->clear();
        username->clear();
        password->clear();
        m_status->setText(QStringLiteral("已清除本地配置。"));
    });
    connect(mode,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[=](int i) {
        id->clear();
        id->setPlaceholderText(prompts.at(i));
        m_pickAttachment->setVisible(i==1);
    });
    connect(m_pickAttachment,&QPushButton::clicked,this,[this,id] {
        const auto number = id->text().trimmed();
        dispatch({{"protocolVersion",1},{"action","issue"},{"number",number},{"personalOnly",true},
                  {"attachmentsOnly",true},{"listAttachments",true}}, [this,number](const QJsonObject &reply) {
            const auto items = reply["data"].toObject()["attachments"].toArray();
            if (items.isEmpty()) return;
            QStringList labels;
            for (const auto &value : items) {
                const auto item = value.toObject();
                auto label = QStringLiteral("%1.  %2  ").arg(item["index"].toInt()).arg(item["field"].toString())
                    + item["name"].toString();
                if (item.contains("bytes")) label += "  " + QLocale().formattedDataSize(qint64(item["bytes"].toDouble()),1);
                if (item.contains("resumeBytes"))
                    label += QStringLiteral("  （可续传，已保存 %1）").arg(QLocale().formattedDataSize(qint64(item["resumeBytes"].toDouble()),1));
                labels << label;
            }
            bool ok = false;
            const auto picked = QInputDialog::getItem(this,QStringLiteral("单独下载附件"),
                QStringLiteral("问题 %1  ·  请选择一个附件").arg(number),labels,0,false,&ok);
            const int index = labels.indexOf(picked);
            if (ok && index>=0)
                dispatch({{"protocolVersion",1},{"action","issue"},{"number",number},{"personalOnly",true},
                          {"attachmentsOnly",true},{"attachmentId",items.at(index).toObject()["attachmentId"]}}, {});
        });
    });
    connect(id,&QLineEdit::returnPressed,m_download,&QPushButton::click);
    connect(m_download,&QPushButton::clicked,this,[=] {
        const auto value = id->text().trimmed();
        if (mode->currentIndex() == 0) {
            dispatch({{"protocolVersion",1},{"action","manual"},{"fileName",value}}, {});
        } else if (mode->currentIndex() == 2) {
            dispatch({{"protocolVersion",1},{"action","download"},{"importId",value}}, {});
        } else {
            dispatch({{"protocolVersion",1},{"action","issue"},{"number",value}}, [this,value](const QJsonObject &reply) {
                const auto items = reply["data"].toObject()["feedback"].toObject()["candidates"].toArray();
                if (items.isEmpty()) return;
                QStringList labels;
                for (const auto &entry : items) {
                    const auto item = entry.toObject();
                    labels << QStringLiteral("%1.  %2    %3 字节").arg(labels.size()+1).arg(item["time"].toString())
                        .arg(qint64(item["bytes"].toDouble()));
                }
                bool ok = false;
                const auto picked = QInputDialog::getItem(this,QStringLiteral("选择手动反馈包"),
                    QStringLiteral("请核对上传时间（北京时间）和大小"),labels,0,false,&ok);
                if (ok && labels.contains(picked))
                    dispatch({{"protocolVersion",1},{"action","manual"},{"number",value},
                              {"packageId",items.at(labels.indexOf(picked)).toObject()["packageId"]}}, {});
            });
        }
    });
    connect(m_tabs,&QTabWidget::currentChanged,this,[this](int index) {
        if (index == 0) ensureDay();
    });
    connect(m_open,&QPushButton::clicked,this,[this] { QDesktopServices::openUrl(QUrl::fromLocalFile(m_folder)); });
}

namespace {
QDate todayInBeijing()
{
    return QDateTime::currentDateTimeUtc().toOffsetFromUtc(8*3600).date();
}
enum Column { Selected, Uploaded, Mobile, Kind, Size, Result, Columns };
}

QWidget *DiagnosticDownloadWidget::dailyPage()
{
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    auto *filters = new QHBoxLayout;
    m_date = new QDateEdit(todayInBeijing());
    m_date->setDisplayFormat("yyyy-MM-dd");
    m_date->setCalendarPopup(true);
    m_date->setKeyboardTracking(false);
    m_date->setDateRange(QDate(1970,1,1),todayInBeijing());
    m_today = new QPushButton(QStringLiteral("今天"));
    m_phone = new QLineEdit;
    m_phone->setPlaceholderText(QStringLiteral("手机号或任意连续几位数字"));
    m_phone->setValidator(new QRegExpValidator(QRegExp("[0-9]{0,11}"),m_phone));
    m_phone->setClearButtonEnabled(true);
    m_refresh = new QPushButton(QStringLiteral("查询"));
    filters->addWidget(new QLabel(QStringLiteral("上传日期")));
    filters->addWidget(m_date);
    filters->addWidget(m_today);
    filters->addWidget(m_phone,1);
    filters->addWidget(m_refresh);
    layout->addLayout(filters);

    m_table = new QTableWidget(0,Columns);
    m_table->setHorizontalHeaderLabels({QStringLiteral("选择"),QStringLiteral("上传时间（北京）"),
        QStringLiteral("手机号"),QStringLiteral("反馈类型"),QStringLiteral("大小"),QStringLiteral("下载结果")});
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setSelectionMode(QAbstractItemView::NoSelection);
    m_table->setAlternatingRowColors(true);
    m_table->verticalHeader()->hide();
    m_table->verticalHeader()->setDefaultSectionSize(34);
    m_table->setColumnWidth(Selected,54);
    m_table->setColumnWidth(Uploaded,172);
    m_table->setColumnWidth(Mobile,126);
    m_table->setColumnWidth(Kind,100);
    m_table->setColumnWidth(Size,92);
    m_table->horizontalHeader()->setStretchLastSection(true);
    m_table->setMinimumHeight(210);
    layout->addWidget(m_table,1);
    auto *actions = new QHBoxLayout;
    m_all = new QCheckBox(QStringLiteral("全选当前结果"));
    m_count = new QLabel;
    m_count->setTextFormat(Qt::PlainText);
    m_count->setWordWrap(true);
    m_batch = new QPushButton(QStringLiteral("下载选中包"));
    actions->addWidget(m_all);
    actions->addWidget(m_count,1);
    actions->addWidget(m_batch);
    layout->addLayout(actions);

    connect(m_date,&QDateEdit::dateChanged,this,[this](const QDate &date) {
        m_followToday = date == todayInBeijing();
        refreshDay();
    });
    connect(m_today,&QPushButton::clicked,this,[this] {
        m_date->setMaximumDate(todayInBeijing());
        if (m_date->date() == todayInBeijing()) refreshDay();
        else m_date->setDate(todayInBeijing());
    });
    connect(m_refresh,&QPushButton::clicked,this,&DiagnosticDownloadWidget::refreshDay);
    connect(m_phone,&QLineEdit::textChanged,this,&DiagnosticDownloadWidget::filterRows);
    connect(m_table,&QTableWidget::itemChanged,this,&DiagnosticDownloadWidget::selectionChanged);
    connect(m_all,&QCheckBox::clicked,this,[this](bool checked) {
        QSignalBlocker block(m_table);
        for (int i=0; i<m_table->rowCount(); ++i) {
            auto *item = m_table->item(i,Selected);
            if (!m_table->isRowHidden(i) && item->flags().testFlag(Qt::ItemIsEnabled))
                item->setCheckState(checked ? Qt::Checked : Qt::Unchecked);
        }
        selectionChanged();
    });
    connect(m_batch,&QPushButton::clicked,this,[this] {
        QJsonArray ids;
        for (int i=0; i<m_table->rowCount(); ++i) {
            auto *item = m_table->item(i,Selected);
            if (!m_table->isRowHidden(i) && item->checkState() == Qt::Checked) ids.append(item->data(Qt::UserRole).toString());
        }
        if (ids.isEmpty()) return;
        dispatch({{"protocolVersion",1},{"action","batch"},{"date",m_date->date().toString(Qt::ISODate)},{"packageIds",ids}}, {});
    });
    selectionChanged();
    return page;
}

void DiagnosticDownloadWidget::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    if (m_tabs->currentIndex() == 0) ensureDay();
}

void DiagnosticDownloadWidget::ensureDay()
{
    if (m_configuring) {
        m_dayPending = true;
        return;
    }
    m_dayPending = false;
    if (m_listing) return;
    const auto today = todayInBeijing();
    m_date->setMaximumDate(today);
    if (m_followToday && m_date->date() != today) {
        QSignalBlocker block(m_date);
        m_date->setDate(today);
        m_loaded = false;
    }
    if (!m_loaded && DiagnosticDownloads::settingsSummary()["configured"].toBool())
        refreshDay();
}

void DiagnosticDownloadWidget::refreshDay()
{
    if (m_configuring || m_listing) return;
    m_listing = true;
    m_loaded = false;
    m_listError.clear();
    populate({});
    updateControls();
    const auto date = m_date->date().toString(Qt::ISODate);
    startWorker([date] {
        return DiagnosticDownloads::execute({{"protocolVersion",1},{"action","list"},{"date",date}});
    },[this,date](const QJsonObject &reply) {
        m_listing = false;
        m_loaded = reply["ok"].toBool();
        if (m_loaded) {
            populate(reply["data"].toObject()["items"].toArray());
        } else {
            const auto error = reply["error"].toObject();
            m_listError = error["message"].toString() + "  " + error["code"].toString();
        }
        updateControls();
        if (m_followToday && date != todayInBeijing().toString(Qt::ISODate)) ensureDay();
    });
}

void DiagnosticDownloadWidget::updateControls()
{
    const bool busy = m_listing || m_configuring || !m_jobs.isEmpty();
    const bool canQuery = !m_listing && !m_configuring;
    setProperty("sessionBusyDiagnostics",busy);
    m_date->setEnabled(canQuery);
    m_refresh->setEnabled(canQuery);
    m_today->setEnabled(canQuery);
    m_phone->setEnabled(!m_configuring);
    m_table->setEnabled(!m_configuring);
    m_download->setEnabled(canStart());
    m_pickAttachment->setEnabled(canStart());
    m_settings->setEnabled(!busy);
    selectionChanged();
}

void DiagnosticDownloadWidget::populate(const QJsonArray &rows)
{
    QSignalBlocker block(m_table);
    m_table->setUpdatesEnabled(false);
    m_table->setRowCount(0);
    m_table->setRowCount(rows.size());
    for (int i=0; i<rows.size(); ++i) {
        const auto entry = rows.at(i).toObject();
        auto *box = new QTableWidgetItem;
        const auto bytes = qint64(entry["bytes"].toDouble());
        const bool allowed = bytes <= 1073741824LL;
        box->setFlags(allowed ? (Qt::ItemIsEnabled | Qt::ItemIsUserCheckable) : Qt::NoItemFlags);
        box->setCheckState(Qt::Unchecked);
        box->setData(Qt::UserRole,entry["packageId"].toString());
        m_table->setItem(i,Selected,box);
        const auto source = entry["source"].toString();
        const auto kind = source == "manual" ? QStringLiteral("手动反馈") :
            source == "online" ? QStringLiteral("在线导账") : QStringLiteral("自动反馈");
        const auto phone = entry["mobile"].toString();
        m_table->setItem(i,Uploaded,new QTableWidgetItem(entry["time"].toString()));
        m_table->setItem(i,Mobile,new QTableWidgetItem(phone.isEmpty() ? QStringLiteral("—") : phone));
        m_table->setItem(i,Kind,new QTableWidgetItem(kind));
        m_table->setItem(i,Size,new QTableWidgetItem(QLocale().formattedDataSize(bytes,1)));
        m_table->setItem(i,Result,new QTableWidgetItem(allowed ? QString() : QStringLiteral("超过 1 GiB")));
    }
    filterRows();
    m_table->setUpdatesEnabled(true);
}

void DiagnosticDownloadWidget::filterRows()
{
    QSignalBlocker block(m_table);
    const auto text = m_phone->text();
    for (int i=0; i<m_table->rowCount(); ++i) {
        const bool hidden = !m_table->item(i,Mobile)->text().contains(text);
        m_table->setRowHidden(i,hidden);
        if (hidden) m_table->item(i,Selected)->setCheckState(Qt::Unchecked);
    }
    selectionChanged();
}

void DiagnosticDownloadWidget::selectionChanged()
{
    int visible=0, selectable=0, checked=0;
    QSet<QString> downloading;
    for (const auto &job : qAsConst(m_jobs))
        for (const auto &id : job.request["packageIds"].toArray()) downloading.insert(id.toString());
    bool overlaps = false;
    for (int i=0; i<m_table->rowCount(); ++i) {
        if (m_table->isRowHidden(i)) continue;
        ++visible;
        auto *item = m_table->item(i,Selected);
        if (item->flags().testFlag(Qt::ItemIsEnabled)) ++selectable;
        if (item->checkState() == Qt::Checked) {
            ++checked;
            if (downloading.contains(item->data(Qt::UserRole).toString())) overlaps = true;
        }
    }
    m_all->setEnabled(selectable > 0 && !m_configuring);
    m_all->setChecked(checked > 0 && checked == selectable);
    if (m_listing) m_count->setText(QStringLiteral("正在查询排查包…"));
    else if (!m_listError.isEmpty()) m_count->setText(m_listError);
    else m_count->setText(QStringLiteral("匹配 %1 / %2，已选 %3").arg(visible).arg(m_table->rowCount()).arg(checked)
                          + (checked > 100 ? QStringLiteral("（每次最多 100 个）") : QString()));
    if (overlaps) m_count->setText(m_count->text() + QStringLiteral("（含正在下载的包）"));
    m_batch->setEnabled(checked > 0 && checked <= 100 && !overlaps && canStart() && !m_listing);
}

void DiagnosticDownloadWidget::reportBatch(const QJsonObject &data)
{
    QSignalBlocker block(m_table);
    m_folder = data["folder"].toString();
    m_open->setEnabled(!m_folder.isEmpty());
    m_result->appendPlainText(m_folder);
    const auto files = data["files"].toArray(), errors = data["errors"].toArray();
    QHash<QString,int> rows;
    for (int i=0; i<m_table->rowCount(); ++i) rows.insert(m_table->item(i,Selected)->data(Qt::UserRole).toString(),i);
    for (const auto &value : files) {
        const auto file = value.toObject();
        const int row = rows.value(file["packageId"].toString(),-1);
        if (row < 0) continue;
        auto *status = m_table->item(row,Result);
        status->setText(QStringLiteral("已下载 · ") + QFileInfo(file["path"].toString()).fileName());
        status->setToolTip(file["path"].toString());
        m_table->item(row,Selected)->setCheckState(Qt::Unchecked);
    }
    for (const auto &value : errors) {
        const auto error = value.toObject();
        const int row = rows.value(error["packageId"].toString(),-1);
        if (row < 0) continue;
        auto *status = m_table->item(row,Result);
        status->setText(QStringLiteral("失败 · ") + error["code"].toString());
        status->setToolTip(error["message"].toString());
    }
    selectionChanged();
    m_status->setText(QStringLiteral("下载完成，成功 %1 个，失败 %2 个。").arg(files.size()).arg(errors.size()));
}

// WebView2 stays on the GUI thread. Only the diagnostics worker waits for it.
// The peer shares the document profile without navigating the user's open page.
namespace {
QJsonObject runPersonalRequest(QPointer<WecomBrowser> peer, const QJsonObject &request)
{
    struct Pending {
        QSemaphore ready;
        QElapsedTimer elapsed;
        QJsonObject response;
    };
    const auto pending = std::make_shared<Pending>();
    pending->elapsed.start();
    QMetaObject::invokeMethod(qApp,[pending,peer,request] {
        if (pending->elapsed.hasExpired(9000)) {
            pending->response = {{"ok",false},{"code","wecom_timeout"},{"message",QStringLiteral("工作台忙，请稍后重试。")}};
            pending->ready.release();
            return;
        }
        auto finish = [pending](const QJsonObject &result) {
            pending->response = result;
            pending->ready.release();
        };
        if (!peer || !peer->hasSavedSession()) {
            finish({{"ok",false},{"code","login_required"},
                    {"message",QStringLiteral("请在工作台「在线读写」扫码登录并保存个人会话。")}});
        } else if (request["action"]=="downloadAttachment") {
            // This action is constructed by downloadInBrowser only, never forwarded from the pipe.
            const QUrl url(request["address"].toString(),QUrl::StrictMode);
            const auto name = request["name"].toString(), path = request["temporaryPath"].toString();
            const auto expected = request["expected"].toVariant().toLongLong();
            if (request.contains("timeoutMs"))
                peer->downloadAttachmentRange(url,name,path,expected,request["first"].toVariant().toLongLong(),
                    request["end"].toVariant().toLongLong(),qMax(1,request["timeoutMs"].toInt()-int(pending->elapsed.elapsed())),finish);
            else
                peer->downloadAttachment(url,name,path,expected,finish);
        } else if (request["action"]!="schema" && request["action"]!="read") {
            finish({{"ok",false},{"code","invalid_request"},{"message",QStringLiteral("工单只支持读取。")}});
        } else {
            WecomData::run(peer,request,finish);
        }
    },Qt::QueuedConnection);
    // Include the possible GUI queue delay and allow the browser to cancel before staging is removed.
    const int timeoutMs = request["action"]=="downloadAttachment" ? DiagnosticDownloads::FileTimeoutMs + 15000 : 80000;
    if (!pending->ready.tryAcquire(1,timeoutMs))
        return {{"ok",false},{"code","wecom_timeout"},{"message",QStringLiteral("等待个人企微会话超时，请检查登录状态。")}};
    return pending->response;
}
}

bool DiagnosticDownloadWidget::Job::overlaps(const QJsonObject &other) const
{
    const auto action = request["action"].toString();
    if (action != other["action"].toString()) return false;
    if (action == "issue") {
        if (request["number"] != other["number"]) return false;
        if (request["listAttachments"].toBool() || other["listAttachments"].toBool())
            return request["listAttachments"].toBool() == other["listAttachments"].toBool();
        const auto first = request["attachmentId"].toString(), second = other["attachmentId"].toString();
        return first.isEmpty() || second.isEmpty() || first == second;
    }
    if (action == "batch") {
        const auto active = request["packageIds"].toArray();
        for (const auto &id : other["packageIds"].toArray())
            if (active.contains(id)) return true;
        return false;
    }
    return request == other;
}

QString DiagnosticDownloadWidget::Job::progressText() const
{
    const auto ms = elapsed.elapsed();
    const auto idle = (ms - lastProgress) / 1000;
    QStringList parts{stage};
    if (!bytes.isEmpty()) {
        parts << bytes;
        if (idle >= 10) parts << QStringLiteral("%1 秒未收到新数据").arg(idle);
    }
    parts << QStringLiteral("已用 %1:%2").arg(ms/60000).arg(ms/1000%60,2,10,QChar('0'));
    return label + parts.join(QStringLiteral("  ·  "));
}

QJsonObject DiagnosticDownloadWidget::status(const QJsonObject &request) const
{
    auto result = DiagnosticDownloads::execute(request);
    if (!result["ok"].toBool()) return result;
    auto data = result["data"].toObject();
    QJsonArray tasks;
    for (auto it = m_jobs.cbegin(); it != m_jobs.cend(); ++it) {
        const auto &job = it.value();
        tasks.append(QJsonObject{{"taskId",QString::number(it.key())},{"action",job.request["action"]},
                                 {"progress",job.progressText()},{"elapsedSeconds",int(job.elapsed.elapsed()/1000)}});
    }
    data["tasks"] = tasks;
    data["maxConcurrent"] = MaxJobs;
    data["configuring"] = m_configuring;
    return LocalToolServer::success(data);
}

void DiagnosticDownloadWidget::dispatch(const QJsonObject &request, LocalToolServer::Reply reply)
{
    const auto action = request["action"].toString();
    if (action == "status") {
        if (reply) reply(status(request));
        return;
    }
    if (action != "issue" && action != "list" && action != "manual" && action != "download" && action != "batch") {
        if (reply) reply(LocalToolServer::error("invalid_request",QStringLiteral("请检查资料操作类型。")));
        return;
    }
    const auto reject = [this,&reply](const QString &message) {
        m_result->appendPlainText(message);
        if (reply) reply(LocalToolServer::error("busy",message));
    };
    for (auto it = m_jobs.cbegin(); it != m_jobs.cend(); ++it) {
        if (it->overlaps(request)) {
            reject(QStringLiteral("任务 #%1 已在处理相同资料。").arg(it.key()) + it->progressText());
            return;
        }
    }
    if (!canStart()) {
        reject(m_configuring ? QStringLiteral("正在验证遥测登录，请稍后重试。")
                             : QStringLiteral("已有 %1 个任务在运行，请稍后重试。").arg(MaxJobs));
        return;
    }

    const bool needsDocument = action=="issue" || (action=="manual" && request.contains("number"));
    const auto id = ++m_nextJobId;
    auto &job = m_jobs[id];
    job.request = request;
    const auto number = request["number"].toString();
    if (needsDocument && QRegularExpression("\\A[1-9][0-9]{0,8}\\z").match(number).hasMatch())
        job.label = QStringLiteral("问题 %1  ·  ").arg(number);
    job.elapsed.start();
    setStage(id,needsDocument ? QStringLiteral("正在读取企微工单") :
                action=="list" ? QStringLiteral("正在查询排查包") : QStringLiteral("正在下载排查包"));
    updateControls();
    if (!m_tick.isActive()) m_tick.start(1000);

    QPointer<DiagnosticDownloadWidget> page(this);
    QPointer<WecomBrowser> peer;
    if (needsDocument && createDocumentPeer) {
        peer = createDocumentPeer();
        if (peer) connect(peer,&WecomBrowser::attachmentProgress,this,[this,id](qint64 received,qint64 total) {
            auto it = m_jobs.find(id);
            if (it == m_jobs.end()) return;
            it->lastProgress = it->elapsed.elapsed();
            it->bytes = QStringLiteral("已接收 %1").arg(QLocale().formattedDataSize(received,1));
            if (total > 0)
                it->bytes += QStringLiteral(" / %1（%2%）").arg(QLocale().formattedDataSize(total,1)).arg(received*100/total);
            updateProgress();
        });
    }
    startWorker([request,page,peer,id] {
        DiagnosticDownloads::PersonalRequest personal;
        if (peer) personal = [peer](const QJsonObject &operation) { return runPersonalRequest(peer,operation); };
        return DiagnosticDownloads::execute(request,[page,id](const QString &stage) {
            QMetaObject::invokeMethod(qApp,[page,id,stage] {
                if (page) page->setStage(id,stage);
            },Qt::QueuedConnection);
        },personal);
    }, [this,id,peer,reply](const QJsonObject &result) {
        if (peer) peer->deleteLater();
        const auto label = m_jobs.take(id).label;
        m_result->appendPlainText(QStringLiteral("—— 任务 #%1  ").arg(id) + label);
        if (m_jobs.isEmpty()) m_tick.stop();
        updateControls();
        display(result);
        m_result->appendPlainText(m_status->text());
        updateProgress();
        if (reply) reply(result);
    });
}

void DiagnosticDownloadWidget::setStage(quint64 id, const QString &stage)
{
    auto it = m_jobs.find(id);
    if (it == m_jobs.end()) return;
    it->stage = stage;
    it->bytes.clear();
    it->lastProgress = it->elapsed.elapsed();
    updateProgress();
}

void DiagnosticDownloadWidget::updateProgress()
{
    QStringList lines;
    for (auto it = m_jobs.cbegin(); it != m_jobs.cend(); ++it)
        lines << QStringLiteral("任务 #%1  ·  ").arg(it.key()) + it->progressText();
    if (!lines.isEmpty()) m_status->setText(lines.join('\n'));
}

bool DiagnosticDownloadWidget::canStart() const
{
    return !m_configuring && m_jobs.size() < MaxJobs;
}

void DiagnosticDownloadWidget::startWorker(std::function<QJsonObject()> job, LocalToolServer::Reply reply)
{
    auto result = std::make_shared<QJsonObject>();
    auto *worker = QThread::create([job,result] {
        try { *result = job(); }
        catch (...) { *result = LocalToolServer::error("internal_error",QStringLiteral("处理资料时发生异常。")); }
    });
    connect(worker,&QThread::finished,worker,&QObject::deleteLater);
    connect(worker,&QThread::finished,this,[result,reply] { reply(*result); });
    worker->start();
}

void DiagnosticDownloadWidget::display(const QJsonObject &result)
{
    auto data = result["data"].toObject();
    if (data.contains("items")) {
        m_status->setText(QStringLiteral("%1 查到 %2 个排查包").arg(data["date"].toString()).arg(data["items"].toArray().size()));
        return;
    }
    if (data.contains("errors")) {
        reportBatch(data);
        return;
    }
    if (data.contains("configured")) {
        m_status->setText(data["configured"].toBool() ? QStringLiteral("已保存遥测配置。") : QStringLiteral("尚未配置遥测。"));
        return;
    }
    if (!result["ok"].toBool()) {
        auto error = result["error"].toObject();
        m_status->setText(error["message"].toString() + "  " + error["code"].toString());
        return;
    }
    const auto folder = data["path"].toString().isEmpty() ? data["folder"].toString()
                                                         : QFileInfo(data["path"].toString()).absolutePath();
    if (!folder.isEmpty()) {
        m_folder = folder;
        m_open->setEnabled(true);
        m_result->appendPlainText(folder);
    }
    for (const auto &entry : data["files"].toArray())
        m_result->appendPlainText(entry.toObject()["field"].toString() + "  " + QFileInfo(entry.toObject()["path"].toString()).fileName());
    for (const auto &entry : data["attachmentErrors"].toArray())
        m_result->appendPlainText(entry.toObject()["field"].toString() + "  " + entry.toObject()["message"].toString());
    if (data.contains("attachments")) {
        const auto items = data["attachments"].toArray();
        for (const auto &value : items) {
            const auto item = value.toObject();
            m_result->appendPlainText(item["field"].toString()+"  "+item["name"].toString());
        }
        m_status->setText(QStringLiteral("问题 %1 共找到 %2 个附件，尚未下载。").arg(data["number"].toString()).arg(items.size()));
        return;
    }
    if (data.contains("attachmentId")) {
        m_status->setText(data["complete"].toBool() ? QStringLiteral("已保存选中的附件。") : QStringLiteral("附件下载失败，请查看明细。"));
        return;
    }
    const auto feedback = data.contains("feedback") ? data["feedback"].toObject() : data;
    const auto kind = feedback["source"] == "automatic" ? QStringLiteral("自动反馈包  ") : QStringLiteral("手动反馈包  ");
    m_result->appendPlainText(kind + feedback["path"].toString(feedback["message"].toString())
        + "  " + feedback["code"].toString());
    for (const auto &entry : feedback["candidates"].toArray()) {
        const auto row = entry.toObject();
        m_result->appendPlainText(QStringLiteral("%1  %2 字节").arg(row["time"].toString()).arg(qint64(row["bytes"].toDouble())));
    }
    if (data.contains("attachmentErrors")) {
        const auto saved = data["files"].toArray().size(), failed = data["attachmentErrors"].toArray().size();
        m_status->setText(QStringLiteral("企微附件已保存 %1 个，失败 %2 个。").arg(saved).arg(failed)
            + (failed || feedback["code"] != "deferred" ? QStringLiteral("请在按编号下载页查看明细。") : QString()));
    } else {
        m_status->setText(data["complete"].toBool(feedback.contains("path")) ? QStringLiteral("下载完成。") : QStringLiteral("请查看下载明细。"));
    }
}
