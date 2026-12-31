#include "Common/SqlServerCredentials.h"
#include "Common/RestorePreferences.h"
#include "Common/SqlRestoreRouting.h"
#include "U8RestoreWidget.h"
#include "Common/repairinputfileutils.h"
#include "Common/SqlTargetSelector.h"
#include "Common/repairpathsettings.h"
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QShowEvent>
#include <QStyledItemDelegate>
#include <QTableWidget>
#include <QThread>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>
#include <exception>

struct U8RestoreWidget::RestoreRequest
{
    T3SqlConnection options;
    T3BackupAnalysis analysis;
    QVector<T3RestoreSelection> selected;
    QString data, logs;
};

static bool confirmU8Cleanup(QWidget* parent, const DatabaseCleaner::Catalog& catalog, int restoreCount)
{
    QDialog dialog(parent);
    dialog.setWindowTitle(QStringLiteral("清空当前实例并恢复 U8 备份？"));
    dialog.setMinimumWidth(490);
    auto* layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(20, 18, 20, 18);
    layout->setSpacing(12);
    auto* title = new QLabel(QStringLiteral("将永久删除当前实例的全部 %1 个非系统数据库及快照")
        .arg(catalog.databases.size()), &dialog);
    title->setProperty("state", "error");
    title->setStyleSheet("font-weight: bold; font-size: 15px;");
    title->setWordWrap(true);
    layout->addWidget(title);
    auto* reason = new QLabel(QStringLiteral(
        "UFSystem 控制表与 U8 不兼容，尚未恢复目标库。\n"
        "是否清空 %1（%2），再恢复所选的 %3 个数据库？")
        .arg(catalog.server, catalog.localInstance).arg(restoreCount), &dialog);
    reason->setTextFormat(Qt::PlainText);
    reason->setWordWrap(true);
    layout->addWidget(reason);
    QStringList names;
    for (const auto& db : catalog.databases)
        names << (db.sourceId ? QStringLiteral("【快照】") : QStringLiteral("【数据库】")) + db.name;
    auto* list = new QPlainTextEdit(names.join('\n'), &dialog);
    list->setReadOnly(true);
    list->setAcceptDrops(false);
    list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    list->setMinimumHeight(100);
    list->setMaximumHeight(qBound(100, 30 + names.size() * list->fontMetrics().lineSpacing(), 220));
    layout->addWidget(list);
    auto* warning = new QLabel(QStringLiteral("与本账套无关的数据库也会删除。清空时会断开连接并回滚未提交的事务。"
        "即使随后恢复失败，删除也无法撤销。"), &dialog);
    warning->setWordWrap(true);
    layout->addWidget(warning);
    auto* buttons = new QDialogButtonBox(&dialog);
    auto* clear = new QPushButton(QStringLiteral("确认清空并恢复"), buttons);
    clear->setProperty("dangerButton", true);
    clear->setAutoDefault(false);
    buttons->addButton(clear, QDialogButtonBox::DestructiveRole);
    auto* cancel = buttons->addButton(QStringLiteral("取消"), QDialogButtonBox::RejectRole);
    cancel->setDefault(true);
    cancel->setFocus();
    layout->addWidget(buttons);
    dialog.resize(510, layout->minimumSize().height() + list->maximumHeight() - list->minimumHeight() + 32);
    QObject::connect(cancel, &QPushButton::clicked, &dialog, &QDialog::reject);
    QObject::connect(clear, &QPushButton::clicked, &dialog, &QDialog::accept);
    return dialog.exec() == QDialog::Accepted;
}

static bool clearU8Instance(DatabaseCleaner::Session& session, const DatabaseCleaner::Catalog& confirmed,
    const U8BackupRestorer::Cancel& cancel, const U8BackupRestorer::Progress& progress, QString* error)
{
    progress(QStringLiteral("正在核对并清空已确认的实例 %1…").arg(confirmed.server));
    const auto removed = DatabaseCleaner::removeSelected(session, confirmed, cancel, [&](const DatabaseCleaner::ItemResult& item) {
        progress(item.success ? QStringLiteral("已删除 %1").arg(item.name)
            : QStringLiteral("删除 %1 失败，%2").arg(item.name, item.error));
    }, DatabaseCleaner::Scope::EntireLocalInstance);
    const int deleted = std::count_if(removed.items.cbegin(), removed.items.cend(),
        [](const DatabaseCleaner::ItemResult& item) { return item.success; });
    if (!removed.stopped && !cancel() && removed.error.isEmpty() && removed.remaining.isEmpty()
        && deleted == confirmed.databases.size()) return true;

    *error = QStringLiteral("已删除 %1 / %2 个数据库及快照，已停止后续恢复。").arg(deleted).arg(confirmed.databases.size());
    if (!removed.error.isEmpty()) *error += '\n' + removed.error;
    if (!removed.remaining.isEmpty()) *error += QStringLiteral("\n剩余数据库：") + removed.remaining.join(", ");
    return false;
}

static QLineEdit* u8Edit(QWidget* parent,const char* name,const QString& placeholder={})
{
    auto* edit=new QLineEdit(parent);edit->setObjectName(QLatin1String(name));edit->setPlaceholderText(placeholder);edit->setAcceptDrops(false);return edit;
}
U8RestoreWidget::U8RestoreWidget(QWidget* parent):QWidget(parent)
{
    setObjectName(QStringLiteral("u8RestorePage"));setAcceptDrops(true);
    auto* layout=new QVBoxLayout(this);layout->setContentsMargins(24,20,24,20);layout->setSpacing(12);
    auto* title=new QLabel(QString::fromUtf8(u8"恢复U8备份包到数据库"),this);title->setObjectName("labelPageTitle");layout->addWidget(title);
    auto* intro=new QLabel(QString::fromUtf8(u8"选择或拖入 U8 的 UFDATA.BA_、UFDATA.BAK、UfErpAct.Lst 或备份目录。支持 GZIP 和 SQL Server 原生压缩备份，年度业务库和 UFMeta 元数据库会分别列出。"),this);
    intro->setWordWrap(true);layout->addWidget(intro);
    auto* sharedRow=new QHBoxLayout();m_sharedInput=new QLabel(this);m_sharedInput->setObjectName("u8SharedInput");m_sharedInput->setWordWrap(true);
    m_inputButton=new QPushButton(QString::fromUtf8(u8"选择备份包目录"),this);sharedRow->addWidget(m_sharedInput,1);sharedRow->addWidget(m_inputButton);layout->addLayout(sharedRow);

    auto* connectionBox=new QGroupBox(QString::fromUtf8(u8"2. 确认恢复实例（读取后自动匹配，可改选）"),this);auto* form=new QFormLayout(connectionBox);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    m_target=new QComboBox(this);m_target->setObjectName("u8TargetServer");
    SqlTargetSelector::populate(m_target);
    m_authDescription=new QLabel(QString::fromUtf8(u8"Windows 身份验证"),this);
    m_driver=new QComboBox(this);m_driver->setObjectName("u8Driver");m_driver->addItems(U8BackupRestorer::availableDrivers());
    m_trust=new QCheckBox(QString::fromUtf8(u8"信任服务器证书（适用于本机或自签名证书）"),this);m_trust->setChecked(true);
    form->addRow(QString::fromUtf8(u8"恢复到"),SqlTargetSelector::control(m_target));form->addRow(QString::fromUtf8(u8"验证方式"),m_authDescription);
    form->addRow(QString::fromUtf8(u8"ODBC 驱动"),m_driver);form->addRow(m_trust);
    m_testButton=new QPushButton(QString::fromUtf8(u8"测试连接"),this);m_testButton->setObjectName("u8TestConnection");form->addRow(m_testButton);
    m_compatibility=new QLabel(QString::fromUtf8(u8"读取备份后显示来源版本、兼容版本和自动选择的实例。"),this);
    m_compatibility->setObjectName("u8Compatibility");m_compatibility->setWordWrap(true);m_compatibility->setTextFormat(Qt::PlainText);

    auto* sourceRow=new QHBoxLayout();m_source=u8Edit(this,"u8Source",QString::fromUtf8(u8"选择或拖入备份包"));m_sourceButton=new QPushButton(QString::fromUtf8(u8"选择备份"),this);
    sourceRow->addWidget(new QLabel(QString::fromUtf8(u8"备份包"),this));sourceRow->addWidget(m_source,1);sourceRow->addWidget(m_sourceButton);layout->addLayout(sourceRow);
    auto* stagingRow=new QHBoxLayout();m_staging=u8Edit(this,"u8Staging",QString::fromUtf8(u8"本机留空使用 D:\\Backup；211 自动使用共享目录"));m_stageButton=new QPushButton(QString::fromUtf8(u8"选择暂存目录"),this);
    m_staging->setText(QDir::toNativeSeparators(U8BackupRestorer::defaultLocalStagingDirectory()));
    stagingRow->addWidget(new QLabel(QString::fromUtf8(u8"备份暂存"),this));stagingRow->addWidget(m_staging,1);stagingRow->addWidget(m_stageButton);layout->addLayout(stagingRow);
    auto* stagingHint=new QLabel(QString::fromUtf8(u8"恢复到 211 时自动使用 \\\\192.168.1.211\\hzw，也可填写其他可写且 SQL Server 可读的 UNC 目录。切换实例时按需复制已暂存的备份。"),this);
    stagingHint->setWordWrap(true);layout->addWidget(stagingHint);
    m_remoteAgent=new QCheckBox(QString::fromUtf8(u8"优先使用 211 助手（本机压缩上传，211 校验并解压）"),this);
    m_remoteAgent->setObjectName("u8RemoteAgent");m_remoteAgent->setChecked(true);layout->addWidget(m_remoteAgent);
    m_analyzeButton=new QPushButton(QString::fromUtf8(u8"1. 读取 U8 数据库清单"),this);m_analyzeButton->setObjectName("u8Analyze");m_analyzeButton->setProperty("flatGreen",true);layout->addWidget(m_analyzeButton);
    layout->addWidget(m_compatibility);layout->addWidget(connectionBox);
    m_table=new QTableWidget(0,4,this);m_table->setObjectName("u8BackupSets");m_table->setHorizontalHeaderLabels({QString::fromUtf8(u8"恢复"),QString::fromUtf8(u8"原数据库 / 类型"),QString::fromUtf8(u8"备份时间"),QString::fromUtf8(u8"目标数据库名（可修改）")});
    m_table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);m_table->horizontalHeader()->setSectionResizeMode(0,QHeaderView::Fixed);m_table->setColumnWidth(0,72);
    m_table->setMinimumHeight(190);m_table->setAcceptDrops(false);m_table->viewport()->setAcceptDrops(false);layout->addWidget(m_table);
    auto* paths=new QFormLayout();paths->setRowWrapPolicy(QFormLayout::WrapLongRows);
    m_dataDirectory=u8Edit(this,"u8DataDirectory",QString::fromUtf8(u8"读取备份后自动填入服务器默认数据目录"));m_logDirectory=u8Edit(this,"u8LogDirectory",QString::fromUtf8(u8"服务器上的目录，不是本机上传路径"));
    paths->addRow(QString::fromUtf8(u8"服务器数据目录"),m_dataDirectory);paths->addRow(QString::fromUtf8(u8"服务器日志目录"),m_logDirectory);layout->addLayout(paths);
    auto* note=new QLabel(QStringLiteral("恢复后自动登记 U8 采集控制库，仅用于数据采集。重名时请统一修改三位账套号，保留 UFDATA 年度及 UFMeta 前缀。若本地控制表不兼容，可在确认后清空当前实例的全部非系统数据库并继续恢复。"),this);note->setWordWrap(true);layout->addWidget(note);
    m_progress=new QProgressBar(this);m_progress->setRange(0,1);m_progress->setValue(0);layout->addWidget(m_progress);
    m_log=new QPlainTextEdit(this);m_log->setObjectName("u8RestoreLog");m_log->setReadOnly(true);m_log->setAcceptDrops(false);m_log->viewport()->setAcceptDrops(false);m_log->setMinimumHeight(160);layout->addWidget(m_log);
    auto* actions=new QHBoxLayout();m_backButton=new QPushButton(QString::fromUtf8(u8"返回"),this);m_stopButton=new QPushButton(QString::fromUtf8(u8"取消读取"),this);
    m_stopButton->setObjectName("u8Stop");m_restoreButton=new QPushButton(QString::fromUtf8(u8"3. 恢复所选数据库"),this);m_restoreButton->setObjectName("u8Restore");m_restoreButton->setProperty("flatGreen",true);
    actions->addWidget(m_backButton);actions->addStretch();actions->addWidget(m_stopButton);actions->addWidget(m_restoreButton);layout->addLayout(actions);
    for(auto* button:{m_inputButton,m_sourceButton,m_stageButton,m_testButton,m_backButton,m_stopButton})button->setProperty("grayButton",true);
    connect(this,&U8RestoreWidget::operationLog,m_log,&QPlainTextEdit::appendPlainText);
    connect(m_target,QOverload<int>::of(&QComboBox::currentIndexChanged),this,&U8RestoreWidget::targetChanged);
    connect(m_source,&QLineEdit::textChanged,this,[this](){invalidateAnalysis();});
    connect(m_driver,&QComboBox::currentTextChanged,this,&U8RestoreWidget::targetChanged);
    connect(m_trust,&QCheckBox::toggled,this,&U8RestoreWidget::targetChanged);
    connect(m_inputButton,&QPushButton::clicked,this,[this](){
        const QString path=QFileDialog::getExistingDirectory(this,QString::fromUtf8(u8"选择备份包目录"),RestorePreferences::backupDirectory());
        if(!path.isEmpty()){RestorePreferences::setBackupDirectory(path);refreshSharedInput();}
    });
    connect(m_sourceButton,&QPushButton::clicked,this,[this](){
        const QString path=QFileDialog::getOpenFileName(this,QString::fromUtf8(u8"选择 U8 备份"),RestorePreferences::backupDirectory(),QString::fromUtf8(u8"U8 备份 (*.ba_ *.BA_ *.bak *.BAK *.Lst *.lst);;所有文件 (*)"));
        if(!path.isEmpty()){m_source->setText(QDir::toNativeSeparators(path));RestorePreferences::setBackupDirectory(QFileInfo(path).absolutePath());refreshSharedInput();}
    });
    connect(m_stageButton,&QPushButton::clicked,this,[this](){
        const QString path=QFileDialog::getExistingDirectory(this,QString::fromUtf8(u8"选择 SQL Server 可读取的备份暂存目录"),m_staging->text());
        if(!path.isEmpty())m_staging->setText(QDir::toNativeSeparators(path));
    });
    connect(m_testButton,&QPushButton::clicked,this,&U8RestoreWidget::testConnection);
    connect(m_analyzeButton,&QPushButton::clicked,this,&U8RestoreWidget::analyzeBackup);
    connect(m_restoreButton,&QPushButton::clicked,this,&U8RestoreWidget::restoreSelected);
    connect(m_stopButton,&QPushButton::clicked,this,[this](){if(m_stop)m_stop->store(true);m_stopButton->setEnabled(false);m_log->appendPlainText(QStringLiteral("已请求停止，当前数据库操作结束后不再继续。"));});
    connect(m_backButton,&QPushButton::clicked,this,&U8RestoreWidget::backToMain);
    RestorePreferences::bindStaging(m_staging);
    connect(m_source,&QLineEdit::editingFinished,this,[this](){const QFileInfo file(m_source->text().trimmed());if(file.isFile()){RestorePreferences::setBackupDirectory(file.absolutePath());refreshSharedInput();}});
    refreshSharedInput();setBusy(false);
}
U8RestoreWidget::~U8RestoreWidget()
{
    if(m_worker){m_stop->store(true);m_worker->wait();}
}
void U8RestoreWidget::refreshSharedInput()
{m_sharedInput->setText(QString::fromUtf8(u8"备份包目录：%1").arg(QDir::toNativeSeparators(RestorePreferences::backupDirectory())));}
void U8RestoreWidget::showEvent(QShowEvent* event){QWidget::showEvent(event);refreshSharedInput();}
T3SqlConnection U8RestoreWidget::connectionOptions() const
{
    T3SqlConnection options;options.server=m_target->currentData().toString();options.windowsAuthentication=!SqlTargetSelector::isRemote(m_target);
    if(!options.windowsAuthentication){SqlServerCredentials::apply211(options);}
    options.driver=m_driver->currentText();options.trustServerCertificate=m_trust->isChecked();return options;
}
void U8RestoreWidget::invalidateAnalysis()
{
    if(m_worker)return;
    m_compatibility->setText(QString::fromUtf8(u8"读取备份后显示来源版本、兼容版本和自动选择的实例。"));
    m_analysis=T3BackupAnalysis();m_table->setRowCount(0);m_restoreButton->setEnabled(false);
}
void U8RestoreWidget::setBusy(bool busy,bool restoring)
{
    setProperty("sessionBusysetBusy", busy);
    for(QWidget* widget:QList<QWidget*>{m_target,m_driver,m_source,m_staging,m_trust,
        m_inputButton,m_sourceButton,m_stageButton,m_testButton,m_analyzeButton,m_table,m_dataDirectory,m_logDirectory})widget->setEnabled(!busy);
    m_testButton->setEnabled(!busy&&SqlTargetSelector::hasTarget(m_target));
    m_analyzeButton->setEnabled(!busy);
    m_remoteAgent->setEnabled(!busy&&SqlTargetSelector::isRemote(m_target));
    m_restoreButton->setEnabled(!busy&&m_analysis.success);m_stopButton->setEnabled(busy);m_backButton->setEnabled(!busy);
    m_stopButton->setText(restoring?QString::fromUtf8(u8"停止后续恢复"):QString::fromUtf8(u8"取消读取"));
    m_progress->setRange(0,busy?0:1);setAcceptDrops(!busy);
}
void U8RestoreWidget::targetChanged()
{
    if(m_worker)return;
    m_analysis.success=false;
    m_dataDirectory->clear();m_logDirectory->clear();
    m_authDescription->setText(SqlTargetSelector::isRemote(m_target)?QString::fromUtf8(u8"内置 SQL Server 账号（sa）"):QString::fromUtf8(u8"Windows 身份验证"));
    setBusy(false);
    if(!m_analysis.preparedPath.isEmpty()&&!m_analysis.sets.isEmpty())testConnection();
}
void U8RestoreWidget::testConnection()
{
    if(m_worker)return;
    const auto options=connectionOptions();const auto original=static_cast<const T3BackupAnalysis&>(m_analysis);
    const bool reuse=!original.preparedPath.isEmpty()&&!original.sets.isEmpty();
    const QString staging=m_staging->text().trimmed();
    const bool useAgent=SqlTargetSelector::isRemote(m_target) && m_remoteAgent->isChecked();
    const auto result=std::make_shared<T3BackupAnalysis>();
    m_stop=std::make_shared<std::atomic_bool>(false);const auto stop=m_stop;
    if(reuse)m_analysis.success=false;
    setBusy(true);m_log->appendPlainText(reuse?QString::fromUtf8(u8"正在校验目标实例，保留备份清单，不重新读取备份包..."):QString::fromUtf8(u8"正在测试连接..."));
    m_worker=QThread::create([this,options,original,staging,useAgent,result,reuse,stop](){
        try{
            if(reuse)*result=SqlRestoreRouting::validateTarget(original, options, staging, useAgent, [stop](){return stop->load();},
                [this](const QString& message){emit operationLog(message);});
            else result->success=T3BackupRestorer::testConnection(options,&result->server,&result->error);
        }
        catch(...){result->success=false;result->error=QString::fromUtf8(u8"目标实例校验发生异常，备份清单已保留。");}
    });
    m_worker->setParent(this);
    connect(m_worker,&QThread::finished,this,[this,result,reuse,stop](){
        m_worker=nullptr;
        if(stop->load()){result->success=false;result->error=QString::fromUtf8(u8"已取消目标校验，备份清单已保留。");}
        if(reuse){
            if (result->success) static_cast<T3BackupAnalysis&>(m_analysis) = *result;
            else {
                m_analysis.success=false; m_analysis.error=result->error; m_analysis.targetServer.clear();
                m_analysis.compatibilityMessage=SqlBackupCompatibility::summary(m_analysis.sets)+"\n"+result->error;
            }
            m_compatibility->setText(m_analysis.compatibilityMessage);
            if(result->success){m_dataDirectory->setText(result->server.dataDirectory);m_logDirectory->setText(result->server.logDirectory);}
            else{m_dataDirectory->clear();m_logDirectory->clear();}
            SqlTargetSelector::updateVersionLabels(m_target);
        }
        setBusy(false);
        m_log->appendPlainText(result->success?QString::fromUtf8(u8"连接成功：%1 / SQL Server %2").arg(result->server.name,result->server.version):QString::fromUtf8(u8"目标校验失败：%1").arg(result->error));emit operationFinished(result->success);
    });
    connect(m_worker,&QThread::finished,m_worker,&QObject::deleteLater);m_worker->start();
}
void U8RestoreWidget::analyzeBackup()
{
    if(m_worker)return;invalidateAnalysis();
    QString error;const QString source=U8BackupRestorer::resolveSource(m_source->text().trimmed(),&error);
    if(source.isEmpty()){m_log->appendPlainText(error);return;}
    const auto options=connectionOptions();const QString staging=m_staging->text().trimmed();const bool useAgent=m_remoteAgent->isChecked();
    QStringList locals;for(int i=0;i<m_target->count();++i)locals.append(m_target->itemData(i).toString());
    const auto candidates=SqlRestoreRouting::candidates(options,locals);
    const auto versions=SqlRestoreRouting::cachedVersions(candidates);
    QMap<QString,QString> stages;for(const auto& candidate:candidates)stages.insert(candidate.server,staging);
    const auto result=std::make_shared<T3BackupAnalysis>();m_stop=std::make_shared<std::atomic_bool>(false);const auto stop=m_stop;
    m_log->clear();setBusy(true);
    m_worker=QThread::create([this,candidates,versions,source,stages,result,stop,useAgent](){
        try{*result=SqlRestoreRouting::read<T3BackupAnalysis>(candidates,source,stages,useAgent,U8BackupRestorer::analyze,[stop](){return stop->load();},[this](const QString& message){emit operationLog(message);},T3BackupRestorer::testConnection,versions);}
        catch(...){result->error=QString::fromUtf8(u8"读取备份失败：发生未预期的异常。");}
    });m_worker->setParent(this);
    connect(m_worker,&QThread::finished,this,[this,result](){
        m_worker=nullptr;SqlTargetSelector::updateVersionLabels(m_target);
        if(result->success && m_target->currentData().toString()!=result->targetServer){
            const int index=m_target->findData(result->targetServer);
            if(index>=0)m_target->setCurrentIndex(index);
            else{result->success=false;result->error=QString::fromUtf8(u8"匹配实例已不在列表中，请重新扫描并读取。");}
        }
        m_analysis=*result;m_compatibility->setText(result->compatibilityMessage);
        if(result->success)
        {
            m_dataDirectory->setText(result->server.dataDirectory);m_logDirectory->setText(result->server.logDirectory);
            m_table->setRowCount(result->sets.size());
            for(int row=0;row<result->sets.size();++row)
            {
                const auto& set=result->sets.at(row);auto* check=new QTableWidgetItem();check->setFlags(Qt::ItemIsEnabled|Qt::ItemIsUserCheckable);check->setCheckState(Qt::Checked);m_table->setItem(row,0,check);
                for(int col=1;col<=3;++col)
                {auto* item=new QTableWidgetItem(col==2?set.backupDate:set.databaseName);if(col!=3)item->setFlags(Qt::ItemIsEnabled|Qt::ItemIsSelectable);m_table->setItem(row,col,item);}
            }
            m_log->appendPlainText(QString::fromUtf8(u8"已读取 %1 个完整数据库备份。UFDATA 可能包含多个年度，UFMeta 为元数据库。请核对所选项、目标账套号和目录。\n暂存文件：%2").arg(result->sets.size()).arg(QDir::toNativeSeparators(result->preparedPath)));
        }
        else m_log->appendPlainText(QString::fromUtf8(u8"读取失败：%1").arg(result->error));
        setBusy(false);m_progress->setValue(result->success?1:0);emit operationFinished(result->success);
    });connect(m_worker,&QThread::finished,m_worker,&QObject::deleteLater);m_worker->start();
}
void U8RestoreWidget::restoreSelected()
{
    if(m_worker||!m_analysis.success)return;
    QVector<T3RestoreSelection> selected;
    for(int row=0;row<m_table->rowCount();++row)
        if(m_table->item(row,0)&&m_table->item(row,0)->checkState()==Qt::Checked&&m_table->item(row,3))
            selected.append({m_analysis.sets.at(row),m_table->item(row,3)->text()});
    const QString error=U8BackupRestorer::validateSelections(selected);if(!error.isEmpty()){m_log->appendPlainText(error);return;}
    const auto options=connectionOptions();const auto analysis=m_analysis;const QString data=m_dataDirectory->text().trimmed(),logs=m_logDirectory->text().trimmed();
    if(data.isEmpty()||logs.isEmpty()){m_log->appendPlainText(QString::fromUtf8(u8"请填写服务器上的数据目录和日志目录。"));return;}
    m_stop=std::make_shared<std::atomic_bool>(false);
    setBusy(true,true);
    startRestore({options, analysis, selected, data, logs});
}
void U8RestoreWidget::startRestore(const RestoreRequest& request, const DatabaseCleaner::Catalog& confirmed)
{
    const auto result = std::make_shared<T3RestoreResult>();
    const auto preview = std::make_shared<DatabaseCleaner::Catalog>();
    const auto stop = m_stop;
    m_worker=QThread::create([this, request, confirmed, result, preview, stop, open = m_openLocal, restore = m_restore]() {
        const auto cancel = [stop]() { return stop->load(); };
        const auto report = [this](const QString& message) { emit operationLog(message); };
        // The first pass only reads the catalog. After confirmation, rerun the original
        // backup checks and clear only if the same instance still has a schema conflict.
        const auto conflict = [&](const QString& server, QString* error) {
            const auto& endpoint = request.options.server;
            if (cancel() || !LocalSqlInstances::isLocalEndpoint(endpoint) || endpoint != request.analysis.targetServer
                || server.isEmpty() || server.compare(request.analysis.server.name, Qt::CaseInsensitive) != 0) return false;
            auto session = open(endpoint);
            if (!session) { *error = QStringLiteral("无法连接目标实例，未清理数据库。"); return false; }
            if (!confirmed.databases.isEmpty())
                return clearU8Instance(*session, confirmed, cancel, report, error);

            const auto catalog = session->read();
            if (!catalog.error.isEmpty()) {
                *error = QStringLiteral("U8 控制表不兼容，读取清理清单失败。%1").arg(catalog.error);
                return false;
            }
            if (catalog.target != DatabaseCleaner::Target::Local || catalog.localInstance != endpoint
                || catalog.server != server || !std::any_of(catalog.databases.cbegin(), catalog.databases.cend(),
                    [](const DatabaseCleaner::Database& db) { return db.name.compare("UFSystem", Qt::CaseInsensitive) == 0; })) {
                *error = QStringLiteral("无法核对目标实例或 UFSystem，已停止，未清理数据库。");
                return false;
            }
            *preview = catalog;
            return false;
        };
        try {
            *result = restore(request.options, request.analysis, request.selected, request.data, request.logs,
                cancel, report, QStringLiteral("UFSystem"), conflict);
        } catch (...) {
            preview->databases.clear();
            result->error = QStringLiteral("操作异常，已停止。请检查实例中的数据库及上方日志。");
        }
    });m_worker->setParent(this);
    connect(m_worker,&QThread::finished,this,[this,result,request,preview,stop](){
        const auto& selected = request.selected;
        if (!preview->databases.isEmpty() && result->items.isEmpty() && !result->stopped && !stop->load()) {
            m_log->appendPlainText(QStringLiteral("UFSystem 控制表与 U8 不兼容，尚未恢复目标库。"));
            if (confirmU8Cleanup(this, *preview, selected.size()) && !stop->load()) {
                m_log->appendPlainText(QStringLiteral("已确认清空当前实例，正在重新校验备份和数据库清单…"));
                m_stopButton->setText(QStringLiteral("停止后续清理和恢复"));
                startRestore(request, *preview);
                return;
            }
            result->error = QStringLiteral("已取消清理，未删除任何数据库，未恢复目标库。");
        }
        m_worker=nullptr;setBusy(false);int count=0;for(const auto& item:result->items)if(item.success)++count;
        const bool ok=result->error.isEmpty()&&!result->stopped&&count==selected.size();m_progress->setValue(ok?1:0);
        m_log->appendPlainText(QString::fromUtf8(u8"恢复结束：完整成功 %1 / 选择 %2。%3").arg(count).arg(selected.size()).arg(result->stopped?QString::fromUtf8(u8"已停止后续任务。"):QString()));
        if(!ok){ QStringList restored; for(const auto& item:result->items)if(item.databaseRestored)restored.append(item.database); if(!restored.isEmpty())m_log->appendPlainText(QString::fromUtf8(u8"已恢复并保留的数据库：%1；整组登记尚未完成，请查看上方日志。").arg(restored.join(", "))); }
        if(!result->error.isEmpty())m_log->appendPlainText(result->error);
        emit operationFinished(ok);
    });connect(m_worker,&QThread::finished,m_worker,&QObject::deleteLater);m_worker->start();
}
QString U8RestoreWidget::droppedSource(const QMimeData* data) const
{
    if(!data||!data->hasUrls()||data->urls().size()!=1||!data->urls().first().isLocalFile())return {};
    QString error;return U8BackupRestorer::resolveSource(data->urls().first().toLocalFile(),&error);
}
void U8RestoreWidget::dragEnterEvent(QDragEnterEvent* event)
{
    if(!m_worker&&event->possibleActions().testFlag(Qt::CopyAction)&&!droppedSource(event->mimeData()).isEmpty())event->acceptProposedAction();else event->ignore();
}
void U8RestoreWidget::dropEvent(QDropEvent* event)
{
    if(m_worker||!event->possibleActions().testFlag(Qt::CopyAction)){event->ignore();return;}
    const QString source=droppedSource(event->mimeData());if(source.isEmpty()){event->ignore();return;}
    const QString retained=RepairInputFileUtils::copyDroppedFile(source,this);if(retained.isEmpty()){event->ignore();return;}
    m_source->setText(QDir::toNativeSeparators(retained));event->setDropAction(Qt::CopyAction);event->accept();
}
