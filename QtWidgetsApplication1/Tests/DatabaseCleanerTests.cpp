#include "WorkspaceArt.h"
#include "Common/DatabaseCleaner.h"
#include "Common/BakLocalCommands.h"
#include <QJsonArray>
#include "DatabaseCleanupWidget.h"
#include "U8RestoreWidget.h"
#include <QApplication>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QEventLoop>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSysInfo>
#include <QTableWidget>
#include <QTimer>
#include <QDebug>
#include <QFile>
#include <cstdio>
#include <algorithm>

using namespace DatabaseCleaner;
namespace {
void check(bool value, const char* message) { if (!value) qFatal("DatabaseCleaner: %s", message); }
Database database(int id, const QString& name, int source = 0)
{
    Database item;
    item.id = id; item.name = name; item.created = "2026-09-17T09:30:00.123";
    item.state = "ONLINE"; item.sourceId = source;
    return item;
}
class FakeSession : public Session {
public:
    Catalog catalog;
    QStringList dropped;
    QString failName;
    int reads = 0;
    bool failFinalRead = false;
    bool createNewAfterDrop = false;
    std::function<void(const QString&)> onDrop;
    Catalog read() override
    {
        ++reads;
        auto result = catalog;
        if (failFinalRead && reads > 1) result.error = "Connection lost";
        return result;
    }
    QString drop(const Database& item) override
    {
        dropped.append(item.name);
        if (onDrop) onDrop(item.name);
        if (item.name == failName) return "Database is in use";
        for (int i = 0; i < catalog.databases.size(); ++i)
            if (catalog.databases.at(i).id == item.id) { catalog.databases.removeAt(i); break; }
        if (createNewAfterDrop) {
            createNewAfterDrop = false;
            catalog.databases.append(database(90, "new_after_confirmation"));
        }
        return {};
    }
};
}
void runDatabaseCleanerTests()
{
    const QString host = QSysInfo::machineHostName().section('.', 0, 0);
    check(matchesLocalInstance(".", host, {}) && matchesLocalInstance(".\\TEST", host.toLower(), "test"),
        "local default and named server identities");
    check(!matchesLocalInstance(".", host + "-remote", {}) && !matchesLocalInstance(".\\TEST", host, "other")
        && !matchesLocalInstance(".", host, "TEST") && !matchesLocalInstance("192.168.1.211", host, {}),
        "a redirected endpoint cannot pass the local identity check");
    for (const auto& name : {"master", "tempdb", "model", "msdb", "MSSQLSYSTEMRESOURCE", "Distribution"}) {
        const auto item = database(10, name);
        check(!isUserDatabase(item) && dropSql(item).isEmpty(), "system names must never produce deletion SQL");
    }
    for (int id : {0, 1, 2, 3, 4, 32767})
        check(!isUserDatabase(database(id, "renamed")), "system IDs are protected regardless of name");
    auto distributor = database(8, "custom_replication_database");
    distributor.distributor = true;
    check(!isUserDatabase(distributor), "custom-named distribution database is protected");
    auto unusual = database(12, QString::fromUtf8(u8"账套']; DROP DATABASE [master];--%1"));
    const auto sql = dropSql(unusual);
    const QString sqlOutput = qEnvironmentVariable("CLEANUP_TEST_SQL_OUTPUT");
    if (!sqlOutput.isEmpty()) {
        QFile file(sqlOutput);
        check(file.open(QIODevice::WriteOnly), "open offline SQL parser fixture");
        file.write(sql.toUtf8());
    }
    check(sql.contains("账套'']; DROP DATABASE [master];--%1"), "SQL literals escape apostrophes and preserve percent placeholders");
    check(sql.contains("]]; DROP DATABASE [master]];--%1]"), "SQL identifier brackets are escaped");
    check(sql.contains("create_date=CONVERT(datetime,") && sql.contains("database_id=12")
        && sql.contains("is_distributor = 0"), "each batch rechecks identity and protected status");
    check(sql.contains("source_database_id IS NULL") && sql.contains("state=0"), "snapshot and offline deletion skip SINGLE_USER");
    check(sql.contains("END TRY BEGIN CATCH") && sql.contains("@access"), "failed drops restore original access mode");
    unusual.created = "bad date'; DROP DATABASE master;--";
    check(dropSql(unusual).isEmpty(), "invalid identity date rejected");

    Catalog confirmed;
    confirmed.server = "local-instance";
    confirmed.databases = {database(10, "source"), database(11, "snapshot", 10), database(12, "another")};
    FakeSession normal; normal.catalog = confirmed;
    auto result = removeSelected(normal, confirmed);
    check(normal.dropped == QStringList({"snapshot", "source", "another"}), "snapshots removed before their source");
    check(result.items.size() == 3 && result.remaining.isEmpty() && result.error.isEmpty(), "all drops verified by fresh catalog");
    FakeSession changed; changed.catalog = confirmed;
    changed.catalog.databases[0].created = "2026-09-17T09:31:00.123";
    result = removeSelected(changed, confirmed);
    check(changed.dropped.isEmpty() && !result.error.isEmpty(), "recreated same-name database blocks stale confirmation");
    FakeSession newDatabase; newDatabase.catalog = confirmed;
    newDatabase.catalog.databases.append(database(13, "new"));
    result = removeSelected(newDatabase, confirmed);
    check(newDatabase.dropped.size() == 3 && !newDatabase.dropped.contains("new")
        && result.remaining == QStringList({"new"}), "unselected new database remains untouched");
    Catalog selection = confirmed;
    selection.databases = {confirmed.databases.at(2)};
    FakeSession subset; subset.catalog = confirmed;
    result = removeSelected(subset, selection);
    check(subset.dropped == QStringList({"another"}) && result.remaining.size() == 2,
        "only explicitly selected database is deleted");
    Catalog emptySelection = confirmed; emptySelection.databases.clear();
    FakeSession empty; empty.catalog = confirmed;
    result = removeSelected(empty, emptySelection);
    check(empty.dropped.isEmpty() && !result.error.isEmpty(), "empty selection cannot fall back to deleting all");
    selection.databases = {confirmed.databases.at(0)};
    FakeSession sourceOnly; sourceOnly.catalog = confirmed;
    result = removeSelected(sourceOnly, selection);
    check(sourceOnly.dropped.isEmpty() && result.items.size() == 1 && !result.items.first().success,
        "unselected snapshot is never deleted implicitly with its source");
    selection.databases = {confirmed.databases.at(1)};
    FakeSession snapshotOnly; snapshotOnly.catalog = confirmed;
    result = removeSelected(snapshotOnly, selection);
    check(snapshotOnly.dropped == QStringList({"snapshot"}) && result.remaining.contains("source"),
        "selecting a snapshot preserves its source");
    selection.databases = {confirmed.databases.at(2)};
    FakeSession removed; removed.catalog = confirmed; removed.catalog.databases.removeLast();
    result = removeSelected(removed, selection);
    check(removed.dropped.isEmpty() && !result.error.isEmpty(), "missing selected database invalidates confirmation");
    FakeSession wrongServer; wrongServer.catalog = confirmed; wrongServer.catalog.server = "other";
    result = removeSelected(wrongServer, confirmed);
    check(wrongServer.dropped.isEmpty() && !result.error.isEmpty(), "server mismatch blocks all drops");
    FakeSession wrongLocal; wrongLocal.catalog = confirmed; wrongLocal.catalog.localInstance = ".\\SQL2008R2";
    result = removeSelected(wrongLocal, confirmed);
    check(wrongLocal.dropped.isEmpty() && !result.error.isEmpty(), "local endpoint mismatch blocks deletion even with matching server metadata");
    FakeSession named; named.catalog = confirmed; named.catalog.localInstance = ".\\SQL2008R2";
    result = removeSelected(named, named.catalog);
    check(result.error.isEmpty() && named.dropped.size() == 3, "named instance selection is retained through deletion");
    FakeSession wrongTarget; wrongTarget.catalog = confirmed; wrongTarget.catalog.target = Target::Server211;
    result = removeSelected(wrongTarget, confirmed);
    check(wrongTarget.dropped.isEmpty(), "target mismatch blocks all drops");
    FakeSession protectedPlan; protectedPlan.catalog = confirmed;
    protectedPlan.catalog.databases.append(distributor);
    result = removeSelected(protectedPlan, protectedPlan.catalog);
    check(protectedPlan.dropped.isEmpty(), "injected system entry rejects entire plan");
    FakeSession partial; partial.catalog = confirmed; partial.failName = "source";
    result = removeSelected(partial, confirmed);
    check(result.items.size() == 3 && !result.items[1].success && result.items[2].success
        && result.remaining == QStringList({"source"}), "one failure preserves result and continues later databases");
    FakeSession stopped; stopped.catalog = confirmed;
    bool cancel = false;
    result = removeSelected(stopped, confirmed, [&]() { return cancel; }, [&](const ItemResult&) { cancel = true; });
    check(result.stopped && stopped.dropped.size() == 1 && result.remaining.size() == 2, "stop waits for current drop then prevents later drops");
    FakeSession unreadable; unreadable.catalog = confirmed; unreadable.failFinalRead = true;
    result = removeSelected(unreadable, confirmed);
    check(!result.error.isEmpty(), "final verification failure never reports complete success");
    FakeSession lateAddition; lateAddition.catalog = confirmed; lateAddition.createNewAfterDrop = true;
    result = removeSelected(lateAddition, confirmed);
    check(!lateAddition.dropped.contains("new_after_confirmation") && result.remaining.size() == 1,
        "database created while deleting remains unapproved and is reported");
    // Exercise the workbench command handler without opening a real SQL connection.
    BakLocalCommands commands;
    bool replaced = false, offline = false;
    QStringList dropped;
    commands.m_discover = [] { return QStringList{".", ".\\TEST", ".\\test", "192.168.1.211"}; };
    commands.m_open = [&](const QString &endpoint) {
        check(endpoint == "." || endpoint == ".\\TEST", "remote or duplicate instance reached cleanup");
        auto session = std::make_unique<FakeSession>();
        session->catalog.localInstance = endpoint;
        session->catalog.server = "machine" + endpoint.mid(1);
        session->catalog.databases = {database(10,"books"),database(11,"snapshot",10)};
        if (endpoint != "." && replaced) session->catalog.databases[0].created = "2026-09-17T09:31:00.123";
        if (endpoint != "." && offline) session->catalog.error = "offline";
        session->onDrop = [&,endpoint](const QString &name) { dropped << endpoint + "/" + name; };
        return session;
    };
    const auto call = [&](QJsonObject request) {
        request["protocolVersion"] = LocalToolEndpoint::ProtocolVersion;
        QJsonObject response;
        QEventLoop loop;
        commands.dispatch(request,[&](const QJsonObject &value) { response = value; loop.quit(); });
        if (response.isEmpty()) {
            QTimer::singleShot(5000,&loop,&QEventLoop::quit);
            loop.exec();
        }
        check(!response.isEmpty(),"database command reply");
        return response.value(response.value("ok").toBool() ? "data" : "error").toObject();
    };
    const QJsonObject preview{{"action","cleanup_preview"}};
    const auto apply = [&](const QJsonObject &plan) {
        const auto job = call({{"action","cleanup_apply"},{"confirm",plan.value("confirm")}});
        check(!job.value("jobId").toString().isEmpty(),"cleanup job accepted");
        QEventLoop loop;
        QTimer poll;
        QObject::connect(&poll,&QTimer::timeout,&loop,[&]() { if (!commands.m_busy) loop.quit(); });
        poll.start(10);
        QTimer::singleShot(5000,&loop,&QEventLoop::quit);
        if (commands.m_busy) loop.exec();
        const auto result = call({{"action","cleanup_status"},{"jobId",job.value("jobId")}});
        check(result.value("finished").toBool(),"cleanup job completed");
        return result;
    };
    check(call({{"action","cleanup_apply"}}).value("code") == "invalid_confirmation","missing confirmation rejected");
    check(call({{"action","cleanup_preview"},{"instance","192.168.1.211"}}).value("code") == "invalid_request","no remote override");
    const auto plan = call(preview);
    check(plan.value("count").toInt() == 4 && plan.value("instances").toArray().size() == 2
        && !plan.value("confirm").toString().isEmpty() && dropped.isEmpty(),"read-only preview");
    replaced = true;
    check(apply(plan).value("status") == "failed" && dropped.isEmpty(),"change on second instance prevents all drops");
    check(call({{"action","cleanup_apply"},{"confirm",plan.value("confirm")}}).value("code") == "invalid_confirmation","token is single-use");
    const auto old = call(preview);
    const auto next = call(preview);
    check(call({{"action","cleanup_apply"},{"confirm",old.value("confirm")}}).value("code") == "invalid_confirmation","new preview replaces old token");
    const auto completed = apply(next);
    check(completed.value("status") == "succeeded" && completed.value("deleted").toInt() == 4
        && dropped == QStringList{"./snapshot","./books",".\\TEST/snapshot",".\\TEST/books"},"all local instances verified");
    offline = true;
    const auto partialPlan = call(preview);
    check(partialPlan.value("skipped").toInt() == 1 && partialPlan.value("count").toInt() == 2
        && apply(partialPlan).value("status") == "partial","skipped instance never reported as cleared");
    std::puts("PASS: database cleanup commands, preview binding, multi-instance preflight and verification");
    std::puts("PASS: database cleanup offline workflow, system protection, stale plans, snapshots, failures, cancellation and SQL escaping");
}

void runU8CleanupTests()
{
    using Restore = U8BackupRestorer;
    check(Restore::controlSchemaSql().count("[U8_CONTROL_SCHEMA]") == 4,
        "both missing columns and extra required fields have explicit conflict markers");
    enum class Case { Cancel, Accept, Changed, Added, Failed, LateAddition, Stop, BackupChanged,
        OtherError, Remote, WrongServer, ScanFailed, VerifyFailed, RestoreFailed };
    const auto run = [](Case scenario) {
        U8RestoreWidget widget;
        widget.setStyleSheet(WorkspaceArt::defaultStyleSheet());
        const QString endpoint = scenario == Case::Remote ? "192.168.1.211" : ".\\U8TEST";
        const QString server = "machine\\U8TEST";
        if (widget.m_target->findData(endpoint) == -1) widget.m_target->addItem("test", endpoint);
        widget.m_target->setCurrentIndex(widget.m_target->findData(endpoint));
        widget.m_analysis.success = true;
        widget.m_analysis.server.name = server;
        widget.m_analysis.targetServer = endpoint;
        widget.m_analysis.preparedPath = "staged.bak";
        widget.m_analysis.sets = {{1, "UFDATA_001_2002"}, {2, "UFMeta_001"}};
        widget.m_dataDirectory->setText("data");
        widget.m_logDirectory->setText("logs");
        widget.m_table->setRowCount(2);
        for (int i = 0; i < 2; ++i) {
            auto* select = new QTableWidgetItem();
            select->setCheckState(i == 0 ? Qt::Checked : Qt::Unchecked);
            widget.m_table->setItem(i, 0, select);
            widget.m_table->setItem(i, 3, new QTableWidgetItem(i == 0 ? "UFDATA_002_2002" : "UFMeta_002"));
        }
        widget.setBusy(false);
        int attempts = 0, opened = 0, prompts = 0, restored = 0, finished = 0;
        QStringList deleted;
        widget.m_openLocal = [&](const QString& target) {
            check(target == ".\\U8TEST", "only the selected local instance is inspected");
            ++opened;
            auto session = std::make_unique<FakeSession>();
            session->catalog.localInstance = target;
            session->catalog.server = scenario == Case::WrongServer ? "another" : server;
            session->catalog.databases = {database(10, "UFSystem"), database(11, "other"), database(12, "snapshot", 11)};
            if (scenario == Case::ScanFailed) session->catalog.error = "cannot enumerate";
            if (scenario == Case::VerifyFailed) session->failFinalRead = true;
            if (opened == 2 && scenario == Case::Changed) session->catalog.databases[1].id = 20;
            if (opened == 2 && scenario == Case::Added) session->catalog.databases.append(database(13, "new"));
            if (scenario == Case::Failed) session->failName = "other";
            if (scenario == Case::LateAddition) session->createNewAfterDrop = true;
            session->onDrop = [&](const QString& name) {
                deleted << name;
                if (scenario == Case::Stop) widget.m_stop->store(true);
            };
            return session;
        };
        widget.m_restore = [&](const T3SqlConnection& options, const T3BackupAnalysis& analysis,
            const QVector<T3RestoreSelection>& selected, const QString& data, const QString& logs,
            const Restore::Cancel&, const Restore::Progress&, const QString& control, const Restore::SchemaConflict& conflict) {
            ++attempts;
            check(options.server == endpoint && analysis.preparedPath == "staged.bak" && data == "data"
                && logs == "logs" && control == "UFSystem" && selected.size() == 1
                && selected.first().targetDatabase == "UFDATA_002_2002", "retry retains backup, selection, rename and directories");
            T3RestoreResult result;
            if (scenario == Case::OtherError || (scenario == Case::BackupChanged && attempts == 2)) {
                result.error = "unrelated failure";
                return result;
            }
            result.error = "schema mismatch";
            if (conflict(server, &result.error)) {
                check(attempts == 2 && deleted == QStringList{"snapshot","UFSystem","other"},
                    "resume only after all approved databases have been deleted, snapshots first");
                ++restored;
                if (scenario == Case::RestoreFailed) { result.error = "restore failure after cleanup"; return result; }
                result.error.clear();
                result.items.append({selected.first().targetDatabase, true, true});
            }
            return result;
        };
        QEventLoop loop;
        QTimer poll;
        QObject::connect(&poll, &QTimer::timeout, &loop, [&]() {
            auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (!dialog) return;
            auto* buttons = dialog->findChild<QDialogButtonBox*>();
            auto* list = dialog->findChild<QPlainTextEdit*>();
            QString text;
            for (auto* label : dialog->findChildren<QLabel*>()) text += label->text();
            check(++prompts == 1 && !widget.m_target->isEnabled() && !widget.m_restoreButton->isEnabled()
                && text.contains(server) && text.contains(endpoint) && text.contains(QStringLiteral("永久删除"))
                && text.contains("3 ") && list && list->isReadOnly() && list->toPlainText().contains("UFSystem")
                && list->toPlainText().contains("other") && list->toPlainText().contains(QStringLiteral("【快照】snapshot"))
                && buttons && buttons->buttonRole(qobject_cast<QPushButton*>(dialog->focusWidget())) == QDialogButtonBox::RejectRole,
                "U8 prompt locks target, lists exact scope and defaults to cancel");
            if (scenario == Case::Cancel) {
                const auto output = QCoreApplication::arguments().value(1);
                if (!output.isEmpty())
                    check(dialog->grab().save(output + "/u8-cleanup-confirmation.png"), "save U8 cleanup prompt");
                dialog->reject();
                return;
            }
            for (auto* button : buttons->buttons())
                if (buttons->buttonRole(button) == QDialogButtonBox::DestructiveRole) { button->click(); return; }
            qFatal("missing explicit clear and restore action");
        });
        QObject::connect(&widget, &U8RestoreWidget::operationFinished, &loop, [&](bool success) {
            ++finished;
            check(success == (scenario == Case::Accept), "only complete cleanup and restore succeeds");
            loop.quit();
        });
        QTimer::singleShot(10000, &loop, []() { qFatal("U8 cleanup timed out"); });
        poll.start(5);
        widget.m_restoreButton->click();
        loop.exec();
        const bool prompt = scenario != Case::OtherError && scenario != Case::Remote && scenario != Case::WrongServer
            && scenario != Case::ScanFailed;
        check(prompts == int(prompt) && attempts == (prompt && scenario != Case::Cancel ? 2 : 1)
            && restored == int(scenario == Case::Accept || scenario == Case::RestoreFailed) && finished == 1 && !widget.m_worker
            && widget.m_target->isEnabled() && widget.m_restoreButton->isEnabled(), "one confirmation and final completion");
        if (scenario == Case::VerifyFailed || scenario == Case::RestoreFailed)
            check(deleted.size() == 3 && widget.m_log->toPlainText().contains(
                scenario == Case::VerifyFailed ? "Connection lost" : "restore failure after cleanup"), "no second cleanup on failure");
        else if (scenario == Case::Failed || scenario == Case::LateAddition || scenario == Case::Stop)
            check(widget.m_log->toPlainText().contains(QStringLiteral("剩余数据库"))
                && deleted.size() == (scenario == Case::Stop ? 1 : 3), "partial cleanup stops restoration and reports remaining databases");
        else if (scenario != Case::Accept)
            check(deleted.isEmpty(), "no deletion on cancel, stale catalog, unrelated failure or remote target");
    };
    for (auto scenario : {Case::Cancel, Case::Accept, Case::Changed, Case::Added, Case::Failed, Case::LateAddition,
        Case::Stop, Case::BackupChanged, Case::OtherError, Case::Remote, Case::WrongServer, Case::ScanFailed,
        Case::VerifyFailed, Case::RestoreFailed}) run(scenario);
    std::puts("PASS: U8 local cleanup prompt, cancellation, scope changes, failures and verified restore continuation");
}

void runDatabaseCleanupWidgetTests()
{
    runU8CleanupTests();
    DatabaseCleanupWidget widget;
    Catalog catalog;
    catalog.server = "offline-test-instance";
    catalog.databases = {database(10, "keep_this_database"), database(11, "delete_this_database"), database(12, "another_database")};
    check(!widget.m_selectAll->isEnabled(), "select all initially disabled");
    widget.displayCatalog(catalog);
    check(widget.selectedCatalog().databases.isEmpty() && !widget.m_delete->isEnabled(), "fresh list defaults to no selection");
    widget.m_table->item(1, 0)->setCheckState(Qt::Checked);
    check(widget.m_delete->isEnabled() && widget.selectedCatalog().databases.size() == 1
        && widget.selectedCatalog().databases.first().id == 11, "row checkbox builds selected-only plan");
    check(widget.m_selection->text().contains("1 / 3"), "selected count tracks row changes");
    widget.m_selectAll->click();
    check(widget.selectedCatalog().databases.size() == 3
        && widget.m_selectAll->text() == QString::fromUtf8(u8"取消全选"), "select all completes partial selection");
    widget.m_table->item(0, 0)->setCheckState(Qt::Unchecked);
    check(widget.selectedCatalog().databases.size() == 2
        && widget.m_selectAll->text() == QString::fromUtf8(u8"全选"), "individual deselection restores select-all action");
    widget.m_selectAll->click();
    widget.m_selectAll->click();
    check(widget.selectedCatalog().databases.isEmpty() && !widget.m_delete->isEnabled(), "cancel all clears every checkbox");
    widget.m_table->item(1, 0)->setCheckState(Qt::Checked);
    widget.setBusy(true);
    check(!widget.m_selectAll->isEnabled() && !widget.m_delete->isEnabled()
        && !(widget.m_table->item(1, 0)->flags() & Qt::ItemIsUserCheckable), "selection cannot change during deletion");
    widget.setBusy(false);
    bool confirmedDialogSeen = false;
    QTimer::singleShot(0, [&]() {
        auto* dialog = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        check(dialog && dialog->detailedText() == "delete_this_database", "confirmation contains only checked database names");
        confirmedDialogSeen = true;
        dialog->reject();
    });
    widget.m_delete->click();
    check(confirmedDialogSeen && !widget.m_worker && widget.m_loaded, "cancel leaves selection intact and starts no deletion");
    const QString screenshotDir = QCoreApplication::arguments().value(1);
    if (!screenshotDir.isEmpty()) {
        QDir().mkpath(screenshotDir);
        widget.setStyleSheet(WorkspaceArt::defaultStyleSheet());
        widget.setAttribute(Qt::WA_DontShowOnScreen);
        widget.resize(1000, 700);
        widget.show();
        QApplication::processEvents();
        check(widget.grab().save(screenshotDir + "/cleanup-selected.png"), "save selected-databases UI screenshot");
    }
    widget.displayCatalog(catalog);
    check(widget.selectedCatalog().databases.isEmpty(), "refresh clears previous selection");
    widget.m_table->item(0, 0)->setCheckState(Qt::Checked);
    int namedIndex = widget.m_target->findData(QStringLiteral(".\\SQL2008R2"));
    if (namedIndex < 0) { widget.m_target->addItem("test local instance", QStringLiteral(".\\SQL2008R2")); namedIndex = widget.m_target->count() - 1; }
    widget.m_target->setCurrentIndex(namedIndex);
    check(widget.m_table->rowCount() == 0 && !widget.m_selectAll->isEnabled() && !widget.m_delete->isEnabled(),
        "switching target invalidates checked rows");
    catalog.databases.clear();
    widget.displayCatalog(catalog);
    check(!widget.m_selectAll->isEnabled() && !widget.m_delete->isEnabled(), "empty catalog disables selection actions");
    widget.m_target->setCurrentIndex(widget.m_target->findData("192.168.1.211"));
    check(widget.m_target->currentData().toString() == "192.168.1.211", "test starts on remote selection");
    QStringList opened, dropped;
    bool stopAfterFirst = false;
    widget.m_discoverLocal = []() {
        return QStringList{".", ".\\TEST", ".\\test", ".\\OFFLINE", ".\\EMPTY", "192.168.1.211", ""};
    };
    widget.m_openLocal = [&](const QString& endpoint) {
        opened.append(endpoint);
        auto session = std::make_unique<FakeSession>();
        session->catalog.localInstance = endpoint;
        session->catalog.server = "machine" + endpoint.mid(1);
        if (endpoint == ".\\OFFLINE") session->catalog.error = "unavailable";
        else if (endpoint != ".\\EMPTY") session->catalog.databases = {database(10, "same_name")};
        if (endpoint == ".\\TEST") session->failName = "same_name";
        session->onDrop = [&, endpoint](const QString& name) {
            dropped << endpoint + "/" + name;
            if (stopAfterFirst) widget.m_cancel->store(true);
        };
        return session;
    };
    auto runBatch = [&](bool accept, bool expectDialog) {
        opened.clear();
        dropped.clear();
        QEventLoop loop;
        QTimer poll;
        bool seen = false;
        QObject::connect(&poll, &QTimer::timeout, [&]() {
            if (auto* dialog = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
                check(!seen && expectDialog && dialog->text().contains("2 个本地实例")
                    && dialog->text().contains(".\\OFFLINE") && dialog->detailedText().count("same_name") == 2
                    && !dialog->detailedText().contains("192.168.1.211"), "one local-only confirmation with skipped instances");
                check(dialog->defaultButton() == dialog->escapeButton() && dialog->buttonRole(dialog->defaultButton()) == QMessageBox::RejectRole,
                    "cancel is the safe default");
                seen = true;
                for (auto* button : dialog->buttons()) {
                    if (dialog->buttonRole(button) == (accept ? QMessageBox::DestructiveRole : QMessageBox::RejectRole)) {
                        button->click();
                        break;
                    }
                }
            } else if (!widget.m_busy) loop.quit();
        });
        QTimer::singleShot(10000, &loop, []() { qFatal("local cleanup timed out"); });
        widget.m_clearLocal->click();
        check(!widget.m_clearLocal->isEnabled() && !widget.m_target->isEnabled() && widget.m_stop->isEnabled(),
            "batch locks controls and allows stop during scan");
        poll.start(5);
        loop.exec();
        check(seen == expectDialog && !widget.m_worker && widget.m_clearLocal->isEnabled() && !widget.m_delete->isEnabled(),
            "batch leaves no active worker or reusable selection");
    };
    const QStringList localEndpoints = {".", ".\\TEST", ".\\OFFLINE", ".\\EMPTY"};
    runBatch(false, true);
    check(opened == localEndpoints && dropped.isEmpty(), "cancel never reopens sessions or drops databases");
    runBatch(true, true);
    check(opened == localEndpoints + QStringList({".", ".\\TEST"})
        && dropped == QStringList({"./same_name", ".\\TEST/same_name"}), "only confirmed nonempty local instances are reopened");
    check(widget.m_table->item(0, 3)->text() == QStringLiteral("已删除")
        && widget.m_table->item(1, 3)->text().contains("in use") && widget.m_table->item(2, 3)->text().contains("unavailable")
        && widget.m_status->text().contains(QStringLiteral("1 个实例读取失败")),
        "identical names on different instances have independent results");
    stopAfterFirst = true;
    runBatch(true, true);
    check(opened == localEndpoints + QStringList({"."}) && dropped.size() == 1
        && widget.m_table->item(1, 3)->text() == QStringLiteral("未执行"), "stop prevents opening later instances");
    widget.m_discoverLocal = []() { return QStringList{".\\EMPTY", ".\\OFFLINE"}; };
    runBatch(false, false);
    check(opened.size() == 2 && dropped.isEmpty() && widget.m_table->rowCount() == 2,
        "empty and unreachable instances are reported without a deletion prompt");
    widget.m_discoverLocal = []() { return QStringList{"192.168.1.211"}; };
    runBatch(false, false);
    check(opened.isEmpty() && dropped.isEmpty(), "no local instances never falls back to remote or default");
    widget.m_target->setCurrentIndex(namedIndex);
    check(!widget.m_selectAll->isHidden() && widget.m_table->horizontalHeaderItem(1)->text() == QStringLiteral("状态"),
        "switching back to a single instance restores the selection table");
    std::puts("PASS: local bulk cleanup, remote exclusion, skipped instances, same names, confirmation and cancellation");
    std::puts("PASS: database selection UI, select all, deselect all, selection count, confirmation scope, cancel, busy and refresh");
}
