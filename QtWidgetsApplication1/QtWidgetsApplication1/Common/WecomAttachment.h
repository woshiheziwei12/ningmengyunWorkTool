#pragma once

#include <QJsonObject>
#include <QRegularExpression>
#include <QUrl>
#include <QUrlQuery>

// Only the diagnostics worker constructs the initial request. Never accept a URL or a path from the pipe.
namespace WecomAttachment {
constexpr qint64 MaxBytes = 1073741824LL;

inline bool secure(const QUrl &url)
{
    return url.isValid() && url.scheme() == "https" && url.port(443) == 443
        && !url.authority().contains('@') && !url.hasFragment();
}

inline bool document(const QUrl &url)
{
    return secure(url) && url.host() == "doc.weixin.qq.com" && url.path() == "/webdisk/download";
}

inline bool fileObject(const QUrl &url, const QString &name)
{
    if (!secure(url) || url.host() != "shfront.wxwork.qq.com" || url.path() != "/downloadobject")
        return false;
    const QUrlQuery query(url);
    const auto ids = query.allQueryItemValues("fileid");
    const auto names = query.allQueryItemValues("filename", QUrl::FullyDecoded);
    return ids.size() == 1 && !ids.first().isEmpty() && names.size() == 1 && names.first() == name;
}

// The agent ticket is issued by webdisk for this navigation. Never accept it as an initial URL.
inline bool downloadAgent(const QUrl &url)
{
    if (!secure(url) || url.host() != "doc.weixin.qq.com" || url.path() != "/diskagent/download")
        return false;
    const QUrlQuery query(url);
    static const QRegularExpression ticket(QStringLiteral("\\A[A-Za-z0-9_-]{36}\\z"));
    return query.queryItems().size() == 2 && query.queryItemValue("scene") == "web"
        && ticket.match(query.queryItemValue("agent_code", QUrl::FullyEncoded)).hasMatch();
}

inline bool allowedRedirect(const QUrl &from, const QUrl &to, const QString &name)
{
    if (fileObject(to, name)) return true;
    return document(from) && downloadAgent(to)
        && QUrlQuery(from).allQueryItemValues("name", QUrl::FullyDecoded) == QStringList{name};
}

// The agent URL has no filename. WebView may change the suggested local path for a duplicate.
inline bool agentDispositionMatches(const QString &header, const QString &name)
{
    const auto parts = header.split(';');
    if (parts.first().trimmed().compare("attachment", Qt::CaseInsensitive) != 0) return false;
    bool plain = false, extended = false;
    for (int i = 1; i < parts.size(); ++i) {
        const auto part = parts[i].trimmed();
        const int equals = part.indexOf('=');
        if (equals < 1) return false;
        const auto key = part.left(equals).trimmed().toLower();
        auto value = part.mid(equals + 1).trimmed();
        if (key == "filename" && !plain) {
            plain = true;
            if (value.size() >= 2 && value.startsWith('"') && value.endsWith('"'))
                value = value.mid(1, value.size() - 2);
        } else if (key == "filename*" && !extended && value.startsWith("utf-8''", Qt::CaseInsensitive)) {
            extended = true;
            value.remove(0, 7);
        } else {
            return false;
        }
        // The agent form-encodes spaces as '+'. Decode it before %2B (a literal plus).
        value.replace('+', ' ');
        if (value.isEmpty() || QUrl::fromPercentEncoding(value.toUtf8()) != name) return false;
    }
    return plain || extended;
}

// WebView2 may report an unknown length or the gzip wire size before decoding.
// The staged file must still match the exact uncompressed size in the record.
inline bool plausibleDownloadSize(qint64 total, qint64 expected, bool gzip)
{
    return total == -1 || total == 0 || total == expected || (gzip && total > 0 && total <= MaxBytes);
}

inline bool businessError(const QString &value)
{
    static const QRegularExpression numeric(QStringLiteral("\\A-?[0-9]{1,10}\\z"));
    return numeric.match(value).hasMatch() && value.toLongLong() != 0;
}

inline QJsonObject failure(const QString &stage, const QString &code, QString message,
                           int status = 0, const QString &serverCode = {})
{
    QJsonObject error{{"ok",false},{"code",code},{"stage",stage}};
    if (status >= 100 && status <= 599) {
        error["httpStatus"] = status;
        message += QStringLiteral(" HTTP %1").arg(status);
    }
    if (businessError(serverCode)) {
        error["businessCode"] = serverCode;
        message += QStringLiteral("，业务码 %1").arg(serverCode);
    }
    error["message"] = message;
    return error;
}
}
