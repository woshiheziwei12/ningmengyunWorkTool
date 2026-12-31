#include "Common/repairinputfileutils.h"
#include "importpackageuploadwidget.h"
#include "Common/globaldata.h"
#include "Common/importpackagehistory.h"
#include "Common/importpackageuploader.h"
#include "Common/LocalToolEndpoint.h"
#include "Common/importerhostselector.h"
#include "Common/logger.h"
#include "httprequesthelper.h"
#include "lemoncofighelper.h"

#include "Common/packageattachments.h"
#include <QTemporaryDir>
#include <QSaveFile>
#include <QUuid>
#include <QCheckBox>
#include <QLineEdit>
#include <QComboBox>
#include <QDir>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QMimeData>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPushButton>
#include <QSharedPointer>
#include <QTextEdit>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <QUuid>
#include <QVBoxLayout>

namespace
{
constexpr int LocalQueryTimeoutMs = 30000;

// Uses the protocol's two field casings and preserves explicit nulls.
QJsonValue readResultField(const QJsonObject &object, const char *upper, const char *lower)
{
    return object.contains(upper) ? object.value(upper) : object.value(lower);
}

QJsonObject importingRecordsResult(QNetworkReply *reply, const QString &environment, const QString &host)
{
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (reply->error() == QNetworkReply::OperationCanceledError)
        return LocalToolServer::error("read_timeout", QStringLiteral("查询处理中的账套超时，请重试。"));
    if (status && status != 200)
        return LocalToolServer::error("http_error", QStringLiteral("导账服务返回 HTTP %1。").arg(status));
    if (reply->error() != QNetworkReply::NoError)
        return LocalToolServer::error("connection_failed", reply->errorString());

    const auto object = QJsonDocument::fromJson(reply->readAll()).object();
    const auto data = readResultField(object, "Data", "data");
    const auto ids = data.toArray();
    if (!data.isArray() || readResultField(object, "Count", "count").toInt(-1) != ids.size())
        return LocalToolServer::error("invalid_response", QStringLiteral("导账服务返回的数量或 importId 列表无效。"));
    for (const auto &id : ids) {
        if (QUuid(id.toString()).isNull())
            return LocalToolServer::error("invalid_response", QStringLiteral("导账服务返回了无效的 importId。"));
    }
    return LocalToolServer::success({{"environment", environment}, {"importerAddress", host},
                                     {"count", ids.size()}, {"importIds", ids}});
}

// The service enum uses 0 for failed and 1 for successful, including partial imports.
QString importStatus(const QJsonValue &result)
{
    if (result.isNull() || result.isUndefined() || (result.isObject() && result.toObject().isEmpty()))
        return "running";
    if (!result.isObject()) return "unknown";
    const auto object = result.toObject();
    const auto errorList = readResultField(object, "ErrorMessage", "errorMessage");
    const auto errors = errorList.toArray();
    const auto flag = readResultField(object, "ImportResult", "importResult");
    bool fatal = false;
    bool needsAction = false;
    for (const auto &error : errors) {
        const auto item = error.toObject();
        const auto type = readResultField(item, "ErrorType", "errorType");
        fatal |= type.isDouble() && type.toInt(-1) == 0;
        const auto message = readResultField(item, "Message", "message").toString();
        needsAction |= message.contains(QStringLiteral("等待处理")) || message.contains(QStringLiteral("继续导入"))
            || message.contains(QStringLiteral("点击处理"));
    }
    if (flag == QJsonValue(0) || fatal) return "failed";
    if (needsAction) return "action_required";
    if ((!flag.isUndefined() && !flag.isNull() && flag != QJsonValue(1))
        || (!errorList.isUndefined() && !errorList.isNull() && !errorList.isArray())) return "unknown";
    const auto asId = readResultField(object, "AsId", "asId");
    if (flag != QJsonValue(1) && asId.toDouble() <= 0) return "unknown";
    return errors.isEmpty() ? QStringLiteral("succeeded") : QStringLiteral("partial");
}

bool isZipFile(const QString &filePath)
{
    const QFileInfo info(filePath);
    return info.isFile() && info.suffix().compare("zip", Qt::CaseInsensitive) == 0;
}

bool hasZipFile(const QMimeData *mimeData)
{
    if (!mimeData || !mimeData->hasUrls())
        return false;

    for (const QUrl &url : mimeData->urls())
    {
        if (url.isLocalFile() && isZipFile(url.toLocalFile()))
            return true;
    }
    return false;
}
}

ImportPackageUploadWidget::ImportPackageUploadWidget(GlobalData *globalData, QWidget *parent)
    : QWidget(parent),
      m_pGlobalData(globalData),
      m_pDropLabel(nullptr),
      m_pStatusLabel(nullptr),
      m_pImporterHostCombo(nullptr),
      m_pImportIdCombo(nullptr),
      m_pLogEdit(nullptr),
      m_pBtnBrowse(nullptr),
      m_pBtnQueryResult(nullptr),
      m_pBtnStopQuery(nullptr),
      m_pBtnBack(nullptr),
      m_requestId(0),
      m_querySerial(0),
      m_resultQueryRunning(false),
      m_pResultPollTimer(nullptr),
      m_pResultReply(nullptr)
{
    setAcceptDrops(true);
    setupUi();
    reloadImportHistory();
}

ImportPackageUploadWidget::~ImportPackageUploadWidget()
{
    if (m_pResultPollTimer)
        m_pResultPollTimer->stop();

    if (m_pResultReply)
    {
        disconnect(m_pResultReply, nullptr, this, nullptr);
        if (!m_pResultReply->isFinished())
            m_pResultReply->abort();
        m_pResultReply->deleteLater();
        m_pResultReply = nullptr;
    }
}

void ImportPackageUploadWidget::setupUi()
{
    QVBoxLayout *layout = new QVBoxLayout(this);
    layout->setContentsMargins(24, 20, 24, 20);
    layout->setSpacing(12);

    QHBoxLayout *titleLayout = new QHBoxLayout();
    QLabel *titleLabel = new QLabel(QStringLiteral("上传压缩包（专业版）"), this);
    titleLabel->setObjectName("labelPageTitle");
    titleLayout->addWidget(titleLabel);
    titleLayout->addStretch();

    m_pBtnBrowse = new QPushButton(QStringLiteral("选择压缩包"), this);
    m_pBtnBrowse->setObjectName("btnBrowseImportPackage");
    m_pBtnBrowse->setProperty("flatGreen", true);
    m_pBtnBrowse->setMaximumWidth(110);
    titleLayout->addWidget(m_pBtnBrowse);
    layout->addLayout(titleLayout);

    QHBoxLayout *hostLayout = new QHBoxLayout();
    hostLayout->setSpacing(8);
    QLabel *hostLabel = new QLabel(QStringLiteral("\u4e0a\u4f20/\u67e5\u8be2\u57df\u540d\uff1a"), this);
    m_pImporterHostCombo = new QComboBox(this);
    m_pImporterHostCombo->setObjectName("comboProfessionalImporterHost");
    m_pImporterHostCombo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

    populateProfessionalImporterHosts(m_pImporterHostCombo);

    hostLayout->addWidget(hostLabel);
    hostLayout->addWidget(m_pImporterHostCombo, 1);
    auto *queryImporting = new QPushButton(QStringLiteral("查询处理中的账套"), this);
    queryImporting->setObjectName("btnQueryImportingRecords");
    hostLayout->addWidget(queryImporting);
    connect(queryImporting, &QPushButton::clicked, this, [this, queryImporting]() {
        const QString host = selectedImporterApiHost();
        queryImporting->setEnabled(false);
        queryImporting->setText(QStringLiteral("查询中…"));
        queryImportingRecords(host, [this, queryImporting, host](const QJsonObject &response) {
            queryImporting->setEnabled(true);
            queryImporting->setText(QStringLiteral("查询处理中的账套"));
            const QString prefix = QStringLiteral("[%1] %2  ").arg(QTime::currentTime().toString("HH:mm:ss"), host);
            if (!response.value("ok").toBool()) {
                appendLog(prefix + QStringLiteral("查询失败：") + response.value("error").toObject().value("message").toString());
                return;
            }
            QStringList ids;
            for (const auto &id : response.value("data").toObject().value("importIds").toArray())
                ids.append(id.toString());
            appendLog(prefix + (ids.isEmpty() ? QStringLiteral("当前实例没有正在处理的账套。")
                : QStringLiteral("当前实例正在处理 %1 个账套（importId）\n%2").arg(ids.size()).arg(ids.join('\n'))));
        });
    });
    layout->addLayout(hostLayout);

    m_pDropLabel = new QLabel(QStringLiteral("将专业版账套数据 ZIP 压缩包拖入此处，系统会上传并返回导入任务 ID"), this);
    m_pDropLabel->setObjectName("labelRepairDropArea");
    m_pDropLabel->setAlignment(Qt::AlignCenter);
    m_pDropLabel->setMinimumHeight(90);
    m_pDropLabel->setFrameShape(QFrame::StyledPanel);
    layout->addWidget(m_pDropLabel);
    setupAttachments(layout, titleLayout);

    m_pStatusLabel = new QLabel(QStringLiteral("待上传"), this);
    m_pStatusLabel->setWordWrap(true);
    layout->addWidget(m_pStatusLabel);

    QHBoxLayout *queryLayout = new QHBoxLayout();
    queryLayout->setSpacing(8);
    QLabel *queryLabel = new QLabel(QStringLiteral("导入任务 ID："), this);
    m_pImportIdCombo = new QComboBox(this);
    m_pImportIdCombo->setEditable(true);
    m_pImportIdCombo->setInsertPolicy(QComboBox::NoInsert);
    m_pImportIdCombo->setMinimumWidth(360);
    m_pImportIdCombo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

    m_pBtnQueryResult = new QPushButton(QStringLiteral("查询结果"), this);
    m_pBtnQueryResult->setObjectName("btnQueryImportResult");
    m_pBtnQueryResult->setProperty("flatGreen", true);
    m_pBtnQueryResult->setMinimumHeight(32);
    m_pBtnQueryResult->setMaximumWidth(100);

    m_pBtnStopQuery = new QPushButton(QStringLiteral("停止查询"), this);
    m_pBtnStopQuery->setObjectName("btnStopImportResultQuery");
    m_pBtnStopQuery->setProperty("grayButton", true);
    m_pBtnStopQuery->setMinimumHeight(32);
    m_pBtnStopQuery->setMaximumWidth(100);
    m_pBtnStopQuery->setEnabled(false);

    queryLayout->addWidget(queryLabel);
    queryLayout->addWidget(m_pImportIdCombo, 1);
    queryLayout->addWidget(m_pBtnQueryResult);
    queryLayout->addWidget(m_pBtnStopQuery);
    auto *retry = new QPushButton(QStringLiteral("附件补传"), this);
    retry->setObjectName("btnRetryFromUpload");
    queryLayout->addWidget(retry);
    connect(retry, &QPushButton::clicked, this, [this] { emit retryRequested(selectedImportId()); });
    layout->addLayout(queryLayout);

    m_pLogEdit = new QTextEdit(this);
    m_pLogEdit->setObjectName("importPackageUploadLog");
    m_pLogEdit->setReadOnly(true);
    m_pLogEdit->setMinimumHeight(220);
    layout->addWidget(m_pLogEdit, 1);

    QHBoxLayout *btnLayout = new QHBoxLayout();
    m_pBtnBack = new QPushButton(QStringLiteral("返回"), this);
    m_pBtnBack->setObjectName("btnBackToMain");
    m_pBtnBack->setProperty("grayButton", true);
    m_pBtnBack->setMaximumWidth(100);
    m_pBtnBack->setMinimumHeight(36);
    btnLayout->addWidget(m_pBtnBack);
    btnLayout->addStretch();
    layout->addLayout(btnLayout);

    connect(m_pBtnBrowse, &QPushButton::clicked, this, &ImportPackageUploadWidget::onBrowseClicked);
    connect(m_pBtnQueryResult, &QPushButton::clicked, this, &ImportPackageUploadWidget::onQueryResultClicked);
    connect(m_pBtnStopQuery, &QPushButton::clicked, this, &ImportPackageUploadWidget::onStopQueryClicked);
    connect(m_pBtnBack, &QPushButton::clicked, this, &ImportPackageUploadWidget::onBackClicked);

    m_pResultPollTimer = new QTimer(this);
    m_pResultPollTimer->setInterval(10000);
    m_pResultPollTimer->setSingleShot(true);
    connect(m_pResultPollTimer, &QTimer::timeout, this, &ImportPackageUploadWidget::pollImportResult);
}

void ImportPackageUploadWidget::setupAttachments(QVBoxLayout *layout, QHBoxLayout *title)
{
    m_attachments = new QCheckBox(QStringLiteral("同时上传附件"), this);
    m_attachments->setObjectName("includePackageAttachments");
    title->insertWidget(title->count()-1, m_attachments);
    m_attachmentPanel = new QWidget(this);
    auto *row = new QHBoxLayout(m_attachmentPanel);
    row->setContentsMargins(0,0,0,0);
    row->addWidget(new QLabel(QStringLiteral("附件缓存"),this));
    m_cacheRoot = new QLineEdit(this);
    m_cacheRoot->setPlaceholderText(QStringLiteral("自动查找 AttachmentMigration，或手动选择目录"));
    row->addWidget(m_cacheRoot,1);
    auto *browse = new QPushButton(QStringLiteral("选目录"), this);
    auto *check = new QPushButton(QStringLiteral("预检查"), this);
    m_partial = new QCheckBox(QStringLiteral("允许缺件"), this);
    m_submitAttachments = new QPushButton(QStringLiteral("开始上传"), this);
    m_submitAttachments->setObjectName("submitPackageAttachments");
    m_submitAttachments->setProperty("flatGreen",true);
    m_submitAttachments->setEnabled(false);
    m_exportMissing = new QPushButton(QStringLiteral("导出缺失明细"),this);
    row->addWidget(browse);
    row->addWidget(check);
    row->addWidget(m_partial);
    row->addWidget(m_exportMissing);
    row->addWidget(m_submitAttachments);
    layout->addWidget(m_attachmentPanel);
    m_attachmentPanel->hide();
    m_partial->hide();
    m_exportMissing->hide();
    const QString original = m_pDropLabel->text();
    const auto reset = [this] {
        m_preview = {};
        m_partial->setChecked(false);
        m_partial->hide();
        m_exportMissing->hide();
        m_submitAttachments->setEnabled(false);
    };
    connect(m_attachments,&QCheckBox::toggled,this,[this,original,reset](bool enabled){
        reset();
        m_pendingZip.clear();
        m_cacheRoot->clear();
        m_attachmentPanel->setVisible(enabled);
        m_pDropLabel->setText(enabled ? QStringLiteral("拖入账套 ZIP 或点击“选择压缩包”进行本地预检查，确认后再上传") : original);
        m_pStatusLabel->setText(enabled ? QStringLiteral("等待选择账套 ZIP") : QStringLiteral("待上传"));
    });
    connect(m_cacheRoot,&QLineEdit::textChanged,this,[this,reset] {
        reset();
        m_pStatusLabel->setText(QStringLiteral("请重新预检查附件"));
    });
    connect(browse,&QPushButton::clicked,this,[this] {
        const auto root = QFileDialog::getExistingDirectory(this,QStringLiteral("选择 AttachmentMigration 目录"),m_cacheRoot->text());
        if (!root.isEmpty()) m_cacheRoot->setText(root);
    });
    connect(check,&QPushButton::clicked,this,[this] {
        if (m_pendingZip.isEmpty()) onBrowseClicked();
        else inspectAttachments(m_pendingZip,m_cacheRoot->text());
    });
    connect(m_partial,&QCheckBox::toggled,this,[this](bool enabled){
        m_submitAttachments->setEnabled(m_preview.value("available").toInt()>0 && (enabled || m_preview.value("complete").toBool()));
    });
    connect(m_exportMissing,&QPushButton::clicked,this,[this] {
        const auto path = QFileDialog::getSaveFileName(this,QStringLiteral("导出附件缺失明细"),"missing.json","JSON (*.json)");
        if (path.isEmpty()) return;
        QSaveFile file(path);
        const auto bytes = QJsonDocument(m_preview.value("missingItems").toArray()).toJson();
        if (!file.open(QIODevice::WriteOnly) || file.write(bytes)!=bytes.size() || !file.commit())
            QMessageBox::warning(this,QStringLiteral("导出失败"),file.errorString());
    });
    connect(m_submitAttachments,&QPushButton::clicked,this,[this] {
        if (m_preview.isEmpty() || m_pendingZip.isEmpty()) return;
        const QString prompt = QStringLiteral("%1 · 套餐 %2\n%3\n将提交账套及 %4 份附件，缺失 %5 份。\n确认上传？")
            .arg(lemoncofighelper::CurrentHttpEnvironment()).arg(m_pGlobalData->m_nServiceId)
            .arg(QFileInfo(m_pendingZip).fileName()).arg(m_preview.value("available").toInt()).arg(m_preview.value("missing").toInt());
        if (QMessageBox::question(this,QStringLiteral("确认上传"),prompt,QMessageBox::Yes|QMessageBox::No,QMessageBox::No)==QMessageBox::Yes)
            startUpload(m_pendingZip);
    });
}

void ImportPackageUploadWidget::inspectAttachments(const QString &zip,const QString &root,LocalToolServer::Reply reply)
{
    const QString folder = root.trimmed().isEmpty() ? PackageAttachments::beside(zip) : root;
    if (!reply) {
        m_pendingZip = zip;
        m_cacheRoot->setText(QDir::toNativeSeparators(folder));
        m_partial->setChecked(false);
        m_submitAttachments->setEnabled(false);
        m_exportMissing->hide();
        m_partial->hide();
        m_preview = {};
        m_pDropLabel->setTextFormat(Qt::PlainText);
        m_pDropLabel->setText(QFileInfo(zip).fileName()+QStringLiteral("\n仅在本机检查，尚未上传"));
    }
    setRunning(true,QStringLiteral("正在检查账套、附件归属和文件内容…"));
    auto result = QSharedPointer<QJsonObject>::create();
    auto *thread = QThread::create([result,zip,folder,reply] {
        *result = PackageAttachments::run({{"action","inspect"},{"root",folder},{"input",zip},{"all",!reply}});
    });
    connect(thread,&QThread::finished,this,[this,result,reply] {
        setRunning(false);
        const bool ok = result->value("ok").toBool();
        const auto data = result->value("summary").toObject();
        const auto error = result->value("error").toString();
        const QString message = ok ? QStringLiteral("预检查完成  ·  共 %1 份，可上传 %2 份，哈希复用 %3 份，缺失 %4 份%5")
            .arg(data.value("total").toInt()).arg(data.value("available").toInt()).arg(data.value("reused").toInt())
            .arg(data.value("missing").toInt()).arg(data.value("discovery")=="Complete"?QString():QStringLiteral("，原始采集未完成")) : error;
        m_pStatusLabel->setText(message);
        if (reply) {
            reply(ok ? LocalToolServer::success(data) : LocalToolServer::error("attachment_invalid",error));
            return;
        }
        m_preview = data;
        m_partial->setVisible(ok && !data.value("complete").toBool() && data.value("available").toInt()>0);
        m_exportMissing->setVisible(data.value("missing").toInt()>0);
        m_submitAttachments->setEnabled(ok && data.value("complete").toBool());
        QStringList lines{message};
        for (const auto &item : data.value("missingItems").toArray()) {
            if (lines.size()>30) break;
            lines.append(QStringLiteral("缺失  ")+item.toObject().value("name").toString());
        }
        m_pLogEdit->setPlainText(lines.join('\n'));
    });
    connect(thread,&QThread::finished,thread,&QObject::deleteLater);
    thread->start();
}

void ImportPackageUploadWidget::uploadAttachments(const ImportPackageUploadRequest &job, LocalToolServer::Reply reply)
{
    if (job.importerApiHost != primaryProfessionalImporterHost()) {
        const QString reason = QStringLiteral("附件上传需使用当前登录环境的专业版主地址，避免财务包和附件发送至不同环境。");
        if (reply) reply(LocalToolServer::error("importer_mismatch",reason));
        else QMessageBox::warning(this,QStringLiteral("请核对导账地址"),reason);
        return;
    }
    setRunning(true,QStringLiteral("正在核对原件并提交账套与附件，请勿重复上传…"));
    auto result=QSharedPointer<QJsonObject>::create();
    auto *thread=QThread::create([job,result] {
        QTemporaryDir temp;
        if (!temp.isValid()) { (*result)["error"]=QStringLiteral("无法创建临时目录");return; }
        ImportPackageUploadResult finance;
        const QJsonObject request{{"action","upload"},{"input",job.zipFilePath},{"root",job.attachmentRoot},
            {"environment",job.environment},{"service",job.serviceId},{"user",job.userId},{"auth",job.accessToken},
            {"importer",job.importerApiHost},{"partial",job.allowPartial},{"temp",temp.path()},{"expectedPlan",job.expectedPlan}};
        *result = PackageAttachments::run(request,[&](const QJsonObject &meta) {
            auto copy=job;
            copy.originalZip=job.zipFilePath;
            copy.zipFilePath=temp.filePath("financial.zip");
            copy.attachmentTaskId=meta.value("taskId").toString();
            copy.sourceAccount=meta.value("sourceAccount").toString();
            copy.sourceSoftware=meta.value("software").toString();
            if (QUuid(copy.attachmentTaskId).isNull() || copy.sourceAccount.isEmpty() || copy.sourceSoftware.toInt()<=0)
                return QJsonObject{{"rejected",true}};
            finance=ImportPackageUploader::upload(copy);
            return QJsonObject{{"importId",finance.ok ? finance.importId : QString()},
                               {"rejected",!finance.ok && !finance.acceptanceUnknown}};
        });
        if (finance.ok) {
            (*result)["importId"]=finance.importId;
            (*result)["historySaved"]=finance.historySaved;
        } else if (!finance.errorMessage.isEmpty()) {
            (*result)["error"]=finance.acceptanceUnknown ? QStringLiteral("财务受理未确认，请核对原任务后继续") : QStringLiteral("财务包提交失败，请核对当前环境及套餐");
        }
    });
    connect(thread,&QThread::finished,this,[this,result,job,reply] {
        setRunning(false);
        const auto id=result->value("importId").toString();
        const bool ok=result->value("ok").toBool() && !id.isEmpty();
        if (!id.isEmpty()) selectSuccessfulUpload(id);
        const QString message=ok ? QStringLiteral("财务包已受理，已收件 %1 份，最终结果请点击“查询结果”。").arg(result->value("received").toInt())
            : result->value("error").toString(QStringLiteral("附件提交中断，请核对原任务"));
        m_pStatusLabel->setText(message);
        m_pLogEdit->setPlainText(message + (id.isEmpty()?QString():QStringLiteral("\nimportId  ")+id));
        if (!reply && ok) { m_submitAttachments->setEnabled(false);m_preview={}; }
        if (reply) {
            result->remove("ok");
            (*result)["environment"]=job.environment;
            (*result)["importerAddress"]=job.importerApiHost;
            (*result)["status"]=ok?"accepted":"incomplete";
            reply(ok?LocalToolServer::success(*result):LocalToolServer::error("attachment_incomplete",message,*result));
        }
    });
    connect(thread,&QThread::finished,thread,&QObject::deleteLater);
    thread->start();
}

void ImportPackageUploadWidget::queryAttachments(const QString &taskId,QJsonObject financial,const QString &text)
{
    QUrl url;
    QString error;
    if (!lemoncofighelper::TryBuildUrl(m_currentQueryImporterApiHost,QStringLiteral("/api/attachment-migration/v1/results/query"),url,error)) {
        finishResultQuery(QStringLiteral("无法解析附件结果地址"),text);
        return;
    }
    QNetworkRequest request(url);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,QNetworkRequest::ManualRedirectPolicy);
    CHttpRequestHelper::configureSsl(request);
    request.setHeader(QNetworkRequest::ContentTypeHeader,"application/json");
    const auto cookie=m_pGlobalData->m_strNingMengCookie.toUtf8();
    request.setRawHeader("Authorization","Bearer "+cookie);
    request.setRawHeader("Cookie","ningmengcookie="+cookie);
    QJsonObject body{{"RequestId",QUuid::createUuid().toString(QUuid::WithoutBraces)},{"MachineId",QJsonValue::Null},
        {"Items",QJsonArray{QJsonObject{{"TaskId",taskId},{"RoundNo",QJsonValue::Null}}}}};
    auto *reply=CHttpRequestHelper::networkManager()->post(request,QJsonDocument(body).toJson(QJsonDocument::Compact));
    m_pResultReply=reply;
    connect(reply,&QNetworkReply::finished,reply,&QObject::deleteLater);
    connect(reply,&QNetworkReply::finished,this,[this,reply,taskId,financial,text]() mutable {
        if (m_pResultReply!=reply || !m_resultQueryRunning) return;
        m_pResultReply=nullptr;
        const auto envelope=QJsonDocument::fromJson(reply->readAll()).object();
        const auto rows=envelope.value("Data").toObject().value("Items").toArray();
        const auto row=rows.size()==1 ? rows.first().toObject() : QJsonObject{};
        const auto status=row.value("Status").toString();
        if (reply->error()!=QNetworkReply::NoError || envelope.value("Code")!="Ok" ||
            QUuid(row.value("TaskId").toString())!=QUuid(taskId) ||
            QUuid(row.value("ImportInfoId").toString())!=QUuid(m_currentQueryImportId) ||
            !QStringList{"Waiting","Migrating","Succeeded","Partial","Failed"}.contains(status)) {
            const auto message=QStringLiteral("财务结果已返回，附件结果未确认，请用原任务 ID 重查。");
            finishResultQuery(message,text,LocalToolServer::error("attachment_query_failed",message,financial));
            return;
        }
        const QString finance=financial.value("status").toString();
        financial["financialStatus"]=finance;
        financial["attachments"]=row;
        const bool pending = status=="Waiting" || status=="Migrating" || !row.value("ResultConfirmed").toBool();
        if (pending && !m_localQueryReply) {
            scheduleNextResultPoll(QStringLiteral("财务已返回，附件仍在处理，10 秒后重查"));
            return;
        }
        if (pending) { financial["status"]="running";financial["finished"]=false; }
        else if (status=="Failed") financial["status"]="failed";
        else if (finance=="succeeded" && (status=="Partial" || row.value("AccountingMode")!="Real")) financial["status"]="partial";
        const QString detail = QStringLiteral("附件 %1 · %2，收件 %3，完成 %4，失败 %5")
            .arg(status,row.value("AccountingMode").toString()).arg(row.value("ReceivedFileCount").toInt())
            .arg(row.value("CompletedFileCount").toInt()).arg(row.value("FailedFileCount").toInt());
        finishResultQuery(detail,text,LocalToolServer::success(financial));
    });
    QTimer::singleShot(15000,reply,[reply] { if (!reply->isFinished()) reply->abort(); });
}

void ImportPackageUploadWidget::setRunning(bool running, const QString &message)
{
    setProperty("sessionBusysetRunning", running);
    m_attachments->setEnabled(!running && !m_resultQueryRunning);
    m_attachmentPanel->setEnabled(m_attachments->isEnabled());
    m_pBtnBrowse->setEnabled(!running);
    m_pBtnQueryResult->setEnabled(!running && !m_resultQueryRunning);
    m_pBtnBack->setEnabled(!running);
    m_pImporterHostCombo->setEnabled(!running && !m_resultQueryRunning);
    setAcceptDrops(!running);
    if (!message.isEmpty())
        m_pStatusLabel->setText(message);
}

void ImportPackageUploadWidget::setQueryRunning(bool running, const QString &message)
{
    setProperty("sessionBusysetQueryRunning", running);
    m_resultQueryRunning = running;
    m_pBtnQueryResult->setEnabled(!running && !property("sessionBusysetRunning").toBool());
    m_pBtnStopQuery->setEnabled(running);
    m_pImportIdCombo->setEnabled(!running);
    m_attachments->setEnabled(!running && !property("sessionBusysetRunning").toBool());
    m_attachmentPanel->setEnabled(m_attachments->isEnabled());
    m_pImporterHostCombo->setEnabled(!running && m_pBtnBrowse->isEnabled());
    if (!message.isEmpty())
        m_pStatusLabel->setText(message);
}

void ImportPackageUploadWidget::handleLocalRequest(const QJsonObject &request, LocalToolServer::Reply reply)
{
    const auto failure = [&reply](const QString &code, const QString &message, const QJsonObject &details = {}) {
        reply(LocalToolServer::error(code, message, details));
    };
    if (request.value("protocolVersion") != QJsonValue(LocalToolEndpoint::ProtocolVersion)) {
        failure("unsupported_version", QStringLiteral("本机接口版本不匹配。"));
        return;
    }
    const QString action = request.value("action").toString();
    const bool inspect = action == "inspect";
    const bool upload = action == "upload" || inspect;
    const bool target = action == "target";
    if (!upload && !target && action != "status" && action != "importing") {
        failure("unsupported_action", QStringLiteral("本机导账接口支持 target、inspect、upload、status 和 importing。"));
        return;
    }
    QStringList allowed{"protocolVersion", "action", "environment"};
    if (inspect) allowed << "input" << "attachmentRoot";
    else if (upload) allowed << "attachmentRoot" << "allowPartialAttachments" << "input" << "asName" << "asId" << "zipFileName" << "expectedImporter";
    if (action == "status") allowed << "importId";
    if (action == "importing") allowed << "importerAddress";
    for (const auto &key : request.keys()) {
        if (!allowed.contains(key)) {
            failure("invalid_request", QStringLiteral("请求包含不支持的字段。"));
            return;
        }
    }
    const QString requested = request.value("environment").toString();
    if (requested != "Pro" && requested != "Dev2") {
        failure("invalid_environment", QStringLiteral("请明确选择正式环境 Pro 或测试环境 Dev2。"));
        return;
    }
    const QString active = lemoncofighelper::CurrentHttpEnvironment();
    if (requested != active) {
        failure("environment_mismatch", QStringLiteral("工作助手登录环境与命令指定的环境不一致，请切换到目标环境后重试。"),
                {{"requestedEnvironment", requested}, {"activeEnvironment", active}});
        return;
    }
    if (action == "importing") {
        const QString host = request.contains("importerAddress")
            ? request.value("importerAddress").toString() : primaryProfessionalImporterHost();
        if (host.isEmpty() || m_pImporterHostCombo->findData(host) < 0) {
            failure("invalid_request", QStringLiteral("请选择当前环境下可用的导账服务地址。"));
            return;
        }
        queryImportingRecords(host, std::move(reply));
        return;
    }
    if (target) {
        const QString importer = primaryProfessionalImporterHost();
        if (importer.isEmpty()) {
            failure("importer_unavailable", QStringLiteral("当前环境缺少专业版导账地址。"));
            return;
        }
        reply(LocalToolServer::success({{"environment", active}, {"importerAddress", importer}}));
        return;
    }
    if (!m_pGlobalData || !m_pGlobalData->m_bLogin || m_pGlobalData->m_nUserId <= 0
        || m_pGlobalData->m_nServiceId <= 0 || m_pGlobalData->m_strNingMengCookie.trimmed().isEmpty()) {
        failure("auth_required", QStringLiteral("请在工作助手登录所选环境并获取账号和套餐信息。"));
        return;
    }
    if (property("sessionBusysetRunning").toBool() || m_resultQueryRunning) {
        failure("busy", QStringLiteral("工作助手正在上传或查询导账包，请稍后重试。"));
        return;
    }
    if (upload) {
        const QFileInfo zip(request.value("input").toString());
        if (!zip.isAbsolute() || !isZipFile(zip.absoluteFilePath()) || !zip.isReadable()) {
            failure("file_error", QStringLiteral("请输入可读取的本机 ZIP 文件绝对路径。"));
            return;
        }
        const auto root = request.value("attachmentRoot").toString();
        if ((request.contains("attachmentRoot") && (root.trimmed().isEmpty() || !QDir::isAbsolutePath(root))) ||
            (request.contains("allowPartialAttachments") && (!request.value("allowPartialAttachments").isBool() || root.isEmpty()))) {
            failure("invalid_request",QStringLiteral("请指定本机附件缓存绝对路径。"));return;
        }
        if (inspect) { inspectAttachments(zip.absoluteFilePath(),root,std::move(reply));return; }
        ImportPackageUploadRequest job;
        job.attachmentRoot = root;
        job.allowPartial = request.value("allowPartialAttachments").toBool();
        job.zipFilePath = zip.absoluteFilePath();
        job.zipFileName = request.value("zipFileName").toString(zip.completeBaseName());
        if (job.zipFileName.trimmed().isEmpty() || job.zipFileName.contains('"') || job.zipFileName.contains('\r')
            || job.zipFileName.contains('\n') || job.zipFileName.contains(QChar('\0'))) {
            failure("invalid_request", QStringLiteral("上传文件名包含无效字符。"));
            return;
        }
        job.asName = request.value("asName").toString(zip.completeBaseName());
        job.asId = request.value("asId").toString();
        job.importerApiHost = primaryProfessionalImporterHost();
        if (job.importerApiHost.isEmpty()) {
            failure("importer_unavailable", QStringLiteral("当前环境缺少专业版导账地址。"));
            return;
        }
        if (request.contains("expectedImporter") && request.value("expectedImporter").toString() != job.importerApiHost) {
            failure("importer_mismatch", QStringLiteral("实际导账地址与提交前核对的地址不一致。"),
                {{"environment", active}, {"importerAddress", job.importerApiHost}});
            return;
        }
        job.environment = active;
        job.userId = m_pGlobalData->m_nUserId;
        job.serviceId = m_pGlobalData->m_nServiceId;
        job.accessToken = job.ningMengCookie = m_pGlobalData->m_strNingMengCookie;
        beginUpload(job, std::move(reply));
        return;
    }
    const QString importId = request.value("importId").toString().trimmed();
    if (importId.isEmpty() || importId.size() > 200) {
        failure("invalid_import_id", QStringLiteral("请输入有效的导入任务 ID。"));
        return;
    }
    const auto task = ImportPackageHistory::scopedTask(importId, active, m_pGlobalData->m_nUserId, m_pGlobalData->m_nServiceId);
    if (task.isEmpty()) {
        failure("import_not_found", QStringLiteral("当前环境、账号和套餐的导入记录中没有此任务。"), {{"importId", importId}});
        return;
    }
    const QString host = task.value("importerApiHost").toString();
    if (host.isEmpty() || m_pImporterHostCombo->findData(host) < 0) {
        failure("importer_unavailable", QStringLiteral("提交时的导账地址在当前环境不可用。"), {{"importId", importId}});
        return;
    }
    startResultQuery(importId, host, std::move(reply));
}

void ImportPackageUploadWidget::queryImportingRecords(const QString &host, LocalToolServer::Reply complete)
{
    QUrl url;
    QString reason;
    if (!lemoncofighelper::TryBuildUrl(host, QStringLiteral("/api/accimport/GetImportingRecords"), url, reason)) {
        complete(LocalToolServer::error("importer_unavailable", QStringLiteral("导账服务地址无效。")));
        return;
    }
    QNetworkRequest request(url);
    request.setRawHeader("Accept", "application/json");
    request.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
    const QString environment = lemoncofighelper::CurrentHttpEnvironment();
    auto *reply = CHttpRequestHelper::networkManager()->get(request);
    connect(reply, &QNetworkReply::finished, reply, &QObject::deleteLater);
    connect(reply, &QNetworkReply::finished, this, [reply, host, environment, complete]() {
        complete(importingRecordsResult(reply, environment, host));
    });
    QTimer::singleShot(LocalQueryTimeoutMs, reply, [reply]() {
        if (!reply->isFinished()) reply->abort();
    });
}

void ImportPackageUploadWidget::startUpload(const QString &zipPath)
{
    if (zipPath.isEmpty() || property("sessionBusysetRunning").toBool())
        return;

    if (!isZipFile(zipPath))
    {
        AppLogger::warning(QStringLiteral("上传压缩包选择了不支持的文件 path=%1").arg(QDir::toNativeSeparators(zipPath)));
        QMessageBox::warning(this, QStringLiteral("提示"), QStringLiteral("请选择 ZIP 压缩包"));
        return;
    }

    QString accessToken;
    if (m_pGlobalData)
        accessToken = m_pGlobalData->m_strNingMengCookie;

    if (accessToken.isEmpty())
    {
        QMessageBox::warning(this, QStringLiteral("提示"), QStringLiteral("请先登录后再上传压缩包"));
        return;
    }

    const int currentServiceId = m_pGlobalData ? m_pGlobalData->m_nServiceId : 0;
    if (currentServiceId <= 0)
    {
        QMessageBox::warning(this, QStringLiteral("\u63d0\u793a"),
            QStringLiteral("\u672a\u83b7\u53d6\u5230\u5f53\u524d\u767b\u5f55\u670d\u52a1\u7f16\u53f7\uff0c\u8bf7\u91cd\u65b0\u767b\u5f55\u540e\u518d\u4e0a\u4f20\u538b\u7f29\u5305"));
        return;
    }

    const QFileInfo fileInfo(zipPath);
    ImportPackageUploadRequest uploadRequest;
    uploadRequest.asName = fileInfo.completeBaseName();
    uploadRequest.zipFilePath = fileInfo.absoluteFilePath();
    uploadRequest.zipFileName = fileInfo.completeBaseName();
    uploadRequest.accessToken = accessToken;
    uploadRequest.ningMengCookie = accessToken;
    uploadRequest.importerApiHost = selectedImporterApiHost();
    uploadRequest.environment = lemoncofighelper::CurrentHttpEnvironment();
    uploadRequest.userId = m_pGlobalData->m_nUserId;
    uploadRequest.serviceId = currentServiceId;
    uploadRequest.rewriteProServiceId = true;
    uploadRequest.serviceType = ImportPackageServiceType::Professional;
    if (m_attachments->isChecked()) {
        if (m_preview.isEmpty() || m_resultQueryRunning || m_cacheRoot->text().trimmed().isEmpty()) return;
        uploadRequest.attachmentRoot=m_cacheRoot->text();
        uploadRequest.allowPartial=m_partial->isChecked();
        uploadRequest.expectedPlan=m_preview.value("plan").toString();
    }
    beginUpload(uploadRequest);
}

void ImportPackageUploadWidget::beginUpload(const ImportPackageUploadRequest &uploadRequest, LocalToolServer::Reply reply)
{
    if (!uploadRequest.attachmentRoot.isEmpty()) {
        uploadAttachments(uploadRequest,std::move(reply));
        return;
    }
    const int requestId = ++m_requestId;
    setRunning(true, QStringLiteral("正在后台上传压缩包..."));
    AppLogger::operation(QStringLiteral("后台上传压缩包任务启动 requestId=%1 path=%2")
        .arg(requestId)
        .arg(QDir::toNativeSeparators(uploadRequest.zipFilePath)));

    m_pLogEdit->setPlainText(QStringLiteral("\u6b63\u5728\u4e0a\u4f20\uff1a") + QDir::toNativeSeparators(uploadRequest.zipFilePath)
        + QStringLiteral("\nProServiceId\uff1a") + QString::number(uploadRequest.serviceId));

    QSharedPointer<ImportPackageUploadResult> result(new ImportPackageUploadResult);
    QThread *thread = QThread::create([result, uploadRequest]() {
        *result = ImportPackageUploader::upload(uploadRequest);
    });

    connect(thread, &QThread::finished, this, [this, result, requestId, uploadRequest, reply]() {
        if (requestId != m_requestId)
            return;

        setRunning(false);
        if (!result->ok)
        {
            AppLogger::error(QStringLiteral("专业版压缩包上传失败 requestId=%1 error=%2")
                .arg(requestId)
                .arg(result->errorMessage));
            m_pStatusLabel->setText(QStringLiteral("上传失败：") + result->errorMessage);
            m_pLogEdit->setPlainText(result->logs.join("\n") + "\n" + result->errorMessage);
            if (reply) {
                const QString code = result->acceptanceUnknown ? "upload_state_unknown"
                    : ((result->httpStatus == 401 || result->httpStatus == 403) ? "auth_required" : "upload_failed");
                const QString message = result->acceptanceUnknown
                    ? QStringLiteral("上传受理状态未确认，请先核对导入记录，再决定是否重新上传。") : result->errorMessage;
                reply(LocalToolServer::error(code, message, {{"httpStatus", result->httpStatus},
                    {"apiCode", result->responseCode}, {"environment", uploadRequest.environment}}));
            } else {
                QMessageBox::warning(this, QStringLiteral("上传失败"), result->errorMessage);
            }
            return;
        }

        selectSuccessfulUpload(result->importId);
        m_pStatusLabel->setText(QStringLiteral("上传成功，importId：") + result->importId);
        m_pLogEdit->setPlainText(result->logs.join("\n"));
        if (reply) {
            reply(LocalToolServer::success({{"input", QDir::toNativeSeparators(uploadRequest.zipFilePath)},
                {"environment", uploadRequest.environment}, {"importerAddress", uploadRequest.importerApiHost},
                {"importId", result->importId}, {"status", "accepted"},
                {"fileSize", double(result->fileSize)}, {"httpStatus", result->httpStatus},
                {"apiCode", result->responseCode}, {"historySaved", result->historySaved}}));
        } else {
            QMessageBox::information(this, QStringLiteral("上传成功"),
                QStringLiteral("压缩包已上传，导入任务 ID：\n") + result->importId);
        }
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void ImportPackageUploadWidget::onBrowseClicked()
{
    AppLogger::operation(QStringLiteral("选择上传压缩包"));
    const QString filePath = QFileDialog::getOpenFileName(this,
        QStringLiteral("选择 ZIP 压缩包"),
        QString(),
        QStringLiteral("ZIP 压缩包 (*.zip)"));

    if (!filePath.isEmpty()) {
        if (m_attachments->isChecked()) inspectAttachments(filePath,m_cacheRoot->text());
        else startUpload(filePath);
    }
}

void ImportPackageUploadWidget::onBackClicked()
{
    AppLogger::operation(QStringLiteral("上传压缩包返回主界面"));
    emit backToMain();
}

void ImportPackageUploadWidget::onQueryResultClicked()
{
    if (property("sessionBusysetRunning").toBool() || m_resultQueryRunning) return;
    const QString importId = selectedImportId();
    if (importId.isEmpty())
    {
        QMessageBox::warning(this, QStringLiteral("提示"), QStringLiteral("请选择或输入导入任务 ID"));
        return;
    }

    if (!m_pGlobalData)
    {
        QMessageBox::warning(this, QStringLiteral("提示"), QStringLiteral("登录信息为空，请重新登录后再查询"));
        return;
    }

    const QString ningMengCookieToken = m_pGlobalData->m_strNingMengCookie.trimmed();
    const QString jwtToken = m_pGlobalData->m_userToken.m_strAccessToken.trimmed();
    if (ningMengCookieToken.isEmpty() && jwtToken.isEmpty())
    {
        QMessageBox::warning(this, QStringLiteral("提示"), QStringLiteral("请先登录后再查询导账结果"));
        return;
    }

    const auto task = ImportPackageHistory::scopedTask(importId, lemoncofighelper::CurrentHttpEnvironment(),
        m_pGlobalData->m_nUserId, m_pGlobalData->m_nServiceId);
    const QString submittedHost = task.value("importerApiHost").toString();
    if (m_pImportIdCombo->currentIndex() >= 0
        && m_pImportIdCombo->currentText() == m_pImportIdCombo->itemText(m_pImportIdCombo->currentIndex())
        && task.isEmpty()) {
        reloadImportHistory();
        QMessageBox::warning(this, QStringLiteral("提示"), QStringLiteral("所选任务不属于当前环境、账号和套餐，请重新选择。"));
        return;
    }
    if (!submittedHost.isEmpty() && m_pImporterHostCombo->findData(submittedHost) < 0) {
        QMessageBox::warning(this, QStringLiteral("提示"), QStringLiteral("提交时的导账地址在当前环境不可用。"));
        return;
    }
    startResultQuery(importId, submittedHost.isEmpty() ? selectedImporterApiHost() : submittedHost);
}

void ImportPackageUploadWidget::startResultQuery(const QString &importId, const QString &host, LocalToolServer::Reply reply)
{
    if (m_pResultPollTimer)
        m_pResultPollTimer->stop();
    if (m_pResultReply)
    {
        disconnect(m_pResultReply, nullptr, this, nullptr);
        if (!m_pResultReply->isFinished())
            m_pResultReply->abort();
        m_pResultReply->deleteLater();
        m_pResultReply = nullptr;
    }

    m_currentQueryImportId = importId;
    m_currentQueryImporterApiHost = host;
    m_localQueryReply = std::move(reply);
    setQueryRunning(true, QStringLiteral("正在查询导账结果：") + importId);
    appendLog(QStringLiteral("开始查询导账结果 importId=%1").arg(importId));
    pollImportResult();
}

void ImportPackageUploadWidget::onStopQueryClicked()
{
    ++m_querySerial;
    if (m_pResultPollTimer)
        m_pResultPollTimer->stop();
    if (m_pResultReply)
    {
        disconnect(m_pResultReply, nullptr, this, nullptr);
        if (!m_pResultReply->isFinished())
            m_pResultReply->abort();
        m_pResultReply->deleteLater();
        m_pResultReply = nullptr;
    }
    finishResultQuery(QStringLiteral("已停止查询导账结果"), {},
        LocalToolServer::error("query_cancelled", QStringLiteral("已停止查询导账结果。")));
}

void ImportPackageUploadWidget::pollImportResult()
{
    if (!m_resultQueryRunning || m_currentQueryImportId.isEmpty() || m_pResultReply)
        return;

    QString errorMessage;
    const QString url = buildImportResultUrl(&errorMessage);
    if (url.isEmpty())
    {
        finishResultQuery(QStringLiteral("查询地址无效：") + errorMessage);
        return;
    }

    QJsonArray importIdsArray;
    importIdsArray.append(m_currentQueryImportId);
    const QByteArray postData = QJsonDocument(importIdsArray).toJson(QJsonDocument::Compact);

    QNetworkRequest request;
    request.setUrl(QUrl(url));
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    CHttpRequestHelper::configureSsl(request);
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    request.setHeader(QNetworkRequest::UserAgentHeader, "lemonClient");

    if (m_pGlobalData)
    {
        QString bearerToken = m_pGlobalData->m_strNingMengCookie.trimmed();
        if (bearerToken.isEmpty())
            bearerToken = m_pGlobalData->m_userToken.m_strAccessToken.trimmed();
        if (!bearerToken.isEmpty())
            request.setRawHeader("Authorization", (QStringLiteral("Bearer ") + bearerToken).toUtf8());

        QString cookie;
        if (!m_pGlobalData->m_strNingMengCookie.trimmed().isEmpty())
            cookie = QStringLiteral("ningmengcookie=") + m_pGlobalData->m_strNingMengCookie.trimmed();
        if (m_pGlobalData->m_nServiceId > 0)
        {
            if (!cookie.isEmpty())
                cookie += QStringLiteral("; ");
            cookie += QStringLiteral("service-id=") + QString::number(m_pGlobalData->m_nServiceId);
        }
        if (!cookie.isEmpty())
            request.setRawHeader("Cookie", cookie.toUtf8());
    }

    const int querySerial = ++m_querySerial;
    AppLogger::operation(QStringLiteral("查询导账结果 importId=%1 url=%2").arg(m_currentQueryImportId, url));
    m_pResultReply = CHttpRequestHelper::networkManager()->post(request, postData);
    CHttpRequestHelper::handleSslErrors(m_pResultReply);
    QNetworkReply *reply = m_pResultReply;
    connect(reply, &QNetworkReply::finished, this, [this, reply, querySerial]() {
        onResultReplyFinished(reply, querySerial);
    });
    if (m_localQueryReply) {
        QTimer::singleShot(LocalQueryTimeoutMs, reply, [reply]() {
            if (reply->isFinished()) return;
            reply->setProperty("localQueryTimedOut", true);
            reply->abort();
        });
    }
}

void ImportPackageUploadWidget::loadImportHistory()
{
    m_importHistory.clear();
    if (!m_pGlobalData) return;
    const auto array = ImportPackageHistory::scopedTasks(lemoncofighelper::CurrentHttpEnvironment(),
        m_pGlobalData->m_nUserId, m_pGlobalData->m_nServiceId);
    for (const QJsonValue &value : array)
    {
        const QJsonObject object = value.toObject();
        ImportHistoryRecord record;
        record.importId = object.value(QStringLiteral("importId")).toString().trimmed();
        record.uploadTime = QDateTime::fromString(object.value(QStringLiteral("uploadTime")).toString(), Qt::ISODate);
        if (!record.uploadTime.isValid())
            record.uploadTime = QDateTime::fromString(object.value(QStringLiteral("uploadTime")).toString(), QStringLiteral("yyyy-MM-dd HH:mm:ss"));
        record.fileName = object.value(QStringLiteral("fileName")).toString();
        m_importHistory.append(record);
    }
}

void ImportPackageUploadWidget::refreshImportHistoryCombo()
{
    if (!m_pImportIdCombo)
        return;

    const int previousIndex = m_pImportIdCombo->currentIndex();
    const QString currentImportId = selectedImportId();
    const bool wasTyped = previousIndex < 0
        || m_pImportIdCombo->currentText() != m_pImportIdCombo->itemText(previousIndex);
    m_pImportIdCombo->blockSignals(true);
    m_pImportIdCombo->clear();

    for (const ImportHistoryRecord &record : m_importHistory)
    {
        QString uploadTimeText = record.uploadTime.isValid()
            ? record.uploadTime.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"))
            : QStringLiteral("未知时间");
        QString itemText = QStringLiteral("%1 | %2").arg(record.importId, uploadTimeText);
        if (!record.fileName.trimmed().isEmpty())
            itemText += QStringLiteral(" | ") + record.fileName.trimmed();
        m_pImportIdCombo->addItem(itemText, record.importId);
    }

    const int index = m_pImportIdCombo->findData(currentImportId);
    if (index >= 0)
        m_pImportIdCombo->setCurrentIndex(index);
    else if (wasTyped && !currentImportId.isEmpty())
        m_pImportIdCombo->setEditText(currentImportId);
    else if (m_pImportIdCombo->count() > 0)
        m_pImportIdCombo->setCurrentIndex(0);

    m_pImportIdCombo->blockSignals(false);
}

void ImportPackageUploadWidget::selectSuccessfulUpload(const QString &importId)
{
    const QString trimmedImportId = importId.trimmed();
    if (trimmedImportId.isEmpty())
        return;

    reloadImportHistory();

    const int index = m_pImportIdCombo->findData(trimmedImportId);
    if (index >= 0)
        m_pImportIdCombo->setCurrentIndex(index);
}

void ImportPackageUploadWidget::reloadImportHistory()
{
    ImportPackageHistory::migrateCurrentApplicationHistory();
    loadImportHistory();
    refreshImportHistoryCombo();
}

QString ImportPackageUploadWidget::selectedImportId() const
{
    if (!m_pImportIdCombo)
        return QString();

    const int currentIndex = m_pImportIdCombo->currentIndex();
    if (currentIndex >= 0)
    {
        const QString dataImportId = m_pImportIdCombo->itemData(currentIndex).toString().trimmed();
        if (!dataImportId.isEmpty() && m_pImportIdCombo->currentText() == m_pImportIdCombo->itemText(currentIndex))
            return dataImportId;
    }

    QString text = m_pImportIdCombo->currentText().trimmed();
    const int splitterIndex = text.indexOf(QStringLiteral("|"));
    if (splitterIndex > 0)
        text = text.left(splitterIndex).trimmed();
    return text;
}

QString ImportPackageUploadWidget::selectedImporterApiHost() const
{
    if (!m_pImporterHostCombo)
        return QString();
    return m_pImporterHostCombo->currentData().toString().trimmed();
}

QString ImportPackageUploadWidget::buildImportResultUrl(QString *errorMessage) const
{
    const QString importerApiHost = m_currentQueryImporterApiHost.isEmpty()
        ? selectedImporterApiHost()
        : m_currentQueryImporterApiHost;

    QUrl queryUrl;
    QString reason;
    if (!lemoncofighelper::TryBuildUrl(importerApiHost, lemoncofighelper::kGetImportResultV2Path, queryUrl, reason))
    {
        if (errorMessage)
            *errorMessage = reason + QStringLiteral(" ") + QUrl(importerApiHost).toDisplayString();
        return QString();
    }

    return queryUrl.toDisplayString();
}

void ImportPackageUploadWidget::onResultReplyFinished(QNetworkReply *reply, int querySerial)
{
    if (!reply || reply != m_pResultReply)
        return;

    m_pResultReply = nullptr;
    const int statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QNetworkReply::NetworkError networkError = reply->error();
    const bool timedOut = reply->property("localQueryTimedOut").toBool();
    const QString networkErrorText = reply->errorString();
    const QByteArray body = reply->readAll();
    reply->deleteLater();

    if (querySerial != m_querySerial || !m_resultQueryRunning)
        return;

    if (timedOut) {
        const auto message = QStringLiteral("查询导账结果超时，请用原任务 ID 重试。");
        finishResultQuery(message, {}, LocalToolServer::error("read_timeout", message));
        return;
    }
    if (networkError != QNetworkReply::NoError)
    {
        if (networkError == QNetworkReply::AuthenticationRequiredError || statusCode == 401 || statusCode == 403)
        {
            const auto message = QStringLiteral("查询导账结果认证失败，请重新登录后再试。");
            finishResultQuery(message, {}, LocalToolServer::error("auth_required", message));
            return;
        }
        finishResultQuery(QStringLiteral("查询导账结果网络错误：") + networkErrorText);
        return;
    }

    if (statusCode != 200)
    {
        finishResultQuery(QStringLiteral("查询导账结果接口返回 HTTP %1：%2")
            .arg(statusCode)
            .arg(QString::fromUtf8(body).left(500)));
        return;
    }

    handleImportResultResponse(m_currentQueryImportId, body);
}

void ImportPackageUploadWidget::handleImportResultResponse(const QString &importId, const QByteArray &body)
{
    QJsonParseError jsonError;
    const QJsonDocument document = QJsonDocument::fromJson(body, &jsonError);
    if (jsonError.error != QJsonParseError::NoError || !document.isObject())
    {
        finishResultQuery(QStringLiteral("解析导账结果接口返回失败：") + jsonError.errorString());
        return;
    }

    const QJsonObject rootObject = document.object();
    const int code = readResultField(rootObject, "Code", "code").toInt(-1);
    const QString message = readResultField(rootObject, "Message", "message").toString();
    if (code != 0)
    {
        finishResultQuery(message.isEmpty()
            ? QStringLiteral("查询导账结果失败，Code=%1").arg(code)
            : message);
        return;
    }

    const QJsonValue rootData = readResultField(rootObject, "Data", "data");
    QJsonValue resultValue = rootData;
    if (rootData.isArray())
    {
        const QJsonArray resultArray = rootData.toArray();
        resultValue = QJsonValue();
        for (const QJsonValue &item : resultArray)
        {
            if (!item.isObject())
                continue;
            const QJsonObject itemObject = item.toObject();
            if (readResultField(itemObject, "Id", "id").toString() == importId)
            {
                resultValue = readResultField(itemObject, "Data", "data");
                break;
            }
        }
    }
    else if (rootData.isObject()) {
        const auto item = rootData.toObject();
        const QString explicitId = readResultField(item, "Id", "id").toString();
        if (!explicitId.isEmpty() && explicitId != importId) resultValue = QJsonValue();
        else if (item.contains("Data") || item.contains("data")) resultValue = readResultField(item, "Data", "data");
    }
    const QString status = importStatus(resultValue);
    const QJsonObject result{{"environment", lemoncofighelper::CurrentHttpEnvironment()}, {"importId", importId},
        {"status", status}, {"finished", status != "running"}, {"result", status == "running" ? QJsonValue() : resultValue}};
    if (status == "running") {
        if (m_localQueryReply)
            finishResultQuery(QStringLiteral("导账结果尚未返回。"), {}, LocalToolServer::success(result));
        else
            scheduleNextResultPoll(QStringLiteral("导账结果尚未返回，10 秒后自动重试"));
        return;
    }

    QString resultText;
    if (resultValue.isObject())
    {
        resultText = QString::fromUtf8(QJsonDocument(resultValue.toObject()).toJson(QJsonDocument::Indented));
    }
    else if (resultValue.isArray())
    {
        resultText = QString::fromUtf8(QJsonDocument(resultValue.toArray()).toJson(QJsonDocument::Indented));
    }
    else if (resultValue.isString())
    {
        resultText = resultValue.toString();
    }
    else if (resultValue.isBool())
    {
        resultText = resultValue.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    }
    else if (resultValue.isDouble())
    {
        resultText = QString::number(resultValue.toDouble(), 'g', 15);
    }
    else
    {
        resultText = QString::fromUtf8(body);
    }

    const auto task = m_pGlobalData ? ImportPackageHistory::scopedTask(importId,lemoncofighelper::CurrentHttpEnvironment(),
        m_pGlobalData->m_nUserId,m_pGlobalData->m_nServiceId) : QJsonObject{};
    if (!task.value("attachmentTaskId").toString().isEmpty() && (status=="succeeded" || status=="partial")) {
        queryAttachments(task.value("attachmentTaskId").toString(),result,resultText);
        return;
    }
    finishResultQuery(QStringLiteral("导账结果已返回：") + importId, resultText, LocalToolServer::success(result));
}

void ImportPackageUploadWidget::scheduleNextResultPoll(const QString &message)
{
    if (!m_resultQueryRunning)
        return;

    m_pStatusLabel->setText(message);
    appendLog(QStringLiteral("%1 importId=%2").arg(message, m_currentQueryImportId));
    if (m_pResultPollTimer)
        m_pResultPollTimer->start();
}

void ImportPackageUploadWidget::finishResultQuery(const QString &message, const QString &resultText, const QJsonObject &response)
{
    if (m_pResultPollTimer)
        m_pResultPollTimer->stop();

    setQueryRunning(false, message);
    appendLog(message);
    if (!resultText.trimmed().isEmpty())
    {
        appendLog(QStringLiteral("导账结果详情："));
        appendLog(resultText.trimmed());
    }
    auto reply = std::move(m_localQueryReply);
    m_localQueryReply = {};
    if (reply) reply(response.isEmpty() ? LocalToolServer::error("query_failed", message) : response);
}

void ImportPackageUploadWidget::appendLog(const QString &message)
{
    if (!m_pLogEdit)
        return;

    if (m_pLogEdit->toPlainText().trimmed().isEmpty())
        m_pLogEdit->setPlainText(message);
    else
        m_pLogEdit->append(message);
}

void ImportPackageUploadWidget::dragEnterEvent(QDragEnterEvent *event)
{
    if (hasZipFile(event->mimeData()))
        event->acceptProposedAction();
    else
        event->ignore();
}

void ImportPackageUploadWidget::dragMoveEvent(QDragMoveEvent *event)
{
    if (hasZipFile(event->mimeData()))
        event->acceptProposedAction();
    else
        event->ignore();
}

void ImportPackageUploadWidget::dropEvent(QDropEvent *event)
{
    if (!event->possibleActions().testFlag(Qt::CopyAction))
    {
        event->ignore();
        return;
    }
    if (!hasZipFile(event->mimeData()))
    {
        event->ignore();
        return;
    }

    for (const QUrl &url : event->mimeData()->urls())
    {
        if (url.isLocalFile() && isZipFile(url.toLocalFile()))
        {
            const QString inputPath = RepairInputFileUtils::copyDroppedFile(url.toLocalFile(), this);
            if (inputPath.isEmpty())
            {
                event->ignore();
                return;
            }
            event->setDropAction(Qt::CopyAction);
            event->accept();
            AppLogger::operation(QStringLiteral("拖入上传压缩包 path=%1").arg(QDir::toNativeSeparators(url.toLocalFile())));
            if (m_attachments->isChecked()) {
                const auto root=m_cacheRoot->text().isEmpty()?PackageAttachments::beside(url.toLocalFile()):m_cacheRoot->text();
                inspectAttachments(inputPath,root);
            } else startUpload(inputPath);
            return;
        }
    }

    event->ignore();
}
