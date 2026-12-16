#pragma once

#include "../ThirdParty/zlib/zlib.h"
#include <QDir>
#include <QFile>
#include <QMap>
#include <QTextCodec>
#include <QtEndian>
#include <functional>

// ZIP member names are display labels only. The temporary directory belongs to
// the inspected batch, including any copies held by an asynchronous restore.
namespace QiyouBackupArchive {
using Cancel = std::function<bool()>;

inline void require(bool condition)
{
    if (!condition) throw QStringLiteral("企友 ZIP 目录或 BAK 数据损坏，或使用了加密、分卷、ZIP64 等不支持的格式。");
}
inline quint16 word(const QByteArray& bytes, int offset)
{ return qFromLittleEndian<quint16>(bytes.constData() + offset); }
inline quint32 number(const QByteArray& bytes, int offset)
{ return qFromLittleEndian<quint32>(bytes.constData() + offset); }

inline QByteArray readAt(QFile& file, qint64 offset, int count)
{
    require(offset >= 0 && offset + count <= file.size() && file.seek(offset));
    auto bytes = file.read(count);
    require(bytes.size() == count);
    return bytes;
}

inline void extractMember(QFile& file, qint64 offset, const QByteArray& header,
                          const QString& destination, const Cancel& cancel)
{
    const bool compressed = word(header, 10) == 8;
    qint64 remaining = number(header, 20);
    const qint64 length = number(header, 24);
    struct Decoder {
        z_stream z = {};
        ~Decoder() { if (z.state) inflateEnd(&z); }
    } decoder;
    auto& z = decoder.z;
    if (compressed) require(inflateInit2(&z, -MAX_WBITS) == Z_OK);
    QFile output(destination);
    if (!output.open(QIODevice::WriteOnly | QIODevice::NewOnly)) throw output.errorString();
    require(file.seek(offset));
    QByteArray input, buffer(65536, Qt::Uninitialized);
    uLong crc = crc32(0, Z_NULL, 0);
    for (;;) {
        if (cancel && cancel()) throw QStringLiteral("已取消企友解包。");
        if (!z.avail_in && remaining) {
            input = file.read(qMin<qint64>(65536, remaining));
            require(!input.isEmpty());
            remaining -= input.size();
            z.next_in = reinterpret_cast<Bytef*>(input.data());
            z.avail_in = input.size();
        }
        bool done = remaining == 0;
        if (compressed) {
            z.next_out = reinterpret_cast<Bytef*>(buffer.data());
            z.avail_out = buffer.size();
            const auto status = inflate(&z, Z_NO_FLUSH);
            require(status == Z_OK || status == Z_STREAM_END);
            done = status == Z_STREAM_END;
        } else z.avail_in = 0;
        const auto* bytes = compressed ? buffer.constData() : input.constData();
        const int count = compressed ? buffer.size() - int(z.avail_out) : input.size();
        require(output.pos() + count <= length);
        crc = crc32(crc, reinterpret_cast<const Bytef*>(bytes), count);
        if (output.write(bytes, count) != count) throw output.errorString();
        if (done) break;
    }
    require(!remaining && !z.avail_in && output.pos() == length && crc == number(header, 16));
    if (!output.flush()) throw output.errorString();
}

inline QMap<QString, QString> extract(const QString& source, const QDir& directory, const Cancel& cancel)
{
    QFile file(source);
    if (!file.open(QIODevice::ReadOnly)) throw file.errorString();
    const auto tailSize = int(qMin<qint64>(65557, file.size()));
    const auto tail = readAt(file, file.size() - tailSize, tailSize);
    int end = tailSize - 22;
    while (end >= 0 && (number(tail, end) != 0x06054b50 || end + 22 + word(tail, end+20) != tailSize)) --end;
    require(end >= 0 && !number(tail, end+4));
    const int entries = word(tail, end+10);
    const qint64 central = number(tail, end+16);
    const qint64 limit = file.size() - tailSize + end;
    require(entries <= 4096 && entries == word(tail, end+8) && central + number(tail, end+12) == limit);
    QMap<QString, QString> labels;
    qint64 cursor = central, total = 0;
    for (int index = 0; index < entries; ++index) {
        if (cancel && cancel()) throw QStringLiteral("已取消企友解包。");
        const auto h = readAt(file, cursor, 46);
        require(number(h, 0) == 0x02014b50 && !word(h, 34));
        const auto raw = readAt(file, cursor + 46, word(h, 28));
        cursor += 46 + raw.size() + word(h, 30) + word(h, 32);
        require(cursor <= limit);
        if (!raw.toLower().endsWith(".bak")) continue;
        const auto flags = word(h, 8), method = word(h, 10);
        require(!(flags & ~0x080e) && (method == 0 || method == 8) && !raw.contains('\0'));
        const qint64 offset = number(h, 42);
        const auto local = readAt(file, offset, 30);
        require(number(local, 0) == 0x04034b50 && word(local, 6) == flags && word(local, 8) == method
            && word(local, 26) == raw.size() && readAt(file, offset+30, raw.size()) == raw);
        if (!(flags & 8)) require(local.mid(14, 12) == h.mid(16, 12));
        const qint64 payload = offset + 30 + raw.size() + word(local, 28);
        require(payload + number(h, 20) <= central && number(h, 24) != 0xffffffff && number(h, 24) >= 4);
        total += number(h, 24);
        if (total > 16LL * 1024 * 1024 * 1024 || labels.size() >= 128)
            throw QStringLiteral("企友 ZIP 解包上限为 128 份 BAK、合计 16 GB。");
        auto label = QString::fromUtf8(raw);
        if (!(flags & 0x800) && label.contains(QChar::ReplacementCharacter)) {
            if (auto* codec = QTextCodec::codecForName("GB18030")) label = codec->toUnicode(raw);
        }
        const auto key = QStringLiteral("backup_%1.bak").arg(index, 4, 10, QChar('0'));
        extractMember(file, payload, h, directory.filePath(key), cancel);
        labels.insert(key, label.replace('\\', '/').section('/', -1));
    }
    require(cursor == limit);
    if (labels.isEmpty()) throw QStringLiteral("企友 ZIP 内没有 .bak 文件。");
    return labels;
}
}
