#include "Common/JinsuiBackupRestorer.h"
#include "Common/PlatformBackupRestore.h"
#include "BackupRestoreWidget.h"
#include "JinsuiRestoreWidget.h"
#include <QApplication>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDebug>
#include <QEventLoop>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTextCodec>
#include <QTimer>
#include <QtEndian>

namespace {
void require(bool ok, const char* message) { if (!ok) qFatal("Jinsui test failed: %s", message); }
void number(QByteArray& bytes, quint32 n) { uchar buffer[4]; qToLittleEndian(n, buffer); bytes.append(reinterpret_cast<char*>(buffer), 4); }
QByteArray encode(const QString& text) { return QTextCodec::codecForName("GB18030")->fromUnicode(text); }
QByteArray fixture(QString extra = {}) {
    const auto header = encode(QStringLiteral("999;测试公司;2026;8.3.8.20231202;zt"));
    const QMap<QString, QByteArray> files{
        {"zw_zht.sql", encode("insert into ZW_ZHT(ZHTH,ZHTMCH,ND) values ('ZHTH','O''Brien\n公司','2026')\r\n")},
        {"zw_kmzd.sql", encode("insert into ZW_KMZD(ZHTH,ND,HEADCODE,HEADNAME,amount) values ('ZHTH','2026','001','现金',12345678901234567890.123456789)\r\n"
             "insert into ZW_KMZD(ZHTH,ND,HEADCODE,HEADNAME,amount) values ('ZHTH','2026','002','银行',-0.000000001)\r\n" + extra)}
    };
    QByteArray out; number(out, header.size()); out += header;
    int total = 0; for (const auto& bytes : files) total += bytes.size();
    number(out, total); number(out, files.size());
    for (auto it = files.cbegin(); it != files.cend(); ++it) {
        const auto name = encode("C:\\original\\" + it.key()); number(out, name.size()); out += name;
        number(out, 0); out += QByteArray("EC2\0", 4);
        // Split within tokens/GBK characters to exercise reassembly before decoding.
        for (int i = 0; i < it.value().size(); i += 17) {
            const auto compressed = qCompress(it.value().mid(i, 17)).mid(4); number(out, compressed.size()); out += compressed;
        }
        number(out, 0);
    }
    number(out, 0); return out;
}
}
void runJinsuiRestoreTests(const QString& output) {
    const auto bytes = fixture();
    const auto decoded = JinsuiBackupRestorer::decode(bytes);
    require(decoded.success, qPrintable(decoded.error));
    require(decoded.tables.size() == 2 && decoded.rowCount == 3 && decoded.years == QStringList{"2026"}, "catalog");
    const auto table = decoded.tables.value("ZW_KMZD");
    require(table.columns.at(4).scale == 9 && !table.columns.at(4).text, "exact numeric precision");
    require(table.rows.at(0).at(0) == "N'999'" && table.rows.at(0).at(2) == "N'001'", "placeholder and leading zero");
    require(table.rows.at(0).at(4) == "12345678901234567890.123456789", "no floating point conversion");
    require(decoded.tables.value("ZW_ZHT").rows.first().at(1) == QStringLiteral("N'O''Brien\n公司'"), "escaped text and newline");
    require(!JinsuiBackupRestorer::decode(fixture("DROP DATABASE master\r\n")).success, "reject SQL statements");
    require(!JinsuiBackupRestorer::decode(fixture("insert into ZW_KMZD(a) values (getdate())")).success, "reject expressions");
    const auto scientific = JinsuiBackupRestorer::decode(fixture("insert into ZW_KMZD(ZHTH,ND,HEADCODE,HEADNAME,amount) values ('ZHTH','2026','003','测试',4.65661287307739E-9)"));
    require(scientific.success && scientific.tables.value("ZW_KMZD").rows.last().last() == "0.00000000465661287307739", "exact scientific notation");
    require(!JinsuiBackupRestorer::decode(bytes + 'x').success, "reject trailer");
    require(!JinsuiBackupRestorer::decode(bytes, []() { return true; }).success, "cancellation");
    for (int size : {0, 3, 20, bytes.size() / 2, bytes.size() - 1})
        require(!JinsuiBackupRestorer::decode(bytes.left(size)).success, "truncation");
    auto corrupt = bytes; corrupt[corrupt.size() - 15] = char(corrupt.at(corrupt.size() - 15) ^ 0x40);
    require(!JinsuiBackupRestorer::decode(corrupt).success, "compressed checksum");
    require(PlatformBackupRestore::supports("jinsui"), "CLI adapter");
    BackupRestoreWidget page;
    page.selectSoftware(32);
    require(page.findChild<JinsuiRestoreWidget*>("jinsuiRestorePage"), "GUI route");
    page.setAttribute(Qt::WA_DontShowOnScreen); page.resize(940, 640); page.ensurePolished();
    if (qEnvironmentVariable("LOGICAL_TARGET_READ_ONLY") == "1") {
        QTemporaryDir directory;
        QFile testFile(directory.filePath("logical.001"));
        const auto sampleBytes = fixture();
        require(testFile.open(QIODevice::WriteOnly) && testFile.write(sampleBytes) == sampleBytes.size(), "write logical fixture");
        testFile.close();
        auto* child = page.findChild<JinsuiRestoreWidget*>();
        page.findChild<QLineEdit*>("jinsuiSource")->setText(testFile.fileName());
        QEventLoop loop;
        bool selected = false;
        QObject::connect(child, &JinsuiRestoreWidget::operationFinished, &loop,
            [&](bool ok) { selected = ok; loop.quit(); });
        QTimer::singleShot(60000, &loop, &QEventLoop::quit);
        page.findChild<QPushButton*>("jinsuiAnalyze")->click();
        loop.exec();
        require(selected && page.findChild<QPushButton*>("jinsuiRestore")->isEnabled(), "logical restore chooses a live local server");
        qInfo() << "PASS: logical rebuild auto-matched" << page.findChild<QComboBox*>("jinsuiTargetServer")->currentData();
    }
    const auto source = qEnvironmentVariable("JINSUI_SAMPLE");
    JinsuiBackupAnalysis sample;
    if (!source.isEmpty()) {
        sample = JinsuiBackupRestorer::analyze(source);
        require(sample.success, qPrintable(sample.error));
        require(sample.tables.size() == 52 && sample.rowCount == 33507, "sample full row count");
        require(sample.tables.value("ZW_UNVOU").rows.size() == 4943, "voucher rows");
        require(sample.years == QStringList{"2016", "2019", "2024", "2025", "2026"}, "all years including historical settings");
        page.findChild<QLineEdit*>("jinsuiSource")->setText(source);
        auto* child = page.findChild<JinsuiRestoreWidget*>();
        QEventLoop loop; bool analyzed = false;
        QObject::connect(child, &JinsuiRestoreWidget::operationFinished, &loop, [&](bool ok) { analyzed = ok; loop.quit(); });
        QTimer::singleShot(30000, &loop, &QEventLoop::quit);
        page.findChild<QPushButton*>("jinsuiAnalyze")->click();
        require(!page.findChild<QComboBox*>("restoreSoftware")->isEnabled(), "busy prevents software change");
        loop.exec();
        require(analyzed && page.findChild<QPushButton*>("jinsuiRestore")->isEnabled(), "GUI async analysis");
        require(page.findChild<QLineEdit*>("jinsuiDatabase")->text() == JinsuiBackupRestorer::recommendedDatabase(sample), "GUI target name");
        QJsonObject report{{"tables", sample.tables.size()}, {"rows", double(sample.rowCount)}, {"sha256", QString::fromLatin1(sample.fingerprint.toHex())}};
        QFile reportFile(output + "/jinsui-analysis.json"); require(reportFile.open(QIODevice::WriteOnly), "report file");
        reportFile.write(QJsonDocument(report).toJson());
    }
    page.show(); QApplication::processEvents();
    page.resize(1000, qMax(880, page.minimumSizeHint().height()));
    page.grab().save(output + "/jinsui-restore.png");
    const auto database = qEnvironmentVariable("JINSUI_RESTORE_DATABASE");
    if (!database.isEmpty()) {
        require(sample.success, "restore requires sample");
        T3SqlConnection connection; connection.server = qEnvironmentVariable("JINSUI_INSTANCE", ".");
        const auto drivers = T3BackupRestorer::availableDrivers(); require(!drivers.isEmpty(), "ODBC driver"); connection.driver = drivers.first();
        const auto result = JinsuiBackupRestorer::restore(connection, sample, database, {}, [](const QString& line) { qInfo().noquote() << line; });
        require(result.error.isEmpty() && result.items.value(0).success, qPrintable(result.error));
        QString error;
        const auto accounts = PlatformBackupRestore::verify("jinsui", connection, database, &error);
        require(error.isEmpty() && accounts.size() == 3, "recovered account years");
        const auto duplicate = JinsuiBackupRestorer::restore(connection, sample, database);
        require(!duplicate.error.isEmpty() && !duplicate.items.value(0).databaseRestored, "refuse existing database");
        QFile reportFile(output + "/jinsui-restored.json"); require(reportFile.open(QIODevice::WriteOnly), "restore report");
        reportFile.write(QJsonDocument(QJsonObject{{"instance", connection.server}, {"database", database}, {"accounts", accounts},
            {"tables", sample.tables.size()}, {"rows", double(sample.rowCount)}, {"success", true}}).toJson());
    }
    qInfo("JINSUI_TESTS_PASSED");
}
