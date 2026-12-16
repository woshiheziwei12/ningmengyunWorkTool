#include "Common/SudaBackupUnpacker.h"
#include "Common/QiyouBackupArchive.h"
#include <QCryptographicHash>
#include <QFile>
#include <QTemporaryDir>
#include <QDir>
#include <QDebug>
#include <stdexcept>

namespace {
void check(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
void put(QByteArray& data, int pos, quint32 value, int bytes = 4)
{ for (int i = 0; i < bytes; ++i) data[pos + i] = char(value >> (8 * i)); }
quint32 crc(const QByteArray& data)
{
    quint32 value = 0xffffffffu;
    for (unsigned char byte : data) {
        value ^= byte;
        for (int bit = 0; bit < 8; ++bit) value = (value >> 1) ^ ((value & 1) ? 0xedb88320u : 0u);
    }
    return ~value;
}
QByteArray read(const QString& path)
{ QFile file(path); check(file.open(QIODevice::ReadOnly), "read SDF fixture"); return file.readAll(); }
// Independent ZIP writer, with local headers, central directory and CRCs.
QByteArray zip(const QByteArray& content, bool compress = true, const QByteArray& name = "SDACCSET.SDB", bool info = true)
{
    QByteArray result, central;
    const QList<QPair<QByteArray,QByteArray>> members = info
        ? QList<QPair<QByteArray,QByteArray>>{{name,content},{"ACCSETINFO","account\t60102\tcompany"}}
        : QList<QPair<QByteArray,QByteArray>>{{name,content}};
    for (const auto& m : members) {
        const auto data = compress ? qCompress(m.second).mid(6).chopped(4) : m.second;
        QByteArray local(30, '\0'), entry(46, '\0');
        put(local,0,0x04034b50); put(local,4,20,2); put(local,8,compress ? 8 : 0,2);
        put(local,14,crc(m.second)); put(local,18,data.size()); put(local,22,m.second.size()); put(local,26,m.first.size(),2);
        put(entry,0,0x02014b50); put(entry,6,20,2); put(entry,10,compress ? 8 : 0,2);
        put(entry,16,crc(m.second)); put(entry,20,data.size()); put(entry,24,m.second.size()); put(entry,28,m.first.size(),2);
        put(entry,42,result.size()); central += entry + m.first; result += local + m.first + data;
    }
    QByteArray end(22,'\0'); put(end,0,0x06054b50); put(end,8,members.size(),2); put(end,10,members.size(),2);
    put(end,12,central.size()); put(end,16,result.size()); return result + central + end;
}
}

void runSudaSdfTests()
{
    QTemporaryDir temp; check(temp.isValid(), "SDF temporary directory");
    const auto source = temp.filePath(QStringLiteral("中文样本.SDF")), target = temp.filePath("result.bak");
    const auto write = [&](const QByteArray& data) {
        QFile file(source); check(file.open(QIODevice::WriteOnly) && file.write(data) == data.size(), "write SDF fixture");
    };
    const auto unpack = [&](quint64 limit = 16ULL*1024*1024*1024) {
        return SudaBackupUnpacker::unpack(source.toStdWString(),target.toStdWString(),limit);
    };
    QByteArray payload("TAPE"); quint32 state=42;
    for (int i=0;i<200000;++i) { state=state*1664525u+1013904223u; payload+=char(state>>24); }
    for (bool compressed : {false,true}) {
        QTemporaryDir extracted;
        check(extracted.isValid(), "Qiyou temp");
        write(zip(payload, compressed, "../folder/account.BAK"));
        const auto labels = QiyouBackupArchive::extract(source, QDir(extracted.path()), {});
        check(labels.size() == 1 && labels.first() == "account.BAK" && labels.firstKey() == "backup_0000.bak"
            && read(extracted.filePath(labels.firstKey())) == payload, "Qiyou ignores other files and generates paths");
        write(zip(payload,compressed)); check(unpack().success && read(target)==payload, "stored/deflated SDF payload");
        check(!unpack().success && read(target)==payload, "SDF output overwrite rejected"); QFile::remove(target);
    }
    write(zip("TAPE"+QByteArray(262144,'x')));
    check(unpack().success && read(target)=="TAPE"+QByteArray(262144,'x'), "high compression SDF"); QFile::remove(target);
    write(zip("TAPE",true,"SDACCSET.SDB",false));
    check(unpack().success && read(target)=="TAPE", "SDF optional metadata"); QFile::remove(target);
    const auto failure = [&](const QByteArray& bytes, quint64 limit = 16ULL*1024*1024*1024) {
        write(bytes); check(!unpack(limit).success && !QFile::exists(target), "invalid SDF refused");
        check(QDir(temp.path()).entryList({"*.unpacking-*"},QDir::Files).isEmpty(), "SDF failed output cleaned");
    };
    const auto valid = zip(payload);
    failure(valid.left(valid.size()-1)); failure(valid+"extra"); failure(valid,100);
    failure(zip("not SQL")); failure(zip(payload,true,"../evil.bak")); failure(zip(payload,true,"OTHER.SDB"));
    auto bad=valid; bad[80]=char(bad.at(80)^1); failure(bad);
    auto corrupted = zip(payload, false, "account.bak");
    corrupted[80] = char(corrupted.at(80) ^ 1);
    for (const auto& invalid : {corrupted, valid, corrupted.chopped(1)}) {
        QTemporaryDir extracted;
        write(invalid);
        bool rejected = false;
        try { QiyouBackupArchive::extract(source, QDir(extracted.path()), {}); }
        catch (const QString&) { rejected = true; }
        check(rejected, "Qiyou rejects bad CRC, no BAK and truncated archives");
    }
    bad=valid; put(bad,6,1,2); failure(bad); // local/central flags disagree
    bad=valid; put(bad,valid.indexOf("PK\x01\x02")+8,1,2); failure(bad); // encrypted
    bad=valid; put(bad,valid.size()-18,1,2); failure(bad); // split archive
    bad=valid; put(bad,valid.indexOf("PK\x01\x02")+24,0xffffffffu); failure(bad); // ZIP64
    bad=valid; put(bad,valid.indexOf("PK\x01\x02")+42,1); failure(bad); // overlap/header offset
    bad=valid; const int metadata=valid.indexOf("ACCSETINFO"); bad[metadata+10]=char(bad.at(metadata+10)^1); failure(bad);
    for (int stop : {1,5}) {
        write(valid); int polls=0;
        const auto result=SudaBackupUnpacker::unpack(source.toStdWString(),target.toStdWString(),16ULL*1024*1024*1024,[&]{return ++polls>=stop;});
        check(!result.success && result.error=="已取消解包。" && !QFile::exists(target), "SDF cancellation");
    }
    const QString real=qEnvironmentVariable("SUDA_SDF_SAMPLE");
    if (!real.isEmpty()) {
        const auto before=QCryptographicHash::hash(read(real),QCryptographicHash::Sha256);
        const auto result=SudaBackupUnpacker::unpack(real.toStdWString(),target.toStdWString());
        check(result.success && result.outputBytes==53364224, "real SDF unpacks");
        check(QCryptographicHash::hash(read(target),QCryptographicHash::Sha256).toHex()=="8528531cd3ce7ef5ed6188787b67327937e9afefd7354de6223bb4af023b75a8", "SDF matches independent ZIP extraction");
        check(before==QCryptographicHash::hash(read(real),QCryptographicHash::Sha256), "real SDF unchanged");
    }
    qInfo() << "PASS: SDF ZIP extraction, integrity, limits, cancellation and output protection";
}
