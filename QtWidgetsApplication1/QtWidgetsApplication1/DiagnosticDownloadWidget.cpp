#include "DiagnosticDownloadWidget.h"
#include "Common/DiagnosticDownloads.h"
#include "Common/WecomBrowser.h"
#include "Common/WecomDataOperation.h"
#include <QSemaphore>
#include <QElapsedTimer>
#include <QComboBox>
#include <QApplication>
#include <QCheckBox>
#include <QDateEdit>
#include <QHeaderView>
#include <QPointer>
#include <QRegExpValidator>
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
    auto *download = new QPushButton(QStringLiteral("下载资料"));
    search->addWidget(mode);
    search->addWidget(id,1);
    search->addWidget(download);
    details->addLayout(search);
    auto *hint = new QLabel(QStringLiteral("按编号自动使用「在线读写」保存的个人企微会话读取工单并下载附件。按包名下载仅需遥测登录。"));
    hint->setWordWrap(true);
    details->addWidget(hint);
    m_result = new QPlainTextEdit;
    m_result->setReadOnly(true);
    m_result->setPlaceholderText(QStringLiteral("下载完成后可在这里查看每份资料的结果。"));
    m_result->setMinimumHeight(112);
    details->addWidget(m_result,1);
    auto *summary = new QHBoxLayout;
    m_status = new QLabel;
    m_status->setTextFormat(Qt::PlainText);
    m_status->setWordWrap(true);
    m_open = new QPushButton(QStringLiteral("打开目录"));
    m_open->setEnabled(false);
    summary->addWidget(m_status,1);
    summary->addWidget(m_open);
    layout->addLayout(summary);

    auto *group = new QGroupBox(QStringLiteral("遥测登录  ·  当前 Windows 用户加密保存"));
    auto *form = new QFormLayout(group);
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
    layout->addWidget(group);
    const auto current = DiagnosticDownloads::settingsSummary();
    origin->setText(current["origin"].toString("https://acc-import-telemetry.ningmengyun.com"));
    username->setText(current["username"].toString());
    m_status->setText(current["configured"].toBool() ? QStringLiteral("已保存遥测配置")
        : current["message"].toString(QStringLiteral("未配置遥测，仍可获取企微资料。")));
    connect(save,&QPushButton::clicked,this,[=] {
        const auto host = origin->text(), user = username->text(), secret = password->text();
        password->clear();
        run([=] { return DiagnosticDownloads::configure(host,user,secret); }, [this](const QJsonObject &reply) {
            if (!reply["ok"].toBool()) return;
            m_loaded = false;
            populate({});
            m_open->setEnabled(false);
            if (m_tabs->currentIndex() == 0) refreshDay();
        });
    });
    connect(forget,&QPushButton::clicked,this,[=] {
        if (!DiagnosticDownloads::forget()) { m_status->setText(QStringLiteral("清除配置失败。")); return; }
        m_loaded = false;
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
    });
    connect(id,&QLineEdit::returnPressed,download,&QPushButton::click);
    connect(download,&QPushButton::clicked,this,[=] {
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
        if (index == 0 && !m_loaded && DiagnosticDownloads::settingsSummary()["configured"].toBool()) refreshDay();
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
    auto *today = new QPushButton(QStringLiteral("今天"));
    m_phone = new QLineEdit;
    m_phone->setPlaceholderText(QStringLiteral("手机号或任意连续几位数字"));
    m_phone->setValidator(new QRegExpValidator(QRegExp("[0-9]{0,11}"),m_phone));
    m_phone->setClearButtonEnabled(true);
    auto *refresh = new QPushButton(QStringLiteral("查询"));
    filters->addWidget(new QLabel(QStringLiteral("上传日期")));
    filters->addWidget(m_date);
    filters->addWidget(today);
    filters->addWidget(m_phone,1);
    filters->addWidget(refresh);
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
    m_batch = new QPushButton(QStringLiteral("下载选中包"));
    actions->addWidget(m_all);
    actions->addWidget(m_count,1);
    actions->addWidget(m_batch);
    layout->addLayout(actions);

    connect(m_date,&QDateEdit::dateChanged,this,[this](const QDate &date) {
        m_followToday = date == todayInBeijing();
        refreshDay();
    });
    connect(today,&QPushButton::clicked,this,[this] {
        m_date->setMaximumDate(todayInBeijing());
        if (m_date->date() == todayInBeijing()) refreshDay();
        else m_date->setDate(todayInBeijing());
    });
    connect(refresh,&QPushButton::clicked,this,&DiagnosticDownloadWidget::refreshDay);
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
    if (property("sessionBusyDiagnostics").toBool()) return;
    const auto today = todayInBeijing();
    m_date->setMaximumDate(today);
    if (m_followToday && m_date->date() != today) {
        QSignalBlocker block(m_date);
        m_date->setDate(today);
        m_loaded = false;
    }
    if (m_tabs->currentIndex() == 0 && !m_loaded && DiagnosticDownloads::settingsSummary()["configured"].toBool())
        refreshDay();
}

void DiagnosticDownloadWidget::refreshDay()
{
    if (property("sessionBusyDiagnostics").toBool()) return;
    m_loaded = false;
    populate({});
    m_open->setEnabled(false);
    const auto date = m_date->date().toString(Qt::ISODate);
    dispatch({{"protocolVersion",1},{"action","list"},{"date",date}},[this](const QJsonObject &reply) {
        if (!reply["ok"].toBool()) return;
        m_loaded = true;
        populate(reply["data"].toObject()["items"].toArray());
    });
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
    for (int i=0; i<m_table->rowCount(); ++i) {
        if (m_table->isRowHidden(i)) continue;
        ++visible;
        auto *item = m_table->item(i,Selected);
        if (item->flags().testFlag(Qt::ItemIsEnabled)) ++selectable;
        if (item->checkState() == Qt::Checked) ++checked;
    }
    m_all->setEnabled(selectable > 0);
    m_all->setChecked(checked > 0 && checked == selectable);
    m_count->setText(QStringLiteral("匹配 %1 / %2，已选 %3").arg(visible).arg(m_table->rowCount()).arg(checked)
        + (checked > 100 ? QStringLiteral("（每次最多 100 个）") : QString()));
    m_batch->setEnabled(checked > 0 && checked <= 100);
}

void DiagnosticDownloadWidget::reportBatch(const QJsonObject &data)
{
    QSignalBlocker block(m_table);
    m_folder = data["folder"].toString();
    m_open->setEnabled(!m_folder.isEmpty());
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
            peer->downloadAttachment(QUrl(request["address"].toString(), QUrl::StrictMode),
                request["name"].toString(),request["temporaryPath"].toString(),
                request["expected"].toVariant().toLongLong(),finish);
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

void DiagnosticDownloadWidget::dispatch(const QJsonObject &request, LocalToolServer::Reply reply)
{
    QPointer<DiagnosticDownloadWidget> page(this);
    QPointer<WecomBrowser> peer;
    const bool needsDocument = request["action"]=="issue" ||
        (request["action"]=="manual" && request.contains("number"));
    if (needsDocument && !property("sessionBusyDiagnostics").toBool() && createDocumentPeer) {
        peer = createDocumentPeer();
    }
    run([request,page,peer] {
        DiagnosticDownloads::PersonalRequest personal;
        if (peer) personal = [peer](const QJsonObject &operation) { return runPersonalRequest(peer,operation); };
        return DiagnosticDownloads::execute(request,[page](int current,int total) {
            QMetaObject::invokeMethod(qApp,[page,current,total] {
                if (page) page->m_status->setText(QStringLiteral("正在下载第 %1 / %2 个排查包…").arg(current).arg(total));
            },Qt::QueuedConnection);
        },personal);
    }, [peer,reply](const QJsonObject &result) {
        if (peer) peer->deleteLater();
        if (reply) reply(result);
    });
}

void DiagnosticDownloadWidget::run(std::function<QJsonObject()> job, LocalToolServer::Reply reply)
{
    if (property("sessionBusyDiagnostics").toBool()) {
        if (reply) reply(LocalToolServer::error("busy",QStringLiteral("正在处理其他下载请求。")));
        return;
    }
    setProperty("sessionBusyDiagnostics",true);
    setEnabled(false);
    m_status->setText(QStringLiteral("正在处理，请稍候…"));
    auto result = std::make_shared<QJsonObject>();
    auto *worker = QThread::create([job,result] {
        try { *result = job(); }
        catch (...) { *result = LocalToolServer::error("internal_error",QStringLiteral("处理资料时发生异常。")); }
    });
    connect(worker,&QThread::finished,worker,&QObject::deleteLater);
    connect(worker,&QThread::finished,this,[this,result,reply] {
        setProperty("sessionBusyDiagnostics",false);
        setEnabled(true);
        display(*result);
        if (reply) reply(*result);
    });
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
    m_result->clear();
    m_open->setEnabled(false);
    if (!result["ok"].toBool()) {
        auto error = result["error"].toObject();
        m_status->setText(error["message"].toString() + "  " + error["code"].toString());
        return;
    }
    m_folder = data["folder"].toString();
    if (!data["path"].toString().isEmpty()) m_folder = QFileInfo(data["path"].toString()).absolutePath();
    m_open->setEnabled(!m_folder.isEmpty());
    for (const auto &entry : data["files"].toArray())
        m_result->appendPlainText(entry.toObject()["field"].toString() + "  " + QFileInfo(entry.toObject()["path"].toString()).fileName());
    for (const auto &entry : data["attachmentErrors"].toArray())
        m_result->appendPlainText(entry.toObject()["field"].toString() + "  " + entry.toObject()["message"].toString());
    const auto feedback = data.contains("feedback") ? data["feedback"].toObject() : data;
    const auto kind = feedback["source"] == "automatic" ? QStringLiteral("自动反馈包  ") : QStringLiteral("手动反馈包  ");
    m_result->appendPlainText(kind + feedback["path"].toString(feedback["message"].toString())
        + "  " + feedback["code"].toString());
    for (const auto &entry : feedback["candidates"].toArray()) {
        const auto row = entry.toObject();
        m_result->appendPlainText(QStringLiteral("%1  %2 字节").arg(row["time"].toString()).arg(qint64(row["bytes"].toDouble())));
    }
    m_status->setText(data["complete"].toBool(feedback.contains("path")) ? QStringLiteral("下载完成。") : QStringLiteral("请查看上方明细。"));
}
