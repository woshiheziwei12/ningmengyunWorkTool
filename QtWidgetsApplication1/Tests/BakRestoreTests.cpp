#include "Common/BakBackupRestorer.h"
#include "Common/LixinBackupConverter.h"
#include "Common/BakLocalCommands.h"
#include "Common/LemonWorkToolPaths.h"
#include "Common/LocalToolEndpoint.h"
#include "Common/SqlBackupCompatibility.h"
#include "Common/SqlServer211.h"
#include "Common/RestorePreferences.h"
#include "BakRestoreWidget.h"
#include "BackupRestoreWidget.h"
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QProcess>
#include <QRegularExpression>
#include <QScrollArea>
#include <QSet>
#include <QSignalBlocker>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTimer>
#include <QUuid>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace {
void checkBak(bool condition, const char* message)
{ if (!condition) qFatal("BakRestore: %s", message); }

void writeFixture(const QString& path, const QByteArray& bytes = "not a SQL backup")
{
    checkBak(QDir().mkpath(QFileInfo(path).absolutePath()), "create fixture directory");
    QFile file(path);
    checkBak(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size(), "write fixture");
}

BakBackupEntry entry(const QString& path, const QString& database, int position = 1)
{
    BakBackupEntry value;
    value.sourcePath = path;
    value.softwareVersionBuild = 1601;
    value.compatibilityLevel = 100;
    value.backupType = 1;
    value.backupTypeDescription = "Database";
    value.mediaFamilyCount = 1;
    value.analysis.success = true;
    value.analysis.preparedPath = path;
    value.analysis.preparedServer = ".";
    value.analysis.targetServer = ".";
    value.analysis.server.name = "test-local";
    value.analysis.server.version = "16.0.1000.6";
    value.analysis.server.databaseVersion = 957;
    value.analysis.server.dataDirectory = "D:/isolated-test/data";
    value.analysis.server.logDirectory = "D:/isolated-test/log";
    T3BackupSet backup;
    backup.position = position;
    backup.databaseName = database;
    backup.backupDate = "2026-07-24 17:11:00";
    backup.backupSetId = QUuid::createUuid().toString();
    backup.softwareVersionMajor = 13;
    backup.softwareVersionMinor = 0;
    backup.databaseVersion = 852;
    value.analysis.sets.append(backup);
    return value;
}

QByteArray fileHash(const QString& path)
{
    QFile file(path);
    checkBak(file.open(QIODevice::ReadOnly), "open original sample for checksum");
    QCryptographicHash digest(QCryptographicHash::Sha256);
    checkBak(digest.addData(&file), "hash original sample");
    return digest.result();
}

QString tableText(const QTableWidget* table, int row, int column)
{ const auto* item = table->item(row, column); return item ? item->text() : QString(); }

void requireIntegration(bool condition, const QString& message)
{ if (!condition) throw message.isEmpty() ? QStringLiteral("SQL integration assertion failed") : message; }

// Exercises the real CLI over the same per-user pipe lock as the workbench.
void runBakCliIntegration(const QString &cli, const QString &directory, const QString &backup, const QString &target)
{
    const bool testPaths = QStandardPaths::isTestModeEnabled();
    QStandardPaths::setTestModeEnabled(false);
    const QString data = LemonWorkToolPaths::userDataDirectory();
    QStandardPaths::setTestModeEnabled(testPaths);
    BakLocalCommands commands;
    LocalToolServer server([&commands](const QJsonObject &request, LocalToolServer::Reply reply) {
        commands.dispatch(request, std::move(reply));
    }, 90000, LocalToolServer::error("read_timeout", "Fixture request timed out"));
    requireIntegration(!data.isEmpty() && server.start(LocalToolEndpoint::name("Bak"), QDir(data).filePath("DesktopBridge")),
        "CLI fixture requires the BAK workbench pipe to be free: " + server.errorText());

    const auto call = [&](const QStringList &arguments, int expectedExit = 0) {
        QProcess process;
        QEventLoop wait;
        QTimer timer;
        timer.setSingleShot(true);
        QObject::connect(&timer, &QTimer::timeout, &wait, &QEventLoop::quit);
        QObject::connect(&process, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), &wait, &QEventLoop::quit);
        process.start(cli, arguments);
        requireIntegration(process.waitForStarted(5000), "Unable to start the released CLI");
        if (process.state() != QProcess::NotRunning) {
            timer.start(95000);
            wait.exec();
        }
        if (process.state() != QProcess::NotRunning) {
            process.kill();
            process.waitForFinished(5000);
            requireIntegration(false, "CLI command timed out: " + arguments.join(' '));
        }
        const auto output = process.readAllStandardOutput();
        requireIntegration(process.exitStatus() == QProcess::NormalExit && process.exitCode() == expectedExit,
            "Unexpected CLI exit: " + QString::fromUtf8(output) + QString::fromUtf8(process.readAllStandardError()));
        const auto reply = QJsonDocument::fromJson(output).object();
        requireIntegration(reply.value("ok").isBool() && reply.value("ok").toBool() == (expectedExit == 0),
            "CLI did not return the expected JSON response");
        return reply;
    };

    const QByteArray before = fileHash(backup);
    const auto inventory = call({"bak", "inspect", "--input", directory, "--staging-dir", directory, "--timeout-ms", "85000"})
        .value("data").toObject();
    const QString catalog = inventory.value("catalogId").toString();
    int second = 0;
    int unreadable = 0;
    const auto rows = inventory.value("entries").toArray();
    for (const auto &value : rows) {
        const auto row = value.toObject();
        if (!row.value("restorable").toBool()) ++unreadable;
        if (QFileInfo(row.value("input").toString()).fileName() == QFileInfo(backup).fileName()
            && row.value("position").toInt() == 2 && row.value("restorable").toBool())
            second = row.value("set").toInt();
    }
    requireIntegration(!catalog.isEmpty() && rows.size() == 4 && unreadable == 1 && second > 0,
        "CLI inventory did not preserve each position and the unreadable backup");
    const QStringList restore{"bak", "restore", "--catalog-id", catalog, "--set", QString::number(second),
        "--database", target, "--wait"};
    const auto nonLocal = call(restore + QStringList{"--instance", "192.0.2.1"}, 1);
    requireIntegration(nonLocal.value("error").toObject().value("code") == QJsonValue("INVALID_SQL_INSTANCE"),
        "CLI accepted a non-local SQL target");
    const auto done = call(restore + QStringList{"--instance", "."}).value("data").toObject();
    const auto items = done.value("items").toArray();
    requireIntegration(done.value("status") == QJsonValue("succeeded") && !done.value("jobId").toString().isEmpty()
        && items.size() == 1 && items.at(0).toObject().value("databaseRestored").toBool(),
        "The selected backup set did not restore");
    const auto duplicate = call(restore + QStringList{"--instance", "."}, 5).value("error").toObject();
    requireIntegration(duplicate.value("code") == QJsonValue("BAK_RESTORE_FAILED")
        && duplicate.value("details").toObject().value("items").toArray().isEmpty(),
        "The same destination was not rejected during preflight");
    const auto status = call({"bak", "status", "--job-id", done.value("jobId").toString()}).value("data").toObject();
    requireIntegration(status.value("status") == QJsonValue("succeeded") && fileHash(backup) == before,
        "The previous job or original backup changed");
}

// Creates only synthetic fixtures on a local instance. Customer backups never enter this path.
void runBakIntegration()
{
    if (qEnvironmentVariable("BAK_RESTORE_INTEGRATION") != "1") return;
    const QString token=QUuid::createUuid().toString(QUuid::Id128);
    const QString sourceA="BakTest_"+token+"_SourceA", sourceB="BakTest_"+token+"_SourceB";
    const QString targetA="BakTest_"+token+"_RestoredA", targetB="BakTest_"+token+"_RestoredB";
    const QString targetSecond="BakTest_"+token+"_Snapshot2", targetRejected="BakTest_"+token+"_Rejected";
    const QString targetCli="BakTest_"+token+"_Cli";
    const QStringList names{sourceA,sourceB,targetA,targetB,targetSecond,targetRejected,targetCli};
    const auto lit=T3BackupRestorer::quoteLiteral;
    const auto ident=T3BackupRestorer::quoteIdentifier;
    T3SqlConnection options; options.server=".";
    const auto drivers=T3BackupRestorer::availableDrivers();
    checkBak(!drivers.isEmpty(), "integration requires an installed SQL ODBC driver"); options.driver=drivers.first();
    T3ServerInfo server; QString error;
    checkBak(T3BackupRestorer::testConnection(options,&server,&error),qPrintable(error));
    const QString stagingRoot=qEnvironmentVariable("BAK_RESTORE_STAGING");
    checkBak(!stagingRoot.isEmpty() && QDir(stagingRoot).exists(), "integration requires an explicit SQL-readable staging root");
    QTemporaryDir backupDirectory(QDir(stagingRoot).filePath("BakIntegration_XXXXXX"));
    checkBak(backupDirectory.isValid(), "create isolated integration backup directory");
    const QString backupA=backupDirectory.filePath("multiple-snapshots.bak");
    const QString backupB=backupDirectory.filePath("second-database.BAK");
    const QString connectionName="BakIntegration_"+token;
    QSqlDatabase db=QSqlDatabase::addDatabase("QODBC",connectionName);
    db.setConnectOptions("SQL_ATTR_LOGIN_TIMEOUT=8;SQL_ATTR_CONNECTION_TIMEOUT=15");
    db.setDatabaseName(T3BackupRestorer::connectionString(options));
    checkBak(db.open(),qPrintable(db.lastError().text()));
    struct OwnedDatabase { int id=0; QString created; QStringList files; };
    QMap<QString,OwnedDatabase> owned;
    bool namesReserved=false;
    QString failure,cleanupFailure;
    const auto execute=[&](const QString& sql) {
        QSqlQuery query(db);
        if(!query.exec(sql)) throw query.lastError().text();
        do { while(query.next()) {} } while(query.nextResult());
        if(query.lastError().isValid()) throw query.lastError().text();
    };
    const auto exists=[&](const QString& name) {
        QSqlQuery query(db);
        requireIntegration(query.exec("SELECT DB_ID("+lit(name)+")") && query.next(),query.lastError().text());
        return !query.value(0).isNull();
    };
    const auto observe=[&](const QString& name) {
        QSqlQuery query(db); OwnedDatabase result;
        requireIntegration(query.exec("SELECT database_id,CONVERT(nvarchar(23),create_date,126) FROM sys.databases WHERE name="+lit(name)),query.lastError().text());
        if(!query.next()) return result;
        result.id=query.value(0).toInt(); result.created=query.value(1).toString(); query.finish();
        requireIntegration(query.exec("SELECT physical_name FROM sys.master_files WHERE database_id="+QString::number(result.id)+" ORDER BY file_id"),query.lastError().text());
        while(query.next())result.files.append(query.value(0).toString());
        requireIntegration(!query.lastError().isValid(),query.lastError().text());
        return result;
    };
    const auto capture=[&]() {
        if(!namesReserved)return;
        for(const auto& name:names) if(!owned.contains(name)) {
            const auto database=observe(name);
            if(database.id>0) {
                owned.insert(name,database);
                qInfo().noquote()<<"BAK_TEST_OWNED:"<<name<<"id="<<database.id
                    <<"created="<<database.created<<"files="<<database.files.join(" | ");
            }
        }
    };
    const auto cleanup=[&]() {
        try {
            capture();
            for(auto it=owned.cbegin();it!=owned.cend();++it) {
                const auto current=observe(it.key());
                if(current.id==0)continue;
                requireIntegration(current.id==it->id && current.created==it->created
                    && !current.files.isEmpty() && current.files==it->files,
                    "Test database ownership changed; retained "+it.key());
                execute("USE master; DROP DATABASE "+ident(it.key())+";");
                requireIntegration(!exists(it.key()),"Test cleanup did not remove "+it.key());
            }
        } catch(const QString& message) { cleanupFailure=message; }
    };
    try {
        for(const auto& name:names)requireIntegration(!exists(name),"Random test database already exists: "+name);
        namesReserved=true;
        const auto createSource=[&](const QString& name,const QString& suffix) {
            const QString data=QDir::toNativeSeparators(QDir(server.dataDirectory).filePath("BakFixture_"+token+suffix+".mdf"));
            const QString log=QDir::toNativeSeparators(QDir(server.logDirectory).filePath("BakFixture_"+token+suffix+".ldf"));
            requireIntegration(!QFileInfo::exists(data) && !QFileInfo::exists(log),"Random SQL fixture files already exist");
            execute("CREATE DATABASE "+ident(name)+" ON PRIMARY (NAME=N'BakFixtureData',FILENAME="+lit(data)
                +") LOG ON (NAME=N'BakFixtureLog',FILENAME="+lit(log)+");");
            capture();
            execute("USE "+ident(name)+"; CREATE TABLE dbo.Probe(Id int PRIMARY KEY,Marker nvarchar(50)); "
                "INSERT INTO dbo.Probe VALUES(1,N'first'),(2,N'keep'); USE master;");
        };
        createSource(sourceA,"A"); createSource(sourceB,"B");
        execute("BACKUP DATABASE "+ident(sourceA)+" TO DISK="+lit(backupA)+" WITH INIT,COPY_ONLY,CHECKSUM;");
        execute("USE "+ident(sourceA)+"; UPDATE dbo.Probe SET Marker=N'second' WHERE Id=1; USE master;");
        execute("BACKUP DATABASE "+ident(sourceA)+" TO DISK="+lit(backupA)+" WITH NOINIT,COPY_ONLY,CHECKSUM;");
        execute("BACKUP DATABASE "+ident(sourceB)+" TO DISK="+lit(backupB)+" WITH INIT,COPY_ONLY,CHECKSUM;");
        writeFixture(backupDirectory.filePath("broken.bak"),"TAPE-broken-fixture");
        const auto progress=[](const QString& text) { qInfo().noquote()<<"BAK_INTEGRATION:"<<text; };
        auto batch=BakBackupRestorer::read({options},backupDirectory.path(),backupDirectory.path(),{},progress);
        int indexA=-1,indexB=-1,indexSecond=-1,errorRows=0;
        for(int index=0;index<batch.entries.size();++index) {
            const auto& row=batch.entries[index];
            if(!row.readError.isEmpty()){++errorRows;continue;}
            requireIntegration(row.analysis.sets.size()==1,"One visible row is required per backup set");
            const auto& set=row.analysis.sets.first();
            if(QFileInfo(row.sourcePath).fileName()=="multiple-snapshots.bak") {
                if(set.position==1)indexA=index; if(set.position==2)indexSecond=index;
            } else if(QFileInfo(row.sourcePath).fileName()=="second-database.BAK")indexB=index;
        }
        requireIntegration(batch.entries.size()==4 && indexA>=0 && indexSecond>=0 && indexB>=0 && errorRows==1,
            "Real multi-position BAK and independent bad file must all remain visible");
        batch=BakBackupRestorer::validateTarget(batch,options,backupDirectory.path(),{},progress);
        requireIntegration(batch.entries[indexA].analysis.success && batch.entries[indexB].analysis.success
            && batch.entries[indexSecond].analysis.success,"All complete synthetic backups validate on local target");
        const auto restore=[&](const BakBackupBatch& analysis,const QVector<BakRestoreSelection>& selected,
            const BakBackupRestorer::Cancel& cancel=BakBackupRestorer::Cancel()) {
            auto result=BakBackupRestorer::restore(options,analysis,selected,server.dataDirectory,server.logDirectory,cancel,progress);
            capture(); return result;
        };
        auto result=restore(batch,{{indexA,targetRejected}},[](){return true;});
        requireIntegration(result.stopped && !exists(targetRejected),"Cancelled restore must create no database");
        auto changed=batch; changed.entries[indexA].analysis.sets[0].backupSetId="stale-guid";
        result=restore(changed,{{indexA,targetRejected}});
        requireIntegration(!result.error.isEmpty() && !exists(targetRejected),"Changed backup-set identity must fail before restore");
        result=restore(batch,{{indexA,targetRejected},{indexB,sourceB}});
        requireIntegration(!result.error.isEmpty() && !exists(targetRejected),"Existing later target must reject the whole plan before first restore");
        result=restore(batch,{{indexA,targetA},{indexB,targetB}});
        requireIntegration(result.error.isEmpty() && result.items.size()==2
            && result.items[0].success && result.items[1].success,
            "Two different files at position one must restore successfully: "+result.error);
        result=restore(batch,{{indexSecond,targetSecond}});
        requireIntegration(result.error.isEmpty() && result.items.size()==1 && result.items[0].success,
            "An explicitly selected second backup set must restore successfully: "+result.error);
        const auto marker=[&](const QString& name) {
            QSqlQuery query(db);
            requireIntegration(query.exec("SELECT Marker FROM "+ident(name)+".dbo.Probe WHERE Id=1") && query.next(),query.lastError().text());
            return query.value(0).toString();
        };
        requireIntegration(marker(targetA)=="first" && marker(targetB)=="first" && marker(targetSecond)=="second",
            "Restored data must correspond to the chosen file and backup position");
        result=restore(batch,{{indexA,targetA}});
        requireIntegration(!result.error.isEmpty() && marker(targetA)=="first","A repeat restore must preserve the existing database");
        qInfo()<<"PASS: BAK real multi-file restore, backup positions, preflight collisions, cancellation, identity checks and exact restored data";
        const QString cli = qEnvironmentVariable("BAK_RESTORE_CLI");
        if (!cli.isEmpty()) {
            runBakCliIntegration(cli, backupDirectory.path(), backupA, targetCli);
            capture();
            requireIntegration(marker(targetCli) == "second", "CLI restored the wrong SQL backup position");
            qInfo()<<"PASS: BAK CLI named pipe, inventory, local target guard, position 2, status, name collision and original hash";
        }
    } catch(const QString& message) { failure=message; }
    catch(...) { failure="Unexpected exception in isolated BAK integration"; }
    cleanup();
    db.close(); db=QSqlDatabase(); QSqlDatabase::removeDatabase(connectionName);
    if(!cleanupFailure.isEmpty())failure+="; CLEANUP: "+cleanupFailure;
    checkBak(failure.isEmpty(),qPrintable(failure));
    qInfo()<<"PASS: BAK integration owned databases removed; synthetic backup directory released";
}
}

void runSudaSdfTests();
void runBakRestoreTests()
{
    runSudaSdfTests();
    const T3BackupSet year1{1,"UFDATA_001_2024"}, year2{2,"UFData_001_2025"};
    checkBak(PlatformBackupRestore::canGroupT3Years({year1,year2}), "group same T3 account across years");
    checkBak(!PlatformBackupRestore::canGroupT3Years({year1})
        && !PlatformBackupRestore::canGroupT3Years({year1,{2,"UFData_001_2024"}})
        && !PlatformBackupRestore::canGroupT3Years({year1,{2,"UFData_002_2025"}})
        && !PlatformBackupRestore::canGroupT3Years({year1,{2,"UFSystem"}}),
        "never auto-group duplicates, mixed accounts or invalid rows");
    {
        QTemporaryDir temp;
        checkBak(temp.isValid(), "LBK temp");
        const auto file = temp.filePath("bad.LBK");
        for (const auto& bytes : {QByteArray("not LBK"), QByteArray::fromHex("7a6c7801ffffffff"),
                 QByteArray::fromHex("7a6c78010c000000") + "ZTGL.SET|1\r\nx"}) {
            writeFixture(file, bytes);
            const auto result = LixinBackup::convert(file, temp.path());
            checkBak(!result.error.isEmpty() && !QFileInfo::exists(temp.filePath("bad_MDB")), "invalid LBK never published");
        }
    }
    // Opt-in UI regression. The caller supplies a fresh test prefix and owns its SQL cleanup.
    const QString sudaSample = qEnvironmentVariable("SUDA_GUI_TEST_SAMPLE");
    if (!sudaSample.isEmpty()) {
        const QString instance = qEnvironmentVariable("SUDA_GUI_TEST_INSTANCE");
        const bool readOnly = qEnvironmentVariableIntValue("SUDA_GUI_TEST_READ_ONLY") == 1;
        const QString prefix = qEnvironmentVariable("SUDA_GUI_TEST_PREFIX");
        const QString expected = qEnvironmentVariable("SUDA_GUI_TEST_EDITION");
        checkBak(T3BackupRestorer::isLocalServer(instance) && (readOnly ||
            (QRegularExpression("^SudaGuiTest[0-9a-f]{32}$").match(prefix).hasMatch() && (expected == "standard" || expected == "pro" || expected == "5000"))),
            "explicit isolated Suda GUI test settings");
        BakRestoreWidget page(nullptr, expected == "5000" ? BakRestoreWidget::Mode::Suda5000 : BakRestoreWidget::Mode::Suda3000);
        const QString initial = readOnly ? QStringLiteral(".") : instance;
        for (int i = page.m_target->count() - 1; i >= 0; --i) {
            const QString endpoint = page.m_target->itemData(i).toString();
            if (endpoint != initial && endpoint != instance) page.m_target->removeItem(i);
        }
        page.m_target->setCurrentIndex(page.m_target->findData(initial));
        checkBak(page.m_target->currentData().toString() == initial, "initial local SQL instance discovered");
        page.m_staging->setText(qEnvironmentVariable("SUDA_GUI_TEST_STAGING"));
        page.m_source->setText(sudaSample);
        auto waitFor = [&](const std::function<void()>& start) {
            QEventLoop loop;
            bool ok = false;
            const auto c = QObject::connect(&page, &BakRestoreWidget::operationFinished, &loop,
                [&](bool success) { ok = success; loop.quit(); });
            QTimer::singleShot(120000, &loop, &QEventLoop::quit);
            start();
            loop.exec();
            QObject::disconnect(c);
            return ok;
        };
        const bool read = waitFor([&]() { page.m_readButton->click(); });
        checkBak(read, qPrintable(page.m_summary->text()));
        checkBak(page.m_target->currentData().toString() == instance && page.m_batch.targetEndpoint == instance,
            "Suda selects the compatible test instance");
        const auto checkPaths = [&]() {
            checkBak(!page.m_batch.targetInfo.dataDirectory.isEmpty() && !page.m_batch.targetInfo.logDirectory.isEmpty()
                && page.m_dataDirectory->text() == page.m_batch.targetInfo.dataDirectory
                && page.m_logDirectory->text() == page.m_batch.targetInfo.logDirectory, "paths belong to the selected target");
        };
        checkPaths();
        const int row = page.m_table->rowCount() - 1;
        checkBak(row >= 0 && page.eligible(row), "last Suda backup set is restorable");
        const auto defaults = page.selections();
        checkBak(defaults.size() == 1 && defaults.first().entryIndex == row, "Suda sample defaults to its latest snapshot");
        qInfo().noquote() << "Suda default selection:" << tableText(page.m_table, row, BakRestoreWidget::File)
            << tableText(page.m_table, row, BakRestoreWidget::BackupDate);
        if (readOnly) {
            checkBak(page.m_restoreButton->isEnabled(), "compatible Suda backup enables restore");
            qInfo().noquote() << "MATCHED" << initial << "->" << instance << page.m_batch.targetInfo.version
                << page.m_dataDirectory->text() << page.m_logDirectory->text();
            const QString customData = QStringLiteral("D:/custom-suda-data");
            page.m_dataDirectory->setText(customData);
            page.m_dataDirectory->setModified(true);
            page.m_logDirectory->clear();
            checkBak(page.m_restoreButton->isEnabled() && waitFor([&]() { page.m_testButton->click(); })
                && page.m_dataDirectory->text() == customData && page.m_logDirectory->text() == page.m_batch.targetInfo.logDirectory,
                "revalidating the same instance preserves an override and fills the other directory");
            const bool valid = waitFor([&]() { page.m_target->setCurrentIndex(page.m_target->findData(initial)); });
            checkBak(!valid && !page.m_restoreButton->isEnabled() && page.m_batch.targetEndpoint == initial
                && page.m_target->currentData().toString() == initial, "manual selection stays on the incompatible instance");
            checkPaths();
            page.m_target->removeItem(page.m_target->findData(instance));
            checkBak(!waitFor([&]() { page.m_readButton->click(); }) && !page.m_restoreButton->isEnabled()
                && page.m_summary->text().contains(QStringLiteral("未找到可直接恢复")), "no compatible target retains the list and blocks restore");
            checkPaths();
            qInfo() << "PASS: Suda read-only matching, manual target, default directories and unavailable target";
            return;
        }
        page.m_table->item(row, BakRestoreWidget::TargetDatabase)->setText(prefix + "_Account");
        const bool restored = waitFor([&]() { page.m_restoreButton->click(); });
        const auto summary = page.m_summary->text();
        if (!restored)
            std::fprintf(stderr, "Suda restore result: %s\n", page.m_summary->text().toUtf8().constData());
        auto* notice = page.findChild<QMessageBox*>();
        checkBak(restored && (expected == "5000" ? !notice : notice && notice->isVisible()
            && notice->text().contains(expected == "standard" ? "Std" : "Pro")
            && notice->detailedText() == summary), "only Suda 3000 reports its edition in a dialog");
        const QString control = prefix + (expected == "standard" ? "_CWACCSET" : "_SDAccset");
        checkBak(summary.contains(control) && summary.contains(expected == "standard"
            ? QStringLiteral("标准版") : expected == "5000" ? QStringLiteral("速达 5000") : QStringLiteral("专业版")) && summary.contains(QStringLiteral("已登记并回读")),
            "Suda page identifies edition and verified control database");
        qInfo().noquote() << "PASS: Suda GUI restore and edition result" << expected << control;
        return;
    }
    checkBak(BakBackupRestorer::isSupportedHeader("TAPE"), "accepts native TAPE backups");
    checkBak(BakBackupRestorer::isSupportedHeader("MSSQLBAK"), "accepts native MSSQLBAK backups");
    checkBak(!BakBackupRestorer::isSupportedHeader("MSSQL"), "rejects an incomplete native signature");
    const QString originalSource = RestorePreferences::backupDirectory();
    const QString originalStaging = RestorePreferences::stagingDirectory();
    QTemporaryDir temporary;
    QTemporaryDir outside;
    checkBak(temporary.isValid() && outside.isValid(), "isolated fixture roots");
    const QString first = temporary.filePath("one.bak");
    const QString second = temporary.filePath("nested/TWO.BAK");
    const QString third = temporary.filePath(QString::fromUtf8(u8"nested/中文目录/third.Bak"));
    writeFixture(first); writeFixture(second); writeFixture(third);
    writeFixture(temporary.filePath("notes.txt"));
    writeFixture(temporary.filePath("backup.zip"));
    // Exercise the same UI completion path without connecting to SQL or restoring a database.
    using Mode = BakRestoreWidget::Mode;
    for (const auto mode : {Mode::AisinoA6, Mode::Qiyou3E, Mode::Suda3000, Mode::Suda5000}) {
        BakRestoreWidget page(nullptr, mode);
        page.m_batch.entries = {entry(first, "Business_A")};
        page.renderEntries(false);
        const QString control = mode == Mode::AisinoA6 ? "acc_sys" : mode == Mode::Qiyou3E ? "CF3E_Admin"
            : mode == Mode::Suda3000 ? "test_CWACCSET" : "test_SDAccset";
        T3RestoreItem item;
        item.database = "Business_A";
        item.databaseRestored = item.success = true;
        if (page.isSuda()) {
            item.sudaRegistration["edition"] = mode == Mode::Suda5000 ? "5000" : "standard";
            item.sudaRegistration["message"] = control + QStringLiteral(" 已登记并回读");
        }
        T3RestoreResult result;
        result.items.append(item);
        const auto checkResult = [&](const QString& expected, const QString& popupLabel = QString()) {
            page.setBusy(true, true);
            page.finishRestore({{0, item.database}}, result);
            checkBak(page.m_summary->text().contains(expected)
                && tableText(page.m_table, 0, BakRestoreWidget::Status).contains(expected)
                && page.m_log->toPlainText().contains(expected), "restore result stays in the page, table and log");
            auto* notice = page.findChild<QMessageBox*>();
            if (popupLabel.isEmpty()) checkBak(!notice, "no dialog without Suda 3000 edition result");
            else {
                checkBak(notice && notice->isVisible() && notice->text().contains(popupLabel)
                    && notice->text().contains(item.database) && notice->detailedText() == page.m_summary->text()
                    && notice->icon() == (result.items.first().success ? QMessageBox::Information : QMessageBox::Warning),
                    "Suda 3000 edition dialog identifies the database and retains registration details");
                notice->accept();
                QApplication::sendPostedEvents(notice, QEvent::DeferredDelete);
            }
        };
        checkResult(control, mode == Mode::Suda3000 ? QStringLiteral("标准版（Std）") : QString());
        if (mode == Mode::Suda3000) {
            auto& receipt = result.items.first().sudaRegistration;
            receipt["edition"] = "pro";
            receipt["message"] = QStringLiteral("test_SDAccset 已登记并回读");
            checkResult("test_SDAccset", QStringLiteral("专业版（Pro）"));
            result.items.first().success = false;
            receipt["edition"] = "ambiguous";
            receipt["message"] = QStringLiteral("两种结构同时匹配");
            checkResult(QStringLiteral("同时匹配"), QStringLiteral("无法确定版本"));
            receipt["edition"] = "unknown";
            receipt["message"] = QStringLiteral("未能识别");
            checkResult(QStringLiteral("未能识别"), QStringLiteral("未识别出版本"));
        }
        result.items.first().success = false;
        result.items.first().sudaRegistration = {};
        result.items.first().error = result.error = QStringLiteral("业务库已保留，登记失败");
        checkResult(result.error);
        result = {};
        result.stopped = true;
        page.finishRestore({{0, item.database}}, result);
        checkBak(!page.findChild<QMessageBox*>() && page.m_summary->text().contains(QStringLiteral("已停止")),
            "stopped restore stays on the page");
    }
    qInfo() << "PASS: only Suda 3000 shows a version dialog (Std, Pro, ambiguous, unknown)";
    // Opt-in: read a native A6 file and exercise actual local instance changes.
    // No restore operation is invoked, even when the selection is valid.
    const auto a6Sample = qEnvironmentVariable("A6_READ_ONLY_SAMPLE");
    if (!a6Sample.isEmpty()) {
        const auto before = fileHash(a6Sample);
        BakRestoreWidget page(nullptr, BakRestoreWidget::Mode::AisinoA6);
        page.setAttribute(Qt::WA_DontShowOnScreen);
        page.m_source->setText(a6Sample);
        page.m_staging->setText(qEnvironmentVariable("BAK_RESTORE_STAGING"));
        const auto wait = [&](const std::function<void()>& start) {
            QEventLoop loop;
            bool success = false;
            const auto connection = QObject::connect(&page, &BakRestoreWidget::operationFinished,
                &loop, [&](bool ok) { success = ok; loop.quit(); });
            QTimer::singleShot(90000, &loop, &QEventLoop::quit);
            start();
            loop.exec();
            QObject::disconnect(connection);
            return success;
        };
        checkBak(wait([&] { page.m_readButton->click(); }) && page.m_restoreButton->isEnabled()
            && page.m_batch.targetEndpoint == page.m_target->currentData().toString(), "A6 auto-match");
        const auto path = page.m_batch.entries.first().analysis.preparedPath;
        checkBak(QDir::fromNativeSeparators(path).startsWith(QDir::fromNativeSeparators(page.m_staging->text()) + '/')
            || QFileInfo(path) == QFileInfo(a6Sample), "A6 respects custom staging when needed");
        page.resize(1100, 1100);
        page.show();
        QApplication::processEvents();
        page.grab().save(QCoreApplication::arguments().value(1) + "/a6-read.png");
        if (page.m_target->count() == 2 && page.m_target->findData(".\\SQL2008R2") >= 0
            && page.m_target->findData(".") >= 0) {
            const auto initial = page.connectionOptions();
            const auto firstVersion = SqlBackupCompatibility::engineVersion(page.m_batch.targetInfo.version);
            page.m_table->item(0, BakRestoreWidget::TargetDatabase)->setText("A6_Edited");
            checkBak(wait([&] { page.m_target->setCurrentIndex(1-page.m_target->currentIndex()); })
                && page.m_batch.entries.first().analysis.preparedPath == path
                && page.selections().first().targetDatabase == "A6_Edited", "A6 manual switch keeps plan and staged input");
            if (firstVersion >= 1600 && SqlBackupCompatibility::engineVersion(page.m_batch.targetInfo.version) == 1050) {
                // Simulate old and new headers in memory. Only the live versions and file visibility are queried.
                const auto alternate = page.connectionOptions();
                auto plan = page.m_batch;
                auto& header = plan.entries.first().analysis.sets.first();
                header.softwareVersionMajor = 8;
                header.softwareVersionMinor = 0;
                header.databaseVersion = 539;
                const auto legacy = BakBackupRestorer::matchTarget(plan, {initial, alternate}, page.m_staging->text());
                checkBak(legacy.entries.first().analysis.success && legacy.targetEndpoint == alternate.server,
                    "SQL 2000 header switches to the older compatible instance");
                const auto blocked = BakBackupRestorer::matchTarget(plan, {initial}, page.m_staging->text());
                checkBak(!blocked.error.isEmpty() && !blocked.entries.first().analysis.success,
                    "no compatible instance keeps the row and prevents restore");
                header.softwareVersionMajor = 16;
                header.databaseVersion = 957;
                const auto modern = BakBackupRestorer::matchTarget(plan, {alternate, initial}, page.m_staging->text());
                checkBak(modern.entries.first().analysis.success && modern.targetEndpoint == initial.server,
                    "SQL 2022 header switches back to the newer compatible instance");
                qInfo() << "PASS: automatic native target switch in both directions and incompatible-only guard";
            }
        }
        checkBak(fileHash(a6Sample) == before, "A6 original unchanged");
        qInfo() << "PASS: A6 GUI read-only matching and staging" << page.m_batch.targetEndpoint;
    }
    {
        const auto dat = temporary.filePath("account.DAT");
        writeFixture(dat);
        QString problem;
        checkBak(PlatformBackupRestore::supports("aisino-a6") &&
            BakBackupRestorer::discoverFiles(dat, &problem).isEmpty(), "A6 DAT is separate from generic BAK");
        T3SqlConnection local, remote;
        local.server = ".";
        remote.server = "192.168.1.211";
        checkBak(!BakBackupRestorer::readAisinoA6({remote}, dat, {}).error.isEmpty()
            && !BakBackupRestorer::readAisinoA6({local}, temporary.path(), {}).error.isEmpty(),
            "A6 needs a local instance and one file");
        const auto cancelled = BakBackupRestorer::readAisinoA6({local}, dat, "//other/share", [] { return true; });
        checkBak(BakBackupRestorer::readQiyou({local}, first, "//other/share", [] { return true; }).stopped,
            "Qiyou accepts shared staging before cancellation without accessing it");
        checkBak(cancelled.stopped && cancelled.entries.size() == 1 && cancelled.entries.first().aisinoA6,
            "A6 recognizes DAT without renaming it");
        BakBackupBatch a6;
        auto row = entry(dat, "A60012026");
        row.aisinoA6 = true;
        checkBak(row.a6AccountName() == "A60012026", "absent description uses the original database name");
        row.backupDescription = QStringLiteral("测试账套");
        a6.entries = {row};
        checkBak(BakBackupRestorer::validateSelections(a6, {{0, "A6_Copy"}}).isEmpty()
            && !BakBackupRestorer::validateSelections(a6, {{0, "ACC_SYS"}}).isEmpty()
            && !BakBackupRestorer::validateSelections(a6, {{0, "A6'bad"}}).isEmpty(), "A6 protects the picker and its key");
        checkBak(!BakBackupRestorer::validateTarget(a6, remote, {}).error.isEmpty(), "A6 revalidation stays local");
        a6.entries[0].analysis.sets[0].databaseName = "Other";
        checkBak(!BakBackupRestorer::isRestorable(a6.entries.first()), "unrelated native backup cannot register as A6");

        BackupRestoreWidget restore;
        auto* software = restore.findChild<QComboBox*>("restoreSoftware");
        checkBak(software && software->findData(35) >= 0, "A6 is available in the unified restore page");
        software->setCurrentIndex(software->findData(35));
        auto* page = restore.findChild<BakRestoreWidget*>("aisinoA6RestorePage");
        checkBak(page && page->acceptDrops() && page->m_directoryButton->isHidden()
            && page->m_target->property("localOnly").toBool() && page->m_target->findData(remote.server) < 0,
            "A6 page accepts files and only offers local targets");
        page->m_source->setText(dat);
        page->m_batch.entries = {row};
        page->renderEntries(false);
        checkBak(tableText(page->m_table, 0, BakRestoreWidget::File).contains(row.backupDescription)
            && tableText(page->m_table, 0, BakRestoreWidget::TargetDatabase) == "A60012026",
            "A6 displays the account label separately from its target database");
        auto* versions = page->findChild<QCheckBox*>("bakShowVersions");
        checkBak(versions && page->m_table->isColumnHidden(BakRestoreWidget::InternalVersion), "compact software table");
        versions->click();
        checkBak(!page->m_table->isColumnHidden(BakRestoreWidget::InternalVersion), "technical details remain available");
        page->m_staging->setText("//custom/share");
        checkBak(page->m_table->rowCount() == 1 && RestorePreferences::stagingDirectory() == "//custom/share",
            "A6 staging edits persist without dropping analysis");
        restore.selectSoftware(34);
        auto* staging = restore.findChild<QLineEdit*>("bakStaging");
        checkBak(staging && staging->text() == "//custom/share", "Qiyou inherits A6 staging");
        staging->clear();
        restore.selectSoftware(20);
        checkBak(restore.findChild<QLineEdit*>("t3Staging")->text().isEmpty(), "T3 inherits explicitly empty staging");
        RestorePreferences::setStagingDirectory(originalStaging);
    }
    writeFixture(outside.filePath("must-not-follow.bak"));
    bool linkedDirectory = false;
#ifdef Q_OS_WIN
    const QString link = QDir::toNativeSeparators(temporary.filePath("linked-directory"));
    const QString destination = QDir::toNativeSeparators(outside.path());
    linkedDirectory = CreateSymbolicLinkW(reinterpret_cast<LPCWSTR>(link.utf16()),
        reinterpret_cast<LPCWSTR>(destination.utf16()), SYMBOLIC_LINK_FLAG_DIRECTORY | 0x2) != FALSE;
#else
    linkedDirectory = QFile::link(outside.path(), temporary.filePath("linked-directory"));
#endif
    QString error;
    const auto files = BakBackupRestorer::discoverFiles(temporary.path(), &error);
    checkBak(error.isEmpty() && files.size() == 3, "recursive scan includes all BAK variants and excludes non-BAK files and linked directories");
    for (const auto& path : {first, second, third})
        checkBak(files.contains(QFileInfo(path).absoluteFilePath()), "recursive scan retains each source path");
    checkBak(BakBackupRestorer::discoverFiles(second, &error).size() == 1 && error.isEmpty(), "single uppercase BAK is accepted");
    checkBak(BakBackupRestorer::discoverFiles(temporary.filePath("notes.txt"), &error).isEmpty()
        && !error.isEmpty(), "non-BAK input is rejected");
    checkBak(BakBackupRestorer::discoverFiles(temporary.filePath("missing"), &error).isEmpty()
        && !error.isEmpty(), "missing input is rejected");
    QDir().mkpath(temporary.filePath("empty"));
    checkBak(BakBackupRestorer::discoverFiles(temporary.filePath("empty"), &error).isEmpty()
        && !error.isEmpty(), "empty directory is explained");
    if (!linkedDirectory) qInfo() << "SKIP: creating directory symlink is unavailable; recursive BAK scan was still checked";

    // No candidates means no SQL/network access; every discovered file must survive as an error row.
    const auto unavailable = BakBackupRestorer::read({}, temporary.path(), temporary.filePath("stage"));
    checkBak(unavailable.entries.size() == 3, "a missing SQL reader does not hide any BAK file");
    for (const auto& row : unavailable.entries)
        checkBak(!row.readError.isEmpty() && !BakBackupRestorer::isRestorable(row), "unreadable file is retained and cannot restore");
    const auto cancelled = BakBackupRestorer::read({}, temporary.path(), temporary.filePath("stage"), []() { return true; });
    checkBak(cancelled.stopped, "read cancellation is distinct from success");

    BakBackupBatch batch;
    batch.readerServer = ".";
    batch.entries = {entry(first, "Business_A"), entry(second, "UFTSystem"), entry(first, "Business_A", 2)};
    checkBak(BakBackupRestorer::sourceVersionText(batch.entries[0]).contains("SQL Server 2016")
        && BakBackupRestorer::sourceVersionText(batch.entries[0]).contains("13.0.1601"), "reported source version includes product and actual build");
    checkBak(BakBackupRestorer::validateSelections(batch, {{0,"Restored_A"},{1,"Restored_B"}}).isEmpty(), "position one from different files is valid");
    checkBak(BakBackupRestorer::validateSelections(batch, {{0,"Snapshot_1"},{2,"Snapshot_2"}}).isEmpty(), "two distinct positions in one BAK are independent rows");
    checkBak(BakBackupRestorer::validateSelections(batch, {{1,"UFTSystem"}}).isEmpty(), "ordinary software control database has no special registration restrictions");
    checkBak(!BakBackupRestorer::validateSelections(batch, {}).isEmpty(), "empty selection is refused");
    checkBak(!BakBackupRestorer::validateSelections(batch, {{0,"Duplicate"},{1,"duplicate"}}).isEmpty(), "target names are unique ignoring case");
    checkBak(!BakBackupRestorer::validateSelections(batch, {{0,"First"},{0,"Second"}}).isEmpty(), "a source backup set cannot be selected twice");
    checkBak(!BakBackupRestorer::validateSelections(batch, {{-1,"Outside"}}).isEmpty()
        && !BakBackupRestorer::validateSelections(batch, {{3,"Outside"}}).isEmpty(), "invalid row indices fail closed");
    for (const auto& name : {"master","model","msdb","tempdb","MSSQLSYSTEMRESOURCE","Distribution"}) {
        checkBak(!BakBackupRestorer::validateSelections(batch, {{0,QString::fromLatin1(name)}}).isEmpty(), "system target names are protected");
        auto systemSource = batch;
        systemSource.entries[0].analysis.sets[0].databaseName = QString::fromLatin1(name);
        checkBak(!BakBackupRestorer::validateSelections(systemSource, {{0,"Renamed_system"}}).isEmpty(), "renaming cannot bypass system source protection");
    }
    auto duplicateSource = batch;
    duplicateSource.entries[2].analysis.sets[0].position = 1;
    checkBak(!BakBackupRestorer::validateSelections(duplicateSource, {{0,"One"},{2,"Two"}}).isEmpty(), "source path plus position identifies a backup set");
    const auto expectRejected = [&](const BakBackupEntry& modified, const char* reason) {
        auto invalid = batch; invalid.entries[0] = modified;
        checkBak(!BakBackupRestorer::validateSelections(invalid, {{0,"Rejected"}}).isEmpty(), reason);
    };
    auto bad = batch.entries[0]; bad.backupType = 2; expectRejected(bad, "transaction log cannot be used as a complete restore");
    bad = batch.entries[0]; bad.backupType = 5; expectRejected(bad, "differential backup cannot be used as a complete restore");
    bad = batch.entries[0]; bad.mediaFamilyCount = 2; expectRejected(bad, "striped multi-device media is not treated as standalone BAK");
    bad = batch.entries[0]; bad.mediaFamilyCount = 0; expectRejected(bad, "unknown media family count cannot restore");
    bad = batch.entries[0]; bad.damaged = true; expectRejected(bad, "damaged header does not enable restore");
    bad = batch.entries[0]; bad.readError = "header failed"; expectRejected(bad, "per-file read error cannot restore");
    bad = batch.entries[0]; bad.analysis.success = false; expectRejected(bad, "unvalidated target cannot restore");
    bad = batch.entries[0]; bad.analysis.sets[0].softwareVersionMajor = 0; expectRejected(bad, "unknown source version cannot restore");
    bad = batch.entries[0]; bad.analysis.server = SqlServer211::version(); expectRejected(bad, "SQL 2016 cannot restore onto 211 SQL 2008 R2 even at compatibility 100");
    checkBak(!SqlBackupCompatibility::error(batch.entries[0].analysis.sets, SqlServer211::version()).isEmpty(), "211 compatibility is derived from backup engine version");

    BakBackupEntry failed;
    failed.sourcePath = temporary.filePath("unreadable.bak"); failed.readError = "sample read error";
    auto logBackup = batch.entries[0]; logBackup.backupType = 2; logBackup.backupTypeDescription = "Transaction Log";
    logBackup.sourcePath = temporary.filePath("log.bak");
    batch.entries.append(failed); batch.entries.append(logBackup);
    {
        BakRestoreWidget widget;
        widget.setAttribute(Qt::WA_DontShowOnScreen);
        widget.m_batch = batch;
        widget.m_dataDirectory->setText(batch.entries[0].analysis.server.dataDirectory);
        widget.m_logDirectory->setText(batch.entries[0].analysis.server.logDirectory);
        widget.renderEntries(false);
        auto* table = widget.findChild<QTableWidget*>("bakEntries");
        auto* target = widget.findChild<QComboBox*>("bakTargetServer");
        auto* restore = widget.findChild<QPushButton*>("bakRestore");
        auto* selectAll = widget.findChild<QPushButton*>("bakSelectAll");
        checkBak(table && target && restore && selectAll, "generic restore exposes file list, target and explicit restore controls");
        checkBak(table->rowCount() == 5 && table->columnCount() == 10, "every set and failed file has a visible row");
        checkBak(tableText(table,0,3).contains("13.0.1601") && tableText(table,0,3).contains("SQL Server 2016")
            && tableText(table,0,4) == "852" && tableText(table,0,5) == "100", "table shows exact engine build, database internal version and compatibility separately");
        checkBak(tableText(table,3,9).contains("sample read error"), "failed-file reason remains visible beside successful files");
        checkBak(widget.selections().size() == 3 && !restore->isEnabled(),
            "multiple files default to all eligible rows even when target names conflict");
        checkBak(!(table->item(3,0)->flags() & Qt::ItemIsEnabled)
            && !(table->item(4,0)->flags() & Qt::ItemIsEnabled), "failed and non-full backups cannot be selected");
        selectAll->click();
        checkBak(widget.selections().isEmpty(), "all preselected rows can be cleared");
        selectAll->click();
        checkBak(table->item(0,0)->checkState() == Qt::Checked && table->item(1,0)->checkState() == Qt::Checked
            && table->item(2,0)->checkState() == Qt::Checked && table->item(3,0)->checkState() == Qt::Unchecked
            && table->item(4,0)->checkState() == Qt::Unchecked, "select-all selects only restorable rows");
        table->item(0,8)->setText("Renamed_business");
        table->item(2,8)->setText("Another_snapshot");
        checkBak(restore->isEnabled(), "valid distinct targets enable restore");
        table->item(2,8)->setText("renamed_BUSINESS");
        checkBak(!restore->isEnabled(), "duplicate selected target disables restore before any SQL");
        table->item(2,8)->setText("Another_snapshot");
        widget.m_batch.entries[0].analysis.success = false;
        widget.m_batch.entries[0].analysis.error = "incompatible target";
        widget.renderEntries(true);
        checkBak(table->item(0,0)->checkState() == Qt::Checked && tableText(table,0,8) == "Renamed_business"
            && !restore->isEnabled(), "target validation preserves selection and renamed targets while preventing invalid restore");
        widget.m_batch.entries[0] = batch.entries[0]; widget.renderEntries(true);
        checkBak(table->item(0,0)->checkState() == Qt::Checked && tableText(table,0,8) == "Renamed_business"
            && restore->isEnabled(), "returning to a compatible target preserves the user's plan");
        for (int row=0; row<3; ++row) widget.m_batch.entries[row].analysis.success=false;
        widget.renderEntries(true);
        checkBak(selectAll->isEnabled() && selectAll->text()==QString::fromUtf8(u8"取消全选"),
            "an all-incompatible selected plan can still be cleared");
        selectAll->click();
        for (int row=0; row<table->rowCount(); ++row)
            checkBak(table->item(row,0)->checkState()==Qt::Unchecked, "clear-all also clears invalid selections");
        checkBak(!selectAll->isEnabled() && !restore->isEnabled(), "invalid unchecked rows cannot be selected again");
        auto* scan = target->parentWidget()->findChild<QPushButton*>(target->objectName()+"Scan");
        checkBak(scan, "local scan remains available");
        widget.setBusy(true);
        checkBak(!target->isEnabled() && !scan->isEnabled() && !restore->isEnabled(), "background work locks target scanning and restore");
        widget.setBusy(false);
        checkBak(target->isEnabled() && scan->isEnabled(), "background completion unlocks target controls");
        for (auto* label : widget.findChildren<QLabel*>())
            checkBak(!label->text().contains("T+") && !label->text().contains(QString::fromUtf8(u8"畅捷通")), "generic page has no software-specific branding");

        auto latest = entry(first, "Business_A", 2);
        auto earlier = entry(first, "business_a", 3);
        earlier.analysis.sets[0].backupDate = "2026-07-23 17:11:00";
        auto unusable = entry(first, "Business_A", 4);
        unusable.analysis.sets[0].backupDate = "2026-07-25 17:11:00";
        unusable.damaged = true;
        widget.m_batch.entries = {entry(first, "Business_A"), latest, earlier, unusable, entry(first, "Business_B", 5)};
        widget.renderEntries(false);
        const auto selected = widget.selections();
        checkBak(selected.size() == 2 && selected[0].entryIndex == 1 && selected[1].entryIndex == 4,
            "one file selects the latest eligible finish time per database and breaks ties by backup position");
        table->item(1,0)->setCheckState(Qt::Unchecked);
        table->item(2,0)->setCheckState(Qt::Checked);
        widget.renderEntries(true);
        checkBak(table->item(1,0)->checkState() == Qt::Unchecked && table->item(2,0)->checkState() == Qt::Checked,
            "a manually selected older snapshot survives target revalidation");
        selectAll->click();
        checkBak(widget.selections().size() == 4, "manual select-all also includes older eligible snapshots");
        qInfo() << "PASS: BAK discovery, per-file errors, backup positions, version protection, target selection and busy state";
    }

    // Explicit opt-in: read the actual directory through the real UI; never call restore.
    const QString sample = qEnvironmentVariable("BAK_RESTORE_SAMPLE_DIR");
    if (!sample.isEmpty()) {
        QString scanError;
        const auto sampleFiles = BakBackupRestorer::discoverFiles(sample, &scanError);
        checkBak(scanError.isEmpty() && !sampleFiles.isEmpty(), qPrintable(scanError));
        QMap<QString,QByteArray> originalHashes;
        for (const auto& path : sampleFiles) originalHashes.insert(path,fileHash(path));
        const QString staging = qEnvironmentVariable("BAK_RESTORE_STAGING");
        checkBak(!staging.isEmpty() && QDir(staging).exists(), "sample read requires explicit SQL-readable staging root");
        {
            BakRestoreWidget widget;
            widget.setAttribute(Qt::WA_DontShowOnScreen);
            auto* target = widget.findChild<QComboBox*>("bakTargetServer");
            const int remote = target->findData(SqlServer211::endpoint());
            if (remote >= 0) target->removeItem(remote);
            checkBak(target->count() > 0, "a local SQL reader is available");
            widget.findChild<QLineEdit*>("bakSource")->setText(sample);
            widget.m_staging->setText(staging);
            QObject::connect(&widget,&BakRestoreWidget::operationLog,&widget,[](const QString& text) { qInfo().noquote() << text; });
            QEventLoop loop; bool success = false; bool timedOut = false;
            QObject::connect(&widget,&BakRestoreWidget::operationFinished,&loop,[&](bool ok) { success=ok; loop.quit(); });
            QTimer timeout; timeout.setSingleShot(true);
            QObject::connect(&timeout,&QTimer::timeout,&loop,[&]() {
                timedOut=true;
                if (auto* stop=widget.findChild<QPushButton*>("bakStop")) stop->click();
                loop.quit();
            });
            timeout.start(180000); widget.findChild<QPushButton*>("bakRead")->click(); loop.exec();
            timeout.stop();
            checkBak(success && !timedOut, "real directory header reading finishes successfully");
            QSet<QString> observedFiles;
            QSet<QString> eligibleDatabases;
            int eligibleCount = 0;
            const QString expectedVersion=qEnvironmentVariable("BAK_RESTORE_EXPECT_VERSION");
            const int expectedInternal=qEnvironmentVariableIntValue("BAK_RESTORE_EXPECT_INTERNAL");
            const int expectedCompatibility=qEnvironmentVariableIntValue("BAK_RESTORE_EXPECT_COMPATIBILITY");
            for (const auto& row : widget.m_batch.entries) {
                observedFiles.insert(QFileInfo(row.sourcePath).absoluteFilePath());
                checkBak(row.readError.isEmpty() && row.analysis.sets.size()==1, "each real BAK has readable header metadata");
                const auto& backup=row.analysis.sets.first();
                if (row.analysis.success && BakBackupRestorer::isRestorable(row)) {
                    ++eligibleCount;
                    eligibleDatabases.insert(backup.databaseName.toCaseFolded());
                }
                if (!expectedVersion.isEmpty()) checkBak(BakBackupRestorer::sourceVersionText(row).contains(expectedVersion), "real BAK engine version matches expected header");
                if (expectedInternal) checkBak(backup.databaseVersion==expectedInternal, "real BAK internal version matches expected header");
                if (expectedCompatibility) checkBak(row.compatibilityLevel==expectedCompatibility, "real BAK compatibility level matches expected header");
                if (backup.softwareVersionMajor>10)
                    checkBak(!SqlBackupCompatibility::error(row.analysis.sets,SqlServer211::version()).isEmpty(), "newer real BAK explicitly refuses 211 downgrade");
                qInfo().noquote() << "READONLY_BAK:" << QFileInfo(row.sourcePath).fileName()
                    << BakBackupRestorer::sourceVersionText(row) << "internal=" << backup.databaseVersion
                    << "compatibility=" << row.compatibilityLevel;
            }
            checkBak(observedFiles.size()==sampleFiles.size(), "real directory displays all BAK files");
            checkBak(widget.selections().size() == (sampleFiles.size() == 1 ? eligibleDatabases.size() : eligibleCount),
                "real analysis preselects eligible backups according to the number of files");
            QScrollArea preview;
            preview.setAttribute(Qt::WA_DontShowOnScreen); preview.setWidgetResizable(true); preview.setWidget(&widget);
            preview.resize(1600,1000); preview.show(); QApplication::processEvents();
            const QString output=QCoreApplication::arguments().value(1);
            checkBak(preview.grab().save(output+"/bak-real-directory.png"), "save actual directory version screenshot");
            preview.resize(800,480); QApplication::processEvents();
            checkBak(preview.grab().save(output+"/bak-real-directory-small.png"), "save small-window directory screenshot");
            preview.takeWidget();
        }
        for (auto it=originalHashes.cbegin(); it!=originalHashes.cend(); ++it)
            checkBak(fileHash(it.key())==it.value(), "original backup SHA-256 remains unchanged after real UI reading");
        qInfo() << "PASS: BAK read-only real directory, exact versions, 211 incompatibility, screenshots and source SHA-256";
    }
    runBakIntegration();
    RestorePreferences::setBackupDirectory(originalSource);
    RestorePreferences::setStagingDirectory(originalStaging);
}
