#include "attachmentretrypage.h"
#include "Common/globaldata.h"
#include "Common/packageattachments.h"
#include "lemoncofighelper.h"
#include <QComboBox>
#include <QFileDialog>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QRegularExpression>
#include <QTabWidget>
#include <QTableWidget>
#include <QThread>
#include <QUuid>
#include <QVBoxLayout>

namespace {
QHBoxLayout *line(QVBoxLayout *layout)
{
    auto *row=new QHBoxLayout;
    layout->addLayout(row);
    return row;
}
QLineEdit *edit(QHBoxLayout *row,const QString &hint,int stretch=1)
{
    auto *input=new QLineEdit;
    input->setPlaceholderText(hint);
    input->setClearButtonEnabled(true);
    row->addWidget(input,stretch);
    return input;
}
template<class F> QPushButton *button(QHBoxLayout *row,const QString &title,F click)
{
    auto *b=new QPushButton(title);
    row->addWidget(b);
    QObject::connect(b,&QPushButton::clicked,b,click);
    return b;
}
QTableWidget *grid(QVBoxLayout *box,const QStringList &labels)
{
    auto *t=new QTableWidget(0,labels.size());
    t->setHorizontalHeaderLabels(labels);
    t->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    t->setSelectionBehavior(QAbstractItemView::SelectRows);
    t->setSelectionMode(QAbstractItemView::SingleSelection);
    t->setMinimumHeight(145);
    t->setAlternatingRowColors(true);
    t->verticalHeader()->hide();
    box->addWidget(t,1);
    return t;
}
void append(QTableWidget *table,const QStringList &values)
{
    int r=table->rowCount();
    table->insertRow(r);
    int col=0;
    for(const auto &v:values) {
        auto *item=new QTableWidgetItem(v);
        item->setToolTip(v);
        item->setFlags(Qt::ItemIsEnabled|Qt::ItemIsSelectable);
        table->setItem(r,col++,item);
    }
}
QString links(const QJsonArray &owners)
{
    QStringList parts;
    for(auto row:owners) {
        auto o=row.toObject();
        parts<<o["BusinessType"].toString()+" · "+o["BusinessId"].toVariant().toString();
    }
    return parts.join(" / ");
}
const QList<QStringList> keys={{"date","group","number"},{"number","code","date","direction"},
    {"number"},{"number","period","kind"},{"period","batch","line"}};
const QList<QStringList> hints={{"日期 YYYY-MM-DD","凭证字","凭证号"},{"发票号","代码","开票日期","方向"},
    {"完整序号，如 2-003-20240131-7"},{"资产编号","期间 YYYY-MM","类型"},{"期间 YYYY-MM","批次","行号"}};
}

AttachmentRetryPage::AttachmentRetryPage(GlobalData *s,QWidget *parent):QWidget(parent),session(s)
{
    setObjectName("attachmentRetryPage");
    auto *box=new QVBoxLayout(this);
    auto *search=line(box);
    product=new QComboBox;
    product->addItem("自动识别","");
    for(QString p:{"pro","proaa","acc","aa"}) product->addItem(p,p);
    search->addWidget(product);
    match=edit(search,"账套名 / 编号");
    button(search,"查导入历史",[this]{run("find",{{"match",match->text()}});});
    button(search,"查本机记录",[this]{
        auto folder=QFileDialog::getExistingDirectory(this,"选择含 ImportResults 的导账工具目录");
        if(!folder.isEmpty()) run("find",{{"match",match->text()},{"root",folder}});
    });
    history=new QComboBox;
    history->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    search->addWidget(history,2);
    auto *lookup=line(box);
    id=edit(lookup,"输入 ImportID，或从上方选择一条导入记录");
    id->setObjectName("retryImportId");
    button(lookup,"查询附件",[this]{run("inspect");});
    button(lookup,"导出原清单",[this]{
        if(snapshot.isEmpty()) {notice->setText("请先查询附件。");return;}
        auto path=QFileDialog::getSaveFileName(this,"导出清单","manifest.json","JSON (*.json)");
        if(path.isEmpty()) return;
        QSaveFile file(path);
        auto data=snapshot;data.remove("outstanding");data.remove("requests");
        auto bytes=QJsonDocument(data).toJson();
        notice->setText(file.open(QIODevice::WriteOnly) && file.write(bytes)==bytes.size() && file.commit()?"原清单已导出。":"导出清单失败。");
    });
    target=new QLabel;
    target->setTextFormat(Qt::PlainText);
    target->setWordWrap(true);
    box->addWidget(target);
    tabs=new QTabWidget;
    box->addWidget(tabs,1);
    auto tab=[this](QString title) {
        auto *page=new QWidget;
        tabs->addTab(page,title);
        return new QVBoxLayout(page);
    };
    auto *gaps=tab("缺失附件");
    auto *files=line(gaps);
    cache=edit(files,"可选 · AttachmentMigration 缓存目录");
    button(files,"选择缓存",[this]{
        auto path=QFileDialog::getExistingDirectory(this,"选择 AttachmentMigration 目录");
        if(!path.isEmpty()) cache->setText(path);
    });
    button(files,"选择原件",[this]{chooseFile(missing->currentRow());});
    button(files,"清除原件",[this]{
        int i=missing->currentRow();
        if(i>=0) {missing->item(i,3)->setText({});missing->item(i,0)->setCheckState(Qt::Unchecked);}
    });
    gaps->addWidget(new QLabel("勾选需要补齐的文件。未单独指定原件时，按附件编号从缓存匹配。"));
    missing=grid(gaps,{"补传 / 名称","当前状态","附件编号","本机原件"});
    connect(missing,&QTableWidget::cellDoubleClicked,this,[this](int row,int){chooseFile(row);});

    auto *draft=tab("新增附件");
    auto *filters=line(draft);
    kind=new QComboBox;
    kind->addItems({"凭证","发票","日记账","固定资产","工资"});
    side=new QComboBox;
    side->addItem("自动匹配","");side->addItem("来源端","source");side->addItem("记账端","target");
    filters->addWidget(kind);filters->addWidget(side);
    for(int n=0;n<4;n++) fields<<edit(filters,"");
    auto update=[this](int index) {
        for(int n=0;n<fields.size();n++) {
            fields[n]->clear();
            fields[n]->setVisible(n<keys[index].size());
            fields[n]->setPlaceholderText(hints[index].value(n));
        }
        side->setVisible(index!=2);
    };
    connect(kind,QOverload<int>::of(&QComboBox::currentIndexChanged),this,update);
    update(0);
    auto *actions=line(draft);
    button(actions,"查询单据",[this]{
        auto q=condition();auto key=q.keys().first();
        auto data=q[key].toObject();key[0]=key[0].toUpper();data["type"]=key;
        if(key=="Journal") {
            auto m=QRegularExpression("^([12])-(.+)-([0-9]{4})([0-9]{2})([0-9]{2})-([0-9]+)$").match(data["number"].toString());
            if(!m.hasMatch()) {notice->setText("请填写完整的日记账序号。");return;}
            data={{"type","Journal"},{"kind",m.captured(1)=="1"?"Cash":"Bank"},{"account",m.captured(2)},
                {"date",m.captured(3)+"-"+m.captured(4)+"-"+m.captured(5)},{"line",m.captured(6)},{"side","target"}};
        }
        run("documents",{{"query",data}});
    });
    button(actions,"为此单据添加文件",[this]{
        if(snapshot.isEmpty()) {notice->setText("请先查询附件。");return;}
        auto paths=QFileDialog::getOpenFileNames(this,"选择附件");
        for(auto path:paths) {
            append(added,{QFileInfo(path).fileName(),QString::fromUtf8(QJsonDocument(condition()).toJson(QJsonDocument::Compact)),path});
            auto *item=added->item(added->rowCount()-1,0);
            item->setFlags(item->flags()|Qt::ItemIsEditable);
        }
    });
    button(actions,"更新选中行的单据",[this]{
        int i=added->currentRow();
        if(i>=0) added->item(i,1)->setText(QString::fromUtf8(QJsonDocument(condition()).toJson(QJsonDocument::Compact)));
    });
    button(actions,"移除选中行",[this]{added->removeRow(added->currentRow());invalidate();});
    draft->addWidget(new QLabel("填写条件后再添加文件。双击文件名可修改，修改单据条件后点击「更新选中行的单据」。"));
    added=grid(draft,{"文件名","关联单据条件","本机原件"});
    auto *list=tab("原清单");
    all=grid(list,{"名称","归属单据","附件编号","字节数"});
    auto *preview=tab("变更预览");
    report=new QPlainTextEdit;
    report->setReadOnly(true);preview->addWidget(report);
    auto *result=tab("补传记录");
    auto *check=line(result);
    requests=new QComboBox;
    requests->setEditable(true);
    requests->lineEdit()->setPlaceholderText("输入补传请求号，或选择本机最近的请求");
    check->addWidget(requests,1);
    button(check,"查询入档结果",[this]{run("status",{{"requestId",requests->currentText().trimmed()}});});
    receipt=new QPlainTextEdit;
    receipt->setReadOnly(true);result->addWidget(receipt);
    auto *bottom=line(box);
    external=edit(bottom,"可选 · 选择 JSON 计划时仅使用该文件");
    button(bottom,"选择计划",[this]{
        auto path=QFileDialog::getOpenFileName(this,"选择补传计划",{},"JSON (*.json)");
        if(!path.isEmpty()) external->setText(path);
    });
    button(bottom,"预览变更",[this]{run("preview",plan());});
    apply=button(bottom,"确认补传",[this]{
        auto text=report->toPlainText().section('\n',0,0)+"\n将向该账套提交上述附件，确认继续？";
        if(QMessageBox::question(this,"确认补传",text,QMessageBox::Yes|QMessageBox::No,QMessageBox::No)!=QMessageBox::Yes) return;
        auto body=plan();body["review"]=review;
        run("apply",body);
    });
    notice=new QLabel;
    notice->setWordWrap(true);notice->setTextFormat(Qt::PlainText);notice->setTextInteractionFlags(Qt::TextSelectableByMouse);
    box->addWidget(notice);
    connect(id,&QLineEdit::textChanged,this,&AttachmentRetryPage::resetTarget);
    connect(product,&QComboBox::currentTextChanged,this,[this]{history->clear();resetTarget();});
    connect(history,QOverload<int>::of(&QComboBox::activated),this,[this](int n){id->setText(history->itemData(n).toString());});
    for(auto *e:{external,cache}) connect(e,&QLineEdit::textChanged,this,&AttachmentRetryPage::invalidate);
    for(auto *t:{missing,added}) connect(t,&QTableWidget::itemChanged,this,&AttachmentRetryPage::invalidate);
    connect(tabs,&QTabWidget::currentChanged,this,[this](int i){apply->setEnabled(i==3 && !review.isEmpty());});
    resetTarget();
}

void AttachmentRetryPage::enter(const QString &value)
{
    if(property("sessionBusyRetry").toBool()) return;
    auto current=lemoncofighelper::CurrentHttpEnvironment()+"/"+QString::number(session->m_nUserId);
    if(scope!=current) {
        scope=current;
        id->clear();product->setCurrentIndex(0);history->clear();match->clear();resetTarget();
    }
    if(!value.isEmpty()) {product->setCurrentIndex(0);id->setText(value);}
}
void AttachmentRetryPage::invalidate()
{
    review.clear();report->clear();apply->setEnabled(false);
}
void AttachmentRetryPage::resetTarget()
{
    snapshot={};requests->clear();receipt->clear();
    external->clear();cache->clear();
    for(auto *t:{all,missing,added}) t->setRowCount(0);
    for(auto *field:fields) field->clear();
    tabs->setCurrentIndex(0);invalidate();
    target->setText("按导入 ID 查询目标账套。历史查询默认专业版，其他产品可在左上角选择。");
    notice->setText("只补传附件，不重新导入账套。原有附件不允许覆盖或改绑。");
}
void AttachmentRetryPage::chooseFile(int row)
{
    if(row<0 || !(missing->item(row,0)->flags() & Qt::ItemIsUserCheckable)) return;
    auto path=QFileDialog::getOpenFileName(this,"选择缺失原件");
    if(!path.isEmpty()) {missing->item(row,3)->setText(path);missing->item(row,0)->setCheckState(Qt::Checked);}
}
QJsonObject AttachmentRetryPage::condition() const
{
    const int i=kind->currentIndex();
    QJsonObject q;
    for(int j=0;j<keys[i].size();j++)
        if(!fields[j]->text().trimmed().isEmpty()) q[keys[i][j]]=fields[j]->text().trimmed();
    if(i!=2 && side->currentIndex()) q["side"]=side->currentData().toString();
    return {{QStringList{"voucher","invoice","journal","asset","salary"}[i],q}};
}
QJsonObject AttachmentRetryPage::plan() const
{
    if(!external->text().isEmpty()) return {{"plan",external->text()}};
    QJsonArray items,selected;
    for(int i=0;i<missing->rowCount();i++) {
        if(missing->item(i,0)->checkState()!=Qt::Checked) continue;
        auto key=missing->item(i,2)->text(),path=missing->item(i,3)->text();
        if(path.isEmpty()) selected.append(key);
        else items.append(QJsonObject{{"path",path},{"attachmentKey",key}});
    }
    for(int i=0;i<added->rowCount();i++) {
        auto item=QJsonDocument::fromJson(added->item(i,1)->text().toUtf8()).object();
        item["name"]=added->item(i,0)->text();item["path"]=added->item(i,2)->text();
        items.append(item);
    }
    QJsonObject data{{"items",items}};
    if(!selected.isEmpty()) data["cache"]=QJsonObject{{"root",cache->text()},{"keys",selected}};
    return {{"planData",data}};
}

void AttachmentRetryPage::handle(QJsonObject req,LocalToolServer::Reply reply)
{
    dispatch(req,std::move(reply),false);
}
void AttachmentRetryPage::dispatch(QJsonObject req,LocalToolServer::Reply reply,bool gui)
{
    using Server=LocalToolServer;
    if(req["protocolVersion"]!=QJsonValue(LocalToolEndpoint::ProtocolVersion))
        return reply(Server::error("unsupported_version","请使用协议版本 1。"));
    if(property("sessionBusyRetry").toBool()) return reply(Server::error("busy","附件操作进行中，请稍候。"));
    auto op=req["action"].toString();
    QStringList allowed{"action","protocolVersion","environment","product"};
    if(op=="find") allowed<<"match"<<"root";
    else {
        allowed<<"importId";
        if(QUuid(req["importId"].toString()).isNull()) return reply(Server::error("invalid_import_id","请填写有效的 ImportID。"));
        if(op=="status") allowed<<"requestId";
        else if(op=="documents") allowed<<"query";
        else if(op=="preview" || op=="apply") {
            allowed<<"plan";
            if(gui) allowed<<"planData";
            if(op=="apply") allowed<<"review";
            if(req.contains("plan")==req.contains("planData") || (op=="apply" && req["review"].toString().isEmpty()))
                return reply(Server::error("invalid_request","请提供补传计划和所需的确认指纹。"));
        } else if(op!="inspect" && op!="export" && op!="detect")
            return reply(Server::error("unsupported_action","不支持该附件操作。"));
    }
    for(auto k:req.keys()) {
        if(!allowed.contains(k) || (k!="protocolVersion" && ((k=="query" || k=="planData")?!req[k].isObject():!req[k].isString())))
            return reply(Server::error("invalid_request","参数或类型无效。"));
    }
    auto env=req["environment"].toString();
    if(env!="Dev2" && env!="Pro") return reply(Server::error("invalid_environment","请指定 Dev2 或 Pro。"));
    if(env!=lemoncofighelper::CurrentHttpEnvironment()) return reply(Server::error("environment_mismatch","工作台登录环境与目标环境不一致。"));
    if(!session || !session->m_bLogin || session->m_nUserId<=0 || session->m_strNingMengCookie.trimmed().isEmpty())
        return reply(Server::error("auth_required","请先登录工作助手。"));
    req["action"]="retry";req["op"]=op;
    req["auth"]=session->m_strNingMengCookie;req["user"]=QString::number(session->m_nUserId);
    setProperty("sessionBusyRetry",true);
    setEnabled(false);
    auto result=std::make_shared<QJsonObject>();
    auto *thread=QThread::create([req,result]{*result=PackageAttachments::run(req,{},1800000);});
    connect(thread,&QThread::finished,thread,&QObject::deleteLater);
    connect(thread,&QThread::finished,this,[this,reply,result,gui,op]{
        setProperty("sessionBusyRetry",false);
        setEnabled(true);
        if(!gui && op=="apply") invalidate();
        if(result->value("ok").toBool()) reply(LocalToolServer::success(result->value("data").toObject()));
        else reply(LocalToolServer::error("attachment_error",result->value("error").toString(),{{"requestId",result->value("requestId")}}));
    });
    thread->start();
}

void AttachmentRetryPage::run(QString op,QJsonObject req)
{
    req["protocolVersion"]=LocalToolEndpoint::ProtocolVersion;
    req["action"]=op;req["environment"]=lemoncofighelper::CurrentHttpEnvironment();
    req["product"]=product->currentData().toString();
    if(op!="find") req["importId"]=id->text().trimmed();
    if(op=="preview" || op=="apply") invalidate();
    notice->setText(op=="apply"?"正在提交，请勿重复操作或退出工作助手。":"正在核对，请稍候…");
    dispatch(req,[this,op](const QJsonObject &response){
        if(response["ok"].toBool()) render(op,response["data"].toObject());
        else {
            auto err=response["error"].toObject();
            auto rid=err["details"].toObject()["requestId"].toString();
            notice->setText(err["message"].toString());
            if(!rid.isEmpty()) {
                requests->setEditText(rid);tabs->setCurrentIndex(4);
                receipt->setPlainText("请先查询本次请求，勿重复提交。");
            }
        }
    },true);
}

void AttachmentRetryPage::render(const QString &op,const QJsonObject &data)
{
    if(op=="find") {
        history->clear();
        for(auto v:data["records"].toArray()) {
            auto r=v.toObject();
            auto key=r["importId"].toString();
            history->addItem(r["name"].toString()+" · "+r["asId"].toString()+" · "+r["time"].toString()+" · "+key,key);
        }
        history->setCurrentIndex(-1);history->showPopup();
        notice->setText(QString("找到 %1 条记录，请从右上方下拉列表选择。").arg(history->count()));
    } else if(op=="inspect") {
        resetTarget();
        snapshot=data;
        target->setText(QString("%1 / %2    目标账套 %3    第 %4 轮    附件 %5 份    可补 %6 份")
            .arg(data["environment"].toString(),data["product"].toString(),data["asId"].toString())
            .arg(data["round"].toInt()).arg(data["total"].toInt()).arg(data["eligible"].toInt()));
        QHash<QString,QString> names;
        for(auto v:data["Files"].toArray()) {
            auto r=v.toObject();auto key=r["AttachmentKey"].toString();
            names.insert(key,r["Name"].toString());
            append(all,{names[key],links(r["Owners"].toArray()),key,r["SizeBytes"].toVariant().toString()});
        }
        for(auto v:data["outstanding"].toArray()) {
            auto r=v.toObject();auto key=r["AttachmentKey"].toString();
            bool ok=r["Eligible"].toBool() && r["Disposition"]=="Missing";
            append(missing,{names.value(key,r["Name"].toString()),ok?"可补传":r["Disposition"].toString(),key,""});
            if(ok) {
                auto *item=missing->item(missing->rowCount()-1,0);
                item->setFlags(item->flags()|Qt::ItemIsUserCheckable);item->setCheckState(Qt::Unchecked);
            }
        }
        for(auto v:data["requests"].toArray()) requests->addItem(v.toString());
        if(data["capacityStopped"].toBool() || data["state"]!="Closed") notice->setText("原任务尚未关闭或容量受限，暂不可补传。");
    } else if(op=="documents") {
        notice->setText("已匹配单据    "+links(data["items"].toArray()));
    } else if(op=="preview") {
        QStringList rows{QString("%1 / %2   账套 %3   共 %4 件，其中新增 %5 件，另有 %6 件未选")
            .arg(data["environment"].toString(),data["product"].toString(),data["asId"].toString())
            .arg(data["selected"].toInt()).arg(data["add"].toInt()).arg(data["remaining"].toInt())};
        for(auto v:data["changes"].toArray()) {
            auto r=v.toObject();
            rows<<QString("\n%1   %2   →   %3\n%4").arg(r["action"]=="Add"?"新增":"补缺",r["name"].toString(),links(r["owners"].toArray()),r["path"].toString());
        }
        report->setPlainText(rows.join('\n'));
        review=data["review"].toString();
        tabs->setCurrentIndex(3);apply->setEnabled(!review.isEmpty());
        notice->setText("尚未上传。请逐项核对环境、账套、单据和文件路径。");
    } else {
        auto rid=data["requestId"].toString();
        if(op=="apply") resetTarget();
        requests->setEditText(rid);tabs->setCurrentIndex(4);
        auto info=data;
        info.remove("changes");
        receipt->setPlainText(QString::fromUtf8(QJsonDocument(info).toJson()));
        if(data["verifiedAll"].toBool()) notice->setText(QString("本次所选文件均已入档并关联。账套仍有 %1 份待处理。").arg(data["remaining"].toInt()));
        else notice->setText(data["confirmed"].toBool()?"本轮已结案，请核对明细，尚未验证全部入档。":"尚未确认结案，请稍后查询原请求。");
    }
}
