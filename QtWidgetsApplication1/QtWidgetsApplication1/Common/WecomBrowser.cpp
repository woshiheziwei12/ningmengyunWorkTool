#include "WecomBrowser.h"
#include "WecomAttachment.h"
#include "DiagnosticDownloads.h"
#include "WecomDocumentData.h"
#include "LemonWorkToolPaths.h"
#include "WecomSessionStore.h"
#include "../ThirdParty/WebView2/include/WebView2.h"
#include <wrl.h>
#include <QDir>
#include <QFileInfo>
#include <QFile>
#include <QDateTime>
#include <QElapsedTimer>
#include <QSet>
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMap>
#include <QLockFile>
#include <QPointer>
#include <QTimer>
#include <QUuid>
#include <QResizeEvent>
#include <QShowEvent>
#include <QHideEvent>
#include <QWindow>
#include <QDebug>
#include <QCryptographicHash>
#include <QUrlQuery>
#include <algorithm>

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;
namespace {
constexpr int MaxResponseBytes = 32 * 1024 * 1024;
constexpr int BrowserRestartDelayMs = 500;
bool isDocumentOrigin(const QUrl &url)
{ return url.scheme() == "https" && url.host() == "doc.weixin.qq.com" && url.port(443) == 443; }
// A closed controller cannot be reused by a later navigation or read.
bool isBrowserUnavailable(HRESULT hr)
{
    return hr == HRESULT_FROM_WIN32(ERROR_INVALID_STATE) || hr == RO_E_CLOSED
        || hr == HRESULT_FROM_WIN32(ERROR_INVALID_WINDOW_HANDLE)
        || hr == RPC_E_DISCONNECTED || hr == HRESULT_FROM_WIN32(RPC_S_SERVER_UNAVAILABLE);
}
QString hrError(const QString &stage, HRESULT hr)
{
    const QString detail = hr == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND)
        || hr == HRESULT_FROM_WIN32(ERROR_PRODUCT_UNINSTALLED)
        ? QStringLiteral("请检查 Microsoft Edge WebView2 Runtime 是否已安装。")
        : QStringLiteral("请重试。");
    return QStringLiteral("%1失败（0x%2）。%3").arg(stage).arg(quint32(hr), 8, 16, QChar('0')).arg(detail);
}
QString cookieKey(const QJsonObject &cookie)
{ return cookie.value("domain").toString() + '\n' + cookie.value("path").toString() + '\n' + cookie.value("name").toString(); }
bool cookieJson(ICoreWebView2Cookie *cookie, QJsonObject *object)
{
    for (const auto &field : {"Name", "Value", "Domain", "Path"}) {
        LPWSTR text = nullptr; HRESULT hr = E_FAIL;
        const QByteArray name(field);
        if (name == "Name") hr = cookie->get_Name(&text);
        else if (name == "Value") hr = cookie->get_Value(&text);
        else if (name == "Domain") hr = cookie->get_Domain(&text);
        else hr = cookie->get_Path(&text);
        const QString value = QString::fromWCharArray(text ? text : L""); CoTaskMemFree(text);
        if (FAILED(hr)) return false;
        object->insert(QString::fromLatin1(name).toLower(), value);
    }
    double expires = -1; BOOL secure = FALSE, httpOnly = FALSE, session = FALSE;
    COREWEBVIEW2_COOKIE_SAME_SITE_KIND sameSite{};
    if (FAILED(cookie->get_Expires(&expires)) || FAILED(cookie->get_IsSecure(&secure))
        || FAILED(cookie->get_IsHttpOnly(&httpOnly)) || FAILED(cookie->get_IsSession(&session))
        || FAILED(cookie->get_SameSite(&sameSite))) return false;
    object->insert("expires", session ? -1.0 : expires);
    object->insert("secure", secure != FALSE); object->insert("httpOnly", httpOnly != FALSE);
    object->insert("sameSite", int(sameSite));
    return true;
}
using CookiesReply = std::function<void(bool, const QJsonArray &)>;
void readCookies(ICoreWebView2CookieManager *manager, CookiesReply reply)
{
    const HRESULT hr = manager->GetCookies(nullptr, Callback<ICoreWebView2GetCookiesCompletedHandler>(
        [reply](HRESULT hr, ICoreWebView2CookieList *list) -> HRESULT {
            UINT count = 0; QJsonArray cookies;
            if (FAILED(hr) || !list || FAILED(list->get_Count(&count)) || count > 256) { reply(false, {}); return S_OK; }
            for (UINT i = 0; i < count; ++i) {
                ComPtr<ICoreWebView2Cookie> cookie; QJsonObject object;
                if (FAILED(list->GetValueAtIndex(i, &cookie)) || !cookie || !cookieJson(cookie.Get(), &object)) { reply(false, {}); return S_OK; }
                cookies.append(object);
            }
            reply(true, WecomSessionStore::usableCookies(cookies, QDateTime::currentMSecsSinceEpoch() / 1000.0));
            return S_OK;
        }).Get());
    if (FAILED(hr)) reply(false, {});
}

// This object belongs to one hidden document peer. COM calls and the timer run on
// the WebView thread. Only completion metadata crosses back to the worker.
struct AttachmentDownload {
    WecomBrowser *browser;
    WecomBrowser::DownloadReply reply;
    QUrl initial, current;
    QString name, path;
    UINT64 id = 0;
    int redirects = 0;
    bool gzip = false;
    int httpStatus = 0;
    qint64 expected = 0, first = 0, end = 0; // [first,end), end == 0 requests the entire file
    int timeoutMs = 0, retries = 0;
    qint64 retryAt = 0;
    bool partial = false;
    QString validator;
    QElapsedTimer elapsed, navigationEnded;
    qint64 lastReceived = 0;
    qint64 lastProgressMs = 0;
    QTimer timer;
    ComPtr<ICoreWebView2DownloadOperation> operation;

    explicit AttachmentDownload(WecomBrowser *owner) : browser(owner)
    {
        QObject::connect(&timer, &QTimer::timeout, &timer, [this] { poll(); });
    }

    void finish(const QJsonObject &result)
    {
        if (!reply) return;
        timer.stop();
        auto done = std::move(reply);
        reply = {};
        if (operation && !result["ok"].toBool()) operation->Cancel();
        operation.Reset();
        initial.clear();
        current.clear();
        done(result);
    }

    void fail(const QString &code, const QString &message, const QString &serverCode = {})
    {
        const bool doc = WecomAttachment::document(current);
        finish(WecomAttachment::failure(doc ? "document" : "download", code,
            (doc ? QStringLiteral("企微文档接口：") : QStringLiteral("企微下载节点：")) + message,
            httpStatus, serverCode));
    }

    void starting(ICoreWebView2NavigationStartingEventArgs *args)
    {
        LPWSTR raw = nullptr;
        args->get_Uri(&raw);
        const QUrl url(QString::fromWCharArray(raw ? raw : L""), QUrl::StrictMode);
        CoTaskMemFree(raw);
        UINT64 nav = 0;
        BOOL redirected = FALSE;
        if (SUCCEEDED(args->get_NavigationId(&nav)) && SUCCEEDED(args->get_IsRedirected(&redirected))) {
            if (!id && !redirected && url == initial) {
                id = nav;
                return;
            }
            if (id && nav == id && redirected && ++redirects <= 3
                && WecomAttachment::allowedRedirect(current, url, name)) {
                current = url;
                gzip = false;
                httpStatus = 0;
                return;
            }
        }
        args->put_Cancel(TRUE);
        if (!id || nav == id)
            fail("invalid_attachment", QStringLiteral("附件跳转不受支持，请核对文件及登录状态。"));
    }

    // A 206 at a nonzero offset is a continuation of an existing file to Chromium.
    // Our download destination is an empty segment. Validate the server's 206 first,
    // then present its unchanged body as one self-contained download to this peer.
    bool adjusted = false, interceptionReady = false;
    int serial = 0;
    ComPtr<ICoreWebView2DevToolsProtocolEventReceiver> receiver;

    bool acceptRange(const QString &range, const QString &encoding, const QString &etag)
    {
        const auto wanted = QStringLiteral("bytes %1-%2/%3").arg(first).arg(end-1).arg(expected);
        if (!end || range != wanted || (!encoding.isEmpty() && encoding!="identity")) return false;
        partial = true;
        if (etag.startsWith('"') && etag.endsWith('"'))
            validator = QString::fromLatin1(QCryptographicHash::hash(etag.toUtf8(),QCryptographicHash::Sha256).toHex());
        return true;
    }

    static HRESULT protocol(ICoreWebView2 *web, LPCWSTR method, const QJsonObject &params,
                            std::function<void(HRESULT)> done = {})
    {
        const auto json = QString::fromUtf8(QJsonDocument(params).toJson(QJsonDocument::Compact)).toStdWString();
        return web->CallDevToolsProtocolMethod(method,json.c_str(),
            Callback<ICoreWebView2CallDevToolsProtocolMethodCompletedHandler>(
                [done](HRESULT hr,LPCWSTR) -> HRESULT {
                    if (done) done(hr);
                    return S_OK;
                }).Get());
    }

    void handleResponse(ICoreWebView2 *web, const QJsonObject &event)
    {
        const QJsonObject token{{"requestId",event["requestId"]}};
        const auto url = QUrl(event["request"].toObject()["url"].toString(),QUrl::StrictMode);
        if (!reply || !id || !first || url!=current || event["responseStatusCode"].toInt()!=206) {
            if (FAILED(protocol(web,L"Fetch.continueRequest",token)) && reply)
                fail("network_error",QStringLiteral("无法继续文档请求。"));
            return;
        }
        httpStatus = 206;
        const auto headers = event["responseHeaders"].toArray();
        const auto header = [&](const QString &key) {
            for (const auto &entry : headers) {
                const auto item = entry.toObject();
                if (item["name"].toString().compare(key,Qt::CaseInsensitive)==0)
                    return item["value"].toString().trimmed();
            }
            return QString();
        };
        const auto disposition = header("Content-Disposition");
        const auto type = header("Content-Type").section(';',0,0).trimmed().toLower();
        const auto length = header("Content-Length");
        const auto businessCode = header("X-C2C-RETCODE");
        auto cancel = token;
        cancel["errorReason"] = "Aborted";
        if (WecomAttachment::businessError(businessCode)
            || type=="text/html" || type=="application/xhtml+xml"
            || (!length.isEmpty() && length.toLongLong()!=end-first)
            || (WecomAttachment::downloadAgent(url) && !WecomAttachment::agentDispositionMatches(disposition,name))
            || !acceptRange(header("Content-Range"),header("Content-Encoding").toLower(),header("ETag"))) {
            protocol(web,L"Fetch.failRequest",cancel);
            fail("invalid_file",QStringLiteral("分段响应与所选附件不符。"),businessCode);
            return;
        }
        // Only local download metadata is needed. Do not forward credentials or tickets.
        const QJsonArray localHeaders{
            QJsonObject{{"name","Content-Type"},{"value","application/octet-stream"}},
            QJsonObject{{"name","Content-Length"},{"value",QString::number(end-first)}},
            QJsonObject{{"name","Content-Disposition"},{"value",disposition.isEmpty() ? QStringLiteral("attachment") : disposition}},
            QJsonObject{{"name","Cache-Control"},{"value","no-store"}}};
        auto params = token;
        params["responseCode"] = 200;
        params["responsePhrase"] = "OK";
        params["responseHeaders"] = localHeaders;
        adjusted = true;
        const auto failed = [this,life=QPointer<QTimer>(&timer),seq=serial,core=ComPtr<ICoreWebView2>(web),cancel](HRESULT hr) {
            if (SUCCEEDED(hr) || !life || seq!=serial || !reply) return;
            protocol(core.Get(),L"Fetch.failRequest",cancel);
            fail("range_unsupported",QStringLiteral("当前浏览器无法接收续传分段。"));
        };
        const auto hr = protocol(web,L"Fetch.continueResponse",params,failed);
        if (FAILED(hr)) failed(hr);
    }

    void startRange(ICoreWebView2 *web, const std::function<void()> &navigate)
    {
        if (!first || interceptionReady) {
            navigate();
            return;
        }
        const QPointer<QTimer> life(&timer);
        EventRegistrationToken token{};
        if (!receiver && (FAILED(web->GetDevToolsProtocolEventReceiver(L"Fetch.requestPaused",&receiver))
            || FAILED(receiver->add_DevToolsProtocolEventReceived(
                Callback<ICoreWebView2DevToolsProtocolEventReceivedEventHandler>(
                    [this,life](ICoreWebView2 *sender,ICoreWebView2DevToolsProtocolEventReceivedEventArgs *args) -> HRESULT {
                        if (!life) return S_OK;
                        LPWSTR raw = nullptr;
                        args->get_ParameterObjectAsJson(&raw);
                        const auto event = QJsonDocument::fromJson(QString::fromWCharArray(raw ? raw : L"").toUtf8()).object();
                        CoTaskMemFree(raw);
                        handleResponse(sender,event);
                        return S_OK;
                    }).Get(),&token)))) {
            fail("range_unsupported",QStringLiteral("当前浏览器不支持续传分段。"));
            return;
        }
        QJsonArray patterns;
        for (const auto pattern : {"https://doc.weixin.qq.com/diskagent/download*",
                                   "https://shfront.wxwork.qq.com/downloadobject*",
                                   "https://doc.weixin.qq.com/webdisk/download*"})
            patterns.append(QJsonObject{{"urlPattern",pattern},{"resourceType","Document"},{"requestStage","Response"}});
        const auto enabled = [this,life,seq=serial,navigate](HRESULT hr) {
            if (!life || seq!=serial || !reply) return;
            if (FAILED(hr)) {
                fail("range_unsupported",QStringLiteral("当前浏览器不支持续传分段。"));
                return;
            }
            interceptionReady = true;
            navigate();
        };
        const auto hr = protocol(web,L"Fetch.enable",{{"patterns",patterns}},enabled);
        if (FAILED(hr)) enabled(hr);
    }

    void response(const QUrl &url, ICoreWebView2WebResourceResponseView *view)
    {
        if (!reply || !id || url != current || !view) return;
        int status = 0;
        if (FAILED(view->get_StatusCode(&status)) || (status >= 300 && status < 400)) return;
        if (adjusted && status==200) return; // The actual 206 was checked before local delivery.
        httpStatus = status;
        ComPtr<ICoreWebView2HttpResponseHeaders> headers;
        LPWSTR raw = nullptr;
        if (SUCCEEDED(view->get_Headers(&headers)) && headers)
            headers->GetHeader(L"X-C2C-RETCODE", &raw);
        const QString serverCode = QString::fromWCharArray(raw ? raw : L"").trimmed();
        CoTaskMemFree(raw);
        if ((status == 200 || status == 206) && !WecomAttachment::businessError(serverCode)) {
            const auto header = [&](LPCWSTR key) {
                LPWSTR value = nullptr;
                if (headers) headers->GetHeader(key,&value);
                const auto text = QString::fromWCharArray(value ? value : L"").trimmed();
                CoTaskMemFree(value);
                return text;
            };
            const auto encoding = header(L"Content-Encoding").toLower();
            if (status == 206) {
                // A native Resume manages its own offset. Only publish its full, verified file.
                if (retries && !partial) return;
                if (!acceptRange(header(L"Content-Range"),encoding,header(L"ETag"))) {
                    fail("invalid_file",QStringLiteral("分段范围或编码与请求不符，已停止续传。"));
                    return;
                }
            } else {
                partial = false; // A server ignoring Range must supply the entire file.
                gzip = encoding=="gzip";
            }
            return;
        }
        if (end && status==416 && !WecomAttachment::businessError(serverCode)) {
            fail("range_unsupported",QStringLiteral("下载节点不接受分段请求。"));
            return;
        }
        if (status == 401 || status == 403)
            fail("access_denied", QStringLiteral("请检查附件权限或重新扫码。"), serverCode);
        else
            fail("attachment_failed", QStringLiteral("文件请求失败。"), serverCode);
    }

    void accept(ICoreWebView2DownloadStartingEventArgs *args)
    {
        // Never let a late or unrelated download open a dialog or choose a path.
        args->put_Handled(TRUE);
        ComPtr<ICoreWebView2DownloadOperation> incoming;
        if (!reply || !id || operation || FAILED(args->get_DownloadOperation(&incoming)) || !incoming) {
            args->put_Cancel(TRUE);
            return;
        }
        LPWSTR raw = nullptr;
        incoming->get_Uri(&raw);
        const QUrl url(QString::fromWCharArray(raw ? raw : L""), QUrl::StrictMode);
        CoTaskMemFree(raw);
        raw = nullptr;
        const HRESULT mimeResult = incoming->get_MimeType(&raw);
        const QString mime = QString::fromWCharArray(raw ? raw : L"").section(';',0,0).trimmed().toLower();
        CoTaskMemFree(raw);
        INT64 total = -1;
        if ((url != current && url != initial) || FAILED(mimeResult)
            || mime == "text/html" || mime == "application/xhtml+xml"
            || FAILED(incoming->get_TotalBytesToReceive(&total))
            || (!WecomAttachment::plausibleDownloadSize(total,expected,gzip) && !(end && total==end-first))) {
            args->put_Cancel(TRUE);
            fail("invalid_file", QStringLiteral("下载地址、类型或大小与附件不符。"));
            return;
        }
        if (WecomAttachment::downloadAgent(current)) {
            raw = nullptr;
            const HRESULT result = incoming->get_ContentDisposition(&raw);
            const QString disposition = QString::fromWCharArray(raw ? raw : L"");
            CoTaskMemFree(raw);
            if (FAILED(result) || !WecomAttachment::agentDispositionMatches(disposition, name)) {
                args->put_Cancel(TRUE);
                fail("invalid_file", QStringLiteral("文档下载返回的文件名与工单附件不符。"));
                return;
            }
        }
        const auto destination = QDir::toNativeSeparators(path).toStdWString();
        if (FAILED(args->put_ResultFilePath(destination.c_str()))) {
            args->put_Cancel(TRUE);
            fail("file_error", QStringLiteral("无法设置附件临时路径。"));
            return;
        }
        if (first && partial && !adjusted) {
            args->put_Cancel(TRUE);
            fail("range_unsupported",QStringLiteral("浏览器无法按独立文件接收分段。"));
            return;
        }
        operation = incoming;
    }

    void poll()
    {
        if (!reply) return;
        const qint64 now = elapsed.elapsed();
        if (now >= timeoutMs) {
            fail("wecom_timeout", QStringLiteral("单个附件下载超过 60 分钟。"));
            return;
        }
        // A navigation turned into a download may complete as canceled before DownloadStarting.
        if (!operation) {
            if (now >= DiagnosticDownloads::FileIdleTimeoutMs) {
                fail("wecom_timeout", QStringLiteral("等待附件下载开始超过 10 分钟。"));
                return;
            }
            if (navigationEnded.isValid() && navigationEnded.hasExpired(3000))
                fail("attachment_failed", QStringLiteral("未收到附件，请核对文件权限与登录状态。"));
            return;
        }
        COREWEBVIEW2_DOWNLOAD_STATE state{};
        INT64 received = 0;
        if (FAILED(operation->get_State(&state)) || FAILED(operation->get_BytesReceived(&received))) {
            fail("network_error",QStringLiteral("无法获取附件下载状态。"));
            return;
        }
        const auto size = partial ? end-first : expected;
        if (state == COREWEBVIEW2_DOWNLOAD_STATE_INTERRUPTED) {
            COREWEBVIEW2_DOWNLOAD_INTERRUPT_REASON reason{};
            BOOL resumable = FALSE;
            operation->get_InterruptReason(&reason);
            const bool network = reason == COREWEBVIEW2_DOWNLOAD_INTERRUPT_REASON_NETWORK_FAILED
                || reason == COREWEBVIEW2_DOWNLOAD_INTERRUPT_REASON_NETWORK_TIMEOUT
                || reason == COREWEBVIEW2_DOWNLOAD_INTERRUPT_REASON_NETWORK_DISCONNECTED
                || reason == COREWEBVIEW2_DOWNLOAD_INTERRUPT_REASON_NETWORK_SERVER_DOWN;
            if (end && (reason==COREWEBVIEW2_DOWNLOAD_INTERRUPT_REASON_SERVER_NO_RANGE
                     || reason==COREWEBVIEW2_DOWNLOAD_INTERRUPT_REASON_SERVER_BAD_CONTENT)) {
                fail("range_unsupported",QStringLiteral("浏览器无法处理分段下载。"));
            } else if (now-lastProgressMs >= DiagnosticDownloads::FileIdleTimeoutMs) {
                fail("wecom_timeout",QStringLiteral("附件下载连续 10 分钟没有进度。"));
            } else if (network && !partial && retries<3 && SUCCEEDED(operation->get_CanResume(&resumable)) && resumable) {
                if (!retryAt) retryAt = now + (1000 << retries);
                if (now < retryAt) return;
                ++retries;
                retryAt = 0;
                if (FAILED(operation->Resume())) fail("network_error",QStringLiteral("浏览器无法恢复下载。"));
            } else {
                fail(network ? "network_error" : "attachment_failed",QStringLiteral("下载中断，请检查网络和可用空间。"));
            }
        } else if (received > size || (state == COREWEBVIEW2_DOWNLOAD_STATE_COMPLETED && !gzip && received != size)) {
            fail("invalid_file", QStringLiteral("下载内容长度与工单不符。"));
        } else if (state == COREWEBVIEW2_DOWNLOAD_STATE_COMPLETED) {
            finish({{"ok",true},{"partial",partial},{"validator",validator}});
        } else if (received > lastReceived) {
            lastReceived = received;
            lastProgressMs = now;
            // Encoded bytes cannot be compared to the decoded size on the issue.
            emit browser->attachmentProgress(received + (partial ? first : 0), gzip ? 0 : expected);
        } else if (now - lastProgressMs >= DiagnosticDownloads::FileIdleTimeoutMs) {
            fail("wecom_timeout", QStringLiteral("附件下载连续 10 分钟没有进度。"));
        }
    }
};
}

struct WecomBrowser::Impl {
    std::unique_ptr<AttachmentDownload> attachment;
    bool downloadEventsReady = false;
    ComPtr<ICoreWebView2Controller> controller;
    ComPtr<ICoreWebView2> web;
    ComPtr<ICoreWebView2CookieManager> cookies;
    HMODULE loader = nullptr;
    bool comInitialized = false;
    bool initializing = false;
    bool sessionReady = false;
    bool resetting = false;
    bool dataRendering = false;
    bool retryPendingNavigation = false;
    HWND host = nullptr;
    QByteArray savedDigest;
    quint64 generation = 0;
    UINT64 navigationId = 0;
    quint64 targetEpoch = 0;
    QUrl pendingUrl;
    QUrl navigatedUrl;
    QJsonObject initialTarget;
    QString channel = QUuid::createUuid().toString(QUuid::WithoutBraces);
    QString profileDirectory;
    std::shared_ptr<QLockFile> profileLock;
    int nextRequest = 0;
    QMap<int, Reply> replies;
};

WecomBrowser::WecomBrowser(QWidget *parent, const QString &profileDirectory) : QWidget(parent), d(new Impl)
{
    d->profileDirectory = profileDirectory.isEmpty() ? defaultProfileDirectory() : profileDirectory;
    // Peers may be created before the document page has initialized its WebView.
    // Share one lock object even in that case. Acquisition stays lazy on the GUI thread.
    d->profileLock = std::make_shared<QLockFile>(QDir(d->profileDirectory).filePath("reader.lock"));
    d->profileLock->setStaleLockTime(0);
    setAttribute(Qt::WA_NativeWindow);
    setMinimumSize(480, 420);
}

QString WecomBrowser::defaultProfileDirectory()
{
    const QString root = LemonWorkToolPaths::userDataDirectory();
    return root.isEmpty() ? QString() : QDir(root).filePath("WecomWebView");
}

QString WecomBrowser::diagnosticId() const { return d->channel; }

QUrl WecomBrowser::resolveReusableTarget(const QUrl &navigation, const QUrl &requested,
    const QJsonObject &initialTarget)
{
    if (!isDocumentOrigin(navigation) || !isDocumentOrigin(requested)
        || navigation.path() != requested.path() || !requested.path().startsWith("/smartsheet/")
        || !navigation.userInfo().isEmpty() || !requested.userInfo().isEmpty()) return {};
    QUrlQuery previous(navigation), query(requested);
    for (const auto &items : {previous.queryItems(), query.queryItems()}) {
        QSet<QString> keys;
        for (const auto &item : items) {
            if (keys.contains(item.first)) return {};
            keys.insert(item.first);
        }
    }
    if (!query.hasQueryItem("viewId") && previous.queryItemValue("tab") != query.queryItemValue("tab")) return {};
    for (const auto &key : {QStringLiteral("tab"), QStringLiteral("viewId")}) {
        if (query.hasQueryItem(key)) {
            if (query.queryItemValue(key).isEmpty()) return {};
        } else {
            // Removing an explicit selector asks for the site's default, not the old selector.
            if (previous.hasQueryItem(key)) return {};
            if (initialTarget.value("documentId").toString() != requested.path().section('/', -1)) return {};
            const QString resolved = initialTarget.value(key == "tab" ? "sheetId" : "viewId").toString();
            if (resolved.isEmpty()) return {};
            query.addQueryItem(key, resolved);
        }
        previous.removeAllQueryItems(key);
    }
    QUrlQuery remaining(query);
    remaining.removeAllQueryItems("tab"); remaining.removeAllQueryItems("viewId");
    auto left = previous.queryItems(QUrl::FullyEncoded), right = remaining.queryItems(QUrl::FullyEncoded);
    std::sort(left.begin(), left.end()); std::sort(right.begin(), right.end());
    // Sharing/auth and unknown query parameters retain their meaning; only order and fragment are ignored.
    if (left != right) return {};
    QUrl resolved(requested); resolved.setQuery(query); resolved.setFragment(QString());
    return resolved;
}

QUrl WecomBrowser::reusableDocumentUrl(const QUrl &url) const
{
    if (!d->web || !d->sessionReady || d->resetting || !d->host || !IsWindow(d->host)
        || !windowHandle() || !windowHandle()->handle() || !d->pendingUrl.isEmpty()) return {};
    return resolveReusableTarget(d->navigatedUrl, url, d->initialTarget);
}

WecomBrowser::~WecomBrowser()
{
    cancelRequests();
    if (d->controller) d->controller->Close();
    d->cookies.Reset();
    d->web.Reset();
    d->controller.Reset();
    // Keep the tiny loader loaded: asynchronous environment creation may still finish.
    if (d->comInitialized) CoUninitialize();
}

void WecomBrowser::navigate(const QUrl &url)
{
    ++d->targetEpoch;
    d->initialTarget = {};
    if (!isDocumentOrigin(url) && !WecomDocument::isEditorUrl(url)) { emit browserError(QStringLiteral("仅允许打开企业微信文档网站。")); return; }
    d->pendingUrl = url;
    d->retryPendingNavigation = true;
    qInfo().noquote() << "[WecomBrowser] navigate browser=" << d->channel
        << "host=" << url.host() << "document=" << (WecomDocument::isEditorUrl(url) ? url.path().section('/', -1) : QString())
        << "generation=" << d->generation << "controller=" << bool(d->controller)
        << "nativeValid=" << bool(d->host && IsWindow(d->host));
    cancelRequests();
    if (d->web && (!d->host || !IsWindow(d->host) || !windowHandle() || !windowHandle()->handle())) {
        resetFailedBrowser(QStringLiteral("文档窗口已关闭，正在重建后台浏览器。"));
        return;
    }
    navigatePending();
}

quintptr WecomBrowser::ensureNativeHost()
{
    // QWidget::winId() can retain its old value after Qt 5.12 handles a native
    // title-bar Close. Recreate the QWindow chain, then use its current HWND.
    if (!windowHandle()) (void)winId();
    QList<QWindow *> windows;
    for (auto *window = windowHandle(); window; window = window->parent()) windows.prepend(window);
    for (auto *window : windows) window->create();
    const auto id = windowHandle() ? windowHandle()->winId() : WId(0);
    const auto host = reinterpret_cast<HWND>(id);
    qInfo().noquote() << "[WecomBrowser] native-host browser=" << d->channel
        << "hwnd=" << quintptr(host) << "valid=" << bool(IsWindow(host));
    return IsWindow(host) ? quintptr(host) : 0;
}

void WecomBrowser::navigatePending()
{
    if (d->pendingUrl.isEmpty() || d->resetting) return;
    if (!d->web) { initialize(); return; }
    if (!d->sessionReady) return;
    const auto address = d->pendingUrl.toString(QUrl::FullyEncoded).toStdWString();
    const HRESULT hr = d->web->Navigate(address.c_str());
    if (FAILED(hr)) {
        reportBrowserError(QStringLiteral("打开企业微信文档"), hr);
    } else {
        d->navigatedUrl = d->pendingUrl;
        d->pendingUrl.clear();
    }
}

void WecomBrowser::reportBrowserError(const QString &stage, long result)
{
    qWarning().noquote() << "[WecomBrowser] error browser=" << d->channel << "stage=" << stage
        << "hresult=" << QString::number(quint32(result), 16) << "generation=" << d->generation;
    if (isBrowserUnavailable(result)) {
        resetFailedBrowser(QStringLiteral("%1失败（0x%2）。企业微信浏览器状态已失效，请重新获取。")
            .arg(stage).arg(quint32(result), 8, 16, QChar('0')));
    } else {
        emit browserError(hrError(stage, result));
    }
}

void WecomBrowser::resetFailedBrowser(const QString &message)
{
    if (d->resetting) return;
    d->resetting = true;
    qInfo().noquote() << "[WecomBrowser] reset browser=" << d->channel << "generation=" << d->generation;
    ++d->generation;
    cancelRequests();
    QTimer::singleShot(0, this, [this, message]() {
        if (d->controller) d->controller->Close();
        d->attachment.reset();
        d->cookies.Reset();
        d->web.Reset();
        d->controller.Reset();
        d->host = nullptr;
        d->navigatedUrl.clear();
        d->initializing = false;
        d->sessionReady = false;
        if (d->retryPendingNavigation && !d->pendingUrl.isEmpty()) {
            d->retryPendingNavigation = false;
            const QPointer<WecomBrowser> guard(this);
            emit sessionStatus(QStringLiteral("企业微信浏览器状态已失效，正在重新连接。"));
            if (!guard) return;
            QTimer::singleShot(BrowserRestartDelayMs, this, [this]() {
                d->resetting = false;
                navigatePending();
            });
            return;
        }
        d->resetting = false;
        d->pendingUrl.clear();
        const QPointer<WecomBrowser> guard(this);
        emit sessionStatus(QStringLiteral("企业微信浏览器已断开，下次读取会重新连接。"));
        if (guard) emit browserError(message);
    });
}

void WecomBrowser::initialize()
{
    if (d->initializing || d->web) return;
    if (!d->comInitialized) {
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (FAILED(hr)) { reportBrowserError(QStringLiteral("初始化企业微信浏览器"), hr); return; }
        d->comInitialized = true;
    }
    if (!d->loader) {
        const auto path = QDir(QCoreApplication::applicationDirPath()).filePath("WebView2Loader.dll").toStdWString();
        d->loader = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    }
    using CreateEnvironment = HRESULT (STDAPICALLTYPE *)(PCWSTR, PCWSTR, ICoreWebView2EnvironmentOptions *, ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *);
    auto create = d->loader ? reinterpret_cast<CreateEnvironment>(GetProcAddress(d->loader, "CreateCoreWebView2EnvironmentWithOptions")) : nullptr;
    if (!create) { emit browserError(QStringLiteral("缺少 WebView2Loader.dll，请使用完整程序目录运行。")); return; }
    const QString profile = d->profileDirectory;
    if (profile.isEmpty() || !QDir().mkpath(profile)) {
        emit browserError(QStringLiteral("无法创建企业微信登录配置目录。")); return;
    }
    if (!d->profileLock->isLocked() && !d->profileLock->tryLock()) {
        emit browserError(QStringLiteral("企业微信浏览器配置正在使用或无法锁定，请等待其他读取任务退出后再试。"));
        return;
    }
    d->initializing = true;
    qInfo().noquote() << "[WecomBrowser] environment-create browser=" << d->channel
        << "savedSession=" << hasSavedSession();
    QPointer<WecomBrowser> guard(this);
    const auto generation = d->generation;
    const auto folder = QDir::toNativeSeparators(profile).toStdWString();
    HRESULT hr = create(nullptr, folder.c_str(), nullptr,
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
        [guard, generation](HRESULT result, ICoreWebView2Environment *environment) -> HRESULT {
            if (!guard || guard->d->generation != generation) return S_OK;
            if (FAILED(result) || !environment) {
                guard->d->initializing = false;
                guard->reportBrowserError(QStringLiteral("创建企业微信浏览器环境"), FAILED(result) ? result : E_FAIL);
                return S_OK;
            }
            guard->d->host = reinterpret_cast<HWND>(guard->ensureNativeHost());
            if (!guard->d->host) {
                guard->d->initializing = false;
                guard->reportBrowserError(QStringLiteral("重建企业微信窗口"), HRESULT_FROM_WIN32(ERROR_INVALID_WINDOW_HANDLE));
                return S_OK;
            }
            const HRESULT controllerResult = environment->CreateCoreWebView2Controller(guard->d->host,
                Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                [guard, generation](HRESULT result, ICoreWebView2Controller *controller) -> HRESULT {
                    if (!guard || guard->d->generation != generation) { if (controller) controller->Close(); return S_OK; }
                    auto &state = *guard->d;
                    state.initializing = false;
                    if (FAILED(result) || !controller) {
                        guard->reportBrowserError(QStringLiteral("创建企业微信登录窗口"), FAILED(result) ? result : E_FAIL);
                        return S_OK;
                    }
                    state.controller = controller;
                    qInfo().noquote() << "[WecomBrowser] controller-ready browser=" << state.channel << "generation=" << generation;
                    controller->get_CoreWebView2(&state.web);
                    if (!state.web) { emit guard->browserError(QStringLiteral("无法初始化登录页面。")); return S_OK; }
                    ComPtr<ICoreWebView2Settings> settings;
                    state.web->get_Settings(&settings);
                    if (settings) {
                        settings->put_AreDefaultContextMenusEnabled(FALSE);
                        settings->put_AreDevToolsEnabled(FALSE);
                        settings->put_IsStatusBarEnabled(FALSE);
                    }
                    EventRegistrationToken token{};
                    const HRESULT startingResult = state.web->add_NavigationStarting(Callback<ICoreWebView2NavigationStartingEventHandler>(
                        [guard, generation](ICoreWebView2 *, ICoreWebView2NavigationStartingEventArgs *args) -> HRESULT {
                            if (!guard || guard->d->generation != generation) return S_OK;
                            if (guard->d->attachment) {
                                if (guard->d->attachment->reply) guard->d->attachment->starting(args);
                                else args->put_Cancel(TRUE);
                                return S_OK;
                            }
                            args->get_NavigationId(&guard->d->navigationId);
                            qInfo().noquote() << "[WecomBrowser] navigation-start browser=" << guard->d->channel
                                << "navigationId=" << guard->d->navigationId;
                            return S_OK;
                        }).Get(), &token);
                    state.web->add_ProcessFailed(Callback<ICoreWebView2ProcessFailedEventHandler>(
                        [guard, generation](ICoreWebView2 *, ICoreWebView2ProcessFailedEventArgs *args) -> HRESULT {
                            if (!guard || guard->d->generation != generation) return S_OK;
                            COREWEBVIEW2_PROCESS_FAILED_KIND kind{};
                            if (SUCCEEDED(args->get_ProcessFailedKind(&kind))
                                && (kind == COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED
                                    || kind == COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED
                                    || kind == COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_UNRESPONSIVE)) {
                                guard->resetFailedBrowser(QStringLiteral("企业微信浏览器中断，请重新获取。"));
                            }
                            return S_OK;
                        }).Get(), &token);
                    const HRESULT completedResult = state.web->add_NavigationCompleted(Callback<ICoreWebView2NavigationCompletedEventHandler>(
                        [guard, generation](ICoreWebView2 *, ICoreWebView2NavigationCompletedEventArgs *args) -> HRESULT {
                            if (!guard || guard->d->generation != generation) return S_OK;
                            UINT64 navigationId = 0; args->get_NavigationId(&navigationId);
                            if (guard->d->attachment) {
                                auto &job = *guard->d->attachment;
                                if (job.reply && navigationId == job.id) {
                                    job.navigationEnded.start();
                                    ComPtr<ICoreWebView2NavigationCompletedEventArgs2> details;
                                    int status = 0;
                                    if (SUCCEEDED(args->QueryInterface(IID_PPV_ARGS(details.GetAddressOf())))
                                        && SUCCEEDED(details->get_HttpStatusCode(&status)) && status > 0)
                                        job.httpStatus = job.adjusted ? 206 : status;
                                }
                                return S_OK;
                            }
                            if (guard->d->navigationId && navigationId != guard->d->navigationId) {
                                qInfo().noquote() << "[WecomBrowser] stale-navigation browser=" << guard->d->channel << "navigationId=" << navigationId;
                                return S_OK;
                            }
                            BOOL success = FALSE; args->get_IsSuccess(&success);
                            COREWEBVIEW2_WEB_ERROR_STATUS status{}; args->get_WebErrorStatus(&status);
                            qInfo().noquote() << "[WecomBrowser] navigation-complete browser=" << guard->d->channel
                                << "success=" << bool(success) << "webError=" << int(status) << "navigationId=" << navigationId;
                            if (!success && status == COREWEBVIEW2_WEB_ERROR_STATUS_OPERATION_CANCELED) return S_OK;
                            emit guard->navigationFinished(success != FALSE);
                            if (!success && guard) {
                                guard->d->navigatedUrl.clear();
                                emit guard->browserError(QStringLiteral("企业微信网页加载失败，请检查网络及页面状态。"));
                            }
                            return S_OK;
                        }).Get(), &token);
                    state.web->add_NewWindowRequested(Callback<ICoreWebView2NewWindowRequestedEventHandler>(
                        [guard, generation](ICoreWebView2 *, ICoreWebView2NewWindowRequestedEventArgs *args) -> HRESULT {
                            args->put_Handled(TRUE);
                            if (!guard || guard->d->generation != generation) return S_OK;
                            LPWSTR uri = nullptr; args->get_Uri(&uri);
                            QUrl url(QString::fromWCharArray(uri ? uri : L"")); CoTaskMemFree(uri);
                            // Official authentication links only. No shell/protocol execution.
                            if (url.scheme() == "https" && (url.host().endsWith(".weixin.qq.com") || url.host() == "open.work.weixin.qq.com")) {
                                auto address = url.toString(QUrl::FullyEncoded).toStdWString(); guard->d->web->Navigate(address.c_str());
                            }
                            return S_OK;
                        }).Get(), &token);
                    state.web->add_PermissionRequested(Callback<ICoreWebView2PermissionRequestedEventHandler>(
                        [](ICoreWebView2 *, ICoreWebView2PermissionRequestedEventArgs *args) -> HRESULT {
                            args->put_State(COREWEBVIEW2_PERMISSION_STATE_DENY); return S_OK;
                        }).Get(), &token);
                    state.web->add_WebMessageReceived(Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                        [guard, generation](ICoreWebView2 *, ICoreWebView2WebMessageReceivedEventArgs *args) -> HRESULT {
                            if (!guard || guard->d->generation != generation) return S_OK;
                            LPWSTR source = nullptr; args->get_Source(&source);
                            QUrl origin(QString::fromWCharArray(source ? source : L"")); CoTaskMemFree(source);
                            if (!isDocumentOrigin(origin)) return S_OK;
                            LPWSTR json = nullptr; args->get_WebMessageAsJson(&json);
                            QByteArray raw = QString::fromWCharArray(json ? json : L"").toUtf8(); CoTaskMemFree(json);
                            if (raw.size() > MaxResponseBytes * 2) return S_OK;
                            const QJsonObject object = QJsonDocument::fromJson(raw).object();
                            if (object.value("channel").toString() != guard->d->channel) return S_OK;
                            const int id = object.value("id").toInt();
                            auto it = guard->d->replies.find(id);
                            if (it == guard->d->replies.end()) return S_OK;
                            Reply callback = it.value(); guard->d->replies.erase(it);
                            if (!object.value("ok").toBool()) callback({}, QStringLiteral("文档读取失败，请检查网络或重新扫码登录。"));
                            else if (!object.value("body").isObject()) callback({}, QStringLiteral("文档接口返回了非预期数据，请重新登录。"));
                            else callback(object.value("body").toObject(), {});
                            return S_OK;
                        }).Get(), &token);
                    ComPtr<ICoreWebView2_2> web2;
                    if (FAILED(state.web.As(&web2))) { emit guard->browserError(QStringLiteral("WebView2 Runtime 版本过低，请更新后重试。")); return S_OK; }
                    web2->get_CookieManager(&state.cookies);
                    web2->add_DOMContentLoaded(Callback<ICoreWebView2DOMContentLoadedEventHandler>(
                        [guard, generation](ICoreWebView2 *, ICoreWebView2DOMContentLoadedEventArgs *args) -> HRESULT {
                            UINT64 navigationId = 0; args->get_NavigationId(&navigationId);
                            if (guard && guard->d->generation == generation
                                && (!guard->d->navigationId || guard->d->navigationId == navigationId)) emit guard->documentDomLoaded();
                            return S_OK;
                        }).Get(), &token);
                    const HRESULT responseResult = web2->add_WebResourceResponseReceived(Callback<ICoreWebView2WebResourceResponseReceivedEventHandler>(
                        [guard, generation](ICoreWebView2 *, ICoreWebView2WebResourceResponseReceivedEventArgs *args) -> HRESULT {
                            if (!guard || guard->d->generation != generation) return S_OK;
                            ComPtr<ICoreWebView2WebResourceRequest> request;
                            if (FAILED(args->get_Request(&request)) || !request) return S_OK;
                            LPWSTR uri = nullptr; request->get_Uri(&uri);
                            QUrl url(QString::fromWCharArray(uri ? uri : L"")); CoTaskMemFree(uri);
                            if (!isDocumentOrigin(url) && !guard->d->attachment) return S_OK;
                            ComPtr<ICoreWebView2WebResourceResponseView> response;
                            if (FAILED(args->get_Response(&response)) || !response) return S_OK;
                            if (guard->d->attachment) {
                                guard->d->attachment->response(url, response.Get());
                                return S_OK;
                            }
                            int status = 0; response->get_StatusCode(&status);
                            if (status >= 400) qWarning().noquote() << "[WecomBrowser] http-error browser=" << guard->d->channel
                                << "httpStatus=" << status << "documentApi=" << url.path().startsWith("/dop-api/");
                            if (url.path() != "/dop-api/opendoc") return S_OK;
                            qInfo().noquote() << "[WecomBrowser] opendoc-response browser=" << guard->d->channel << "httpStatus=" << status;
                            if (status != 200) return S_OK;
                            response->GetContent(Callback<ICoreWebView2WebResourceResponseViewGetContentCompletedHandler>(
                                [guard, url, generation](HRESULT result, IStream *stream) -> HRESULT {
                                    if (!guard || guard->d->generation != generation || FAILED(result) || !stream) return S_OK;
                                    QByteArray bytes; char buffer[16384]; ULONG count = 0;
                                    while (SUCCEEDED(stream->Read(buffer, sizeof(buffer), &count)) && count) {
                                        if (bytes.size() + int(count) > MaxResponseBytes) return S_OK;
                                        bytes.append(buffer, int(count));
                                    }
                                    const auto document = QJsonDocument::fromJson(bytes);
                                    if (document.isObject()) emit guard->bootstrapReceived(url, document.object());
                                    return S_OK;
                                }).Get());
                            return S_OK;
                        }).Get(), &token);
                    state.downloadEventsReady = SUCCEEDED(startingResult) && SUCCEEDED(completedResult)
                        && SUCCEEDED(responseResult);
                    guard->syncBounds();
                    guard->restoreSession();
                    return S_OK;
                }).Get());
            if (FAILED(controllerResult) && guard) {
                guard->d->initializing = false;
                guard->reportBrowserError(QStringLiteral("创建企业微信登录窗口"), controllerResult);
            }
            return S_OK;
        }).Get());
    if (FAILED(hr)) { d->initializing = false; reportBrowserError(QStringLiteral("创建企业微信浏览器环境"), hr); }
}

bool WecomBrowser::hasSavedSession() const
{ return !d->profileDirectory.isEmpty() && QFileInfo::exists(QDir(d->profileDirectory).filePath("session.dat")); }

void WecomBrowser::restoreSession()
{
    QJsonArray saved; QString error;
    const bool loaded = WecomSessionStore::load(QDir(d->profileDirectory).filePath("session.dat"), &saved, &error);
    qInfo().noquote() << "[WecomSession] restore browser=" << d->channel << "fileExists=" << hasSavedSession()
        << "loaded=" << loaded << "cookieCount=" << saved.size() << "error=" << !error.isEmpty();
    QPointer<WecomBrowser> guard(this);
    const auto generation = d->generation;
    auto done = std::make_shared<bool>(false);
    auto finish = [guard, done, generation](const QString &message) {
        if (!guard || *done || guard->d->generation != generation) return;
        *done = true; guard->d->sessionReady = true;
        if (!message.isEmpty()) emit guard->sessionStatus(message);
        if (guard) QTimer::singleShot(0, guard, [guard, generation]() {
            if (guard && guard->d->generation == generation) guard->navigatePending();
        });
    };
    if (!loaded || saved.isEmpty() || !d->cookies) { finish(error); return; }
    QTimer::singleShot(10000, this, [finish]() { finish(QStringLiteral("恢复本地登录超时，将使用官方页面验证登录。")); });
    readCookies(d->cookies.Get(), [guard, done, finish, saved, generation](bool ok, const QJsonArray &existing) {
        if (!guard || *done || guard->d->generation != generation) return;
        if (!ok) { finish(QStringLiteral("无法恢复本地登录，请在官方页面验证登录。")); return; }
        QSet<QString> keys;
        for (const auto &value : existing) keys.insert(cookieKey(value.toObject()));
        bool restored = true;
        int imported = 0;
        for (const auto &value : saved) {
            const auto object = value.toObject();
            // Browser-managed cookies may be newer than our backup; only restore missing ones.
            if (keys.contains(cookieKey(object))) continue;
            ComPtr<ICoreWebView2Cookie> cookie;
            auto wide = [&object](const char *key) { return object.value(key).toString().toStdWString(); };
            HRESULT hr = guard->d->cookies->CreateCookie(wide("name").c_str(), wide("value").c_str(), wide("domain").c_str(), wide("path").c_str(), &cookie);
            if (SUCCEEDED(hr) && cookie) hr = cookie->put_Expires(object.value("expires").toDouble());
            if (SUCCEEDED(hr) && cookie) hr = cookie->put_IsSecure(object.value("secure").toBool());
            if (SUCCEEDED(hr) && cookie) hr = cookie->put_IsHttpOnly(object.value("httpOnly").toBool());
            if (SUCCEEDED(hr) && cookie) hr = cookie->put_SameSite(COREWEBVIEW2_COOKIE_SAME_SITE_KIND(object.value("sameSite").toInt()));
            if (SUCCEEDED(hr) && cookie) hr = guard->d->cookies->AddOrUpdateCookie(cookie.Get());
            if (FAILED(hr) || !cookie) restored = false;
            else ++imported;
        }
        qInfo().noquote() << "[WecomSession] restored browser=" << guard->d->channel
            << "existingCount=" << existing.size() << "importedCount=" << imported << "success=" << restored;
        finish(restored ? QStringLiteral("已恢复本地登录记录，正在向企业微信验证是否有效。")
            : QStringLiteral("部分登录记录无法恢复，请在官方页面验证登录。"));
    });
}

void WecomBrowser::saveSession(SessionReply reply)
{
    if (!d->cookies) {
        qWarning().noquote() << "[WecomSession] save-unavailable browser=" << d->channel << "reason=no-cookie-manager";
        reply(QStringLiteral("无法保存本地登录记录，下次打开可能需要重新扫码。")); return;
    }
    QPointer<WecomBrowser> guard(this); auto done = std::make_shared<bool>(false);
    const auto generation = d->generation;
    auto finish = [guard, done, reply, generation](const QString &error) {
        if (!guard || *done) return;
        *done = true;
        const QString outcome = guard->d->generation == generation ? error
            : QStringLiteral("浏览器已重新连接，本次会话保存中断，请稍后重试。");
        qInfo().noquote() << "[WecomSession] save-complete browser=" << guard->d->channel << "success=" << outcome.isEmpty();
        emit guard->sessionStatus(outcome.isEmpty() ? QStringLiteral("登录记录已加密保存，可供其他文档复用；有效性以文档访问结果为准。") : outcome);
        if (guard) reply(outcome);
    };
    QTimer::singleShot(10000, this, [finish]() { finish(QStringLiteral("保存登录超时，下次打开可能需要重新扫码。")); });
    readCookies(d->cookies.Get(), [guard, done, finish, generation](bool ok, const QJsonArray &cookies) {
        if (!guard || *done) return;
        if (guard->d->generation != generation) { finish({}); return; }
        QString error;
        qInfo().noquote() << "[WecomSession] enumerate browser=" << guard->d->channel << "success=" << ok << "cookieCount=" << cookies.size();
        if (!ok) error = QStringLiteral("无法保存本地登录记录，下次打开可能需要重新扫码。");
        else if (cookies.isEmpty()) {
            // A login page or transient empty response must not erase the last backup.
            error = QStringLiteral("尚未获取到登录记录，已保留原有备份；请完成扫码后再试。");
        } else {
            const auto digest = QCryptographicHash::hash(QJsonDocument(cookies).toJson(QJsonDocument::Compact), QCryptographicHash::Sha256);
            const bool changed = digest != guard->d->savedDigest || !guard->hasSavedSession();
            if (changed && WecomSessionStore::save(QDir(guard->d->profileDirectory).filePath("session.dat"), cookies, &error))
                guard->d->savedDigest = digest;
            qInfo().noquote() << "[WecomSession] save browser=" << guard->d->channel << "cookieCount=" << cookies.size() << "changed=" << changed;
        }
        finish(error);
    });
}

void WecomBrowser::get(const QUrl &url, Reply reply)
{
    if (d->resetting) {
        reply({}, QStringLiteral("企业微信浏览器正在重新连接，请稍后重试。")); return;
    }
    if (!d->web || !isDocumentOrigin(url) || (url.path() != "/dop-api/opendoc" && url.path() != "/dop-api/get/sheet")) {
        reply({}, QStringLiteral("请先扫码登录企业微信文档。")); return;
    }
    const int id = ++d->nextRequest;
    d->replies.insert(id, reply);
    const QJsonObject options{{"url", url.toString(QUrl::FullyEncoded)}, {"channel", d->channel}, {"id", id}};
    const QString script = QStringLiteral(R"JS((function(o) {
        const send = (ok, body) => window.chrome.webview.postMessage({channel:o.channel,id:o.id,ok:ok,body:body});
        if (location.origin !== 'https://doc.weixin.qq.com') { send(false,null); return; }
        const controller = new AbortController();
        const timer = setTimeout(() => controller.abort(), 30000);
        const token = document.cookie.split(';').map(v=>v.trim()).find(v=>v.startsWith('TOK='));
        if (token) { const url = new URL(o.url); url.searchParams.set('xsrf',token.slice(4)); o.url=url.href; }
        fetch(o.url, {credentials:'same-origin',cache:'no-store',signal:controller.signal})
        .then(async response => {
            if (!response.ok || new URL(response.url).origin !== location.origin) throw new Error('response');
            const reader = response.body.getReader(); const chunks = []; let size = 0;
            while (true) {
                const part = await reader.read(); if (part.done) break;
                size += part.value.length; if (size > 33554432) { controller.abort(); throw new Error('limit'); }
                chunks.push(part.value);
            }
            const data = new Uint8Array(size); let at=0;
            for (const chunk of chunks) {data.set(chunk,at); at+=chunk.length;}
            send(true, JSON.parse(new TextDecoder('utf-8').decode(data)));
        }).catch(() => send(false,null)).finally(() => clearTimeout(timer));
    })(%1);)JS").arg(QString::fromUtf8(QJsonDocument(options).toJson(QJsonDocument::Compact)));
    QPointer<WecomBrowser> guard(this);
    const HRESULT hr = d->web->ExecuteScript(script.toStdWString().c_str(), nullptr);
    if (FAILED(hr)) {
        d->replies.remove(id);
        if (isBrowserUnavailable(hr)) reportBrowserError(QStringLiteral("读取企业微信文档"), hr);
        else reply({}, hrError(QStringLiteral("读取企业微信文档"), hr));
        return;
    }
    QTimer::singleShot(35000, this, [guard, id]() {
        if (!guard) return;
        auto it = guard->d->replies.find(id);
        if (it == guard->d->replies.end()) return;
        auto reply = it.value(); guard->d->replies.erase(it);
        reply({}, QStringLiteral("文档读取超时，请重试。"));
    });
}

WecomBrowser *WecomBrowser::createVerificationBrowser()
{
    auto *peer = new WecomBrowser(this, d->profileDirectory);
    peer->hide();
    peer->d->profileLock = d->profileLock;
    return peer;
}

void WecomBrowser::runDataRequest(const QJsonObject &request, Reply reply)
{
    if (!d->web || d->resetting) { reply({{"code","not_ready"}}, {}); return; }
    QFile scriptFile(":/wecom/data.js");
    if (!scriptFile.open(QIODevice::ReadOnly)) { reply({}, QStringLiteral("缺少企业微信文档适配器。")); return; }
    const QString script = QString::fromUtf8(scriptFile.readAll()) + "("
        + QString::fromUtf8(QJsonDocument(request).toJson(QJsonDocument::Compact)) + ")";
    const QPointer<WecomBrowser> guard(this);
    const auto generation = d->generation;
    const auto navigationId = d->navigationId;
    const auto targetEpoch = d->targetEpoch;
    const HRESULT hr = d->web->ExecuteScript(script.toStdWString().c_str(),
        Callback<ICoreWebView2ExecuteScriptCompletedHandler>([guard, generation, navigationId, targetEpoch, reply](HRESULT result, LPCWSTR json) -> HRESULT {
            const auto data = QJsonDocument::fromJson(QString::fromWCharArray(json ? json : L"").toUtf8()).object();
            if (guard && guard->d->generation == generation && guard->d->navigationId == navigationId
                && guard->d->targetEpoch == targetEpoch
                && guard->d->pendingUrl.isEmpty() && SUCCEEDED(result) && data.value("ok").toBool()
                && guard->d->initialTarget.isEmpty()
                && data.value("documentId").toString() == guard->d->navigatedUrl.path().section('/', -1)
                && !data.value("sheetId").toString().isEmpty() && !data.value("viewId").toString().isEmpty()) {
                guard->d->initialTarget = {{"documentId", data.value("documentId")},
                    {"sheetId", data.value("sheetId")}, {"viewId", data.value("viewId")}};
            }
            reply(data, FAILED(result) || data.isEmpty() ? QStringLiteral("编辑器接口响应异常。") : QString());
            return S_OK;
        }).Get());
    if (FAILED(hr)) reply({}, hrError(QStringLiteral("调用文档数据接口"), hr));
}

void WecomBrowser::downloadAttachment(const QUrl &url, const QString &name, const QString &temporaryPath,
                                      qint64 expected, DownloadReply reply)
{
    downloadAttachmentRange(url,name,temporaryPath,expected,0,0,DiagnosticDownloads::FileTimeoutMs,std::move(reply));
}

void WecomBrowser::downloadAttachmentRange(const QUrl &url, const QString &name, const QString &temporaryPath,
                                            qint64 expected, qint64 first, qint64 end, int timeoutMs, DownloadReply reply)
{
    if (!d->web || d->resetting || !d->sessionReady || (d->attachment && d->attachment->reply)
        || first<0 || end>expected || (end ? first>=end : first!=0) || timeoutMs<=0
        || expected <= 0 || expected > WecomAttachment::MaxBytes || name.isEmpty()
        || !(WecomAttachment::document(url) || WecomAttachment::fileObject(url, name))) {
        reply(WecomAttachment::failure("document","invalid_attachment",QStringLiteral("个人会话或附件地址无效。")));
        return;
    }
    if (!d->attachment) {
        const QPointer<WecomBrowser> guard(this);
        const auto generation = d->generation;
        ComPtr<ICoreWebView2_4> web4;
        EventRegistrationToken token{};
        if (!d->downloadEventsReady || FAILED(d->web.As(&web4)) || FAILED(web4->add_DownloadStarting(
            Callback<ICoreWebView2DownloadStartingEventHandler>(
                [guard, generation](ICoreWebView2 *, ICoreWebView2DownloadStartingEventArgs *args) -> HRESULT {
                    if (guard && guard->d->generation == generation && guard->d->attachment)
                        guard->d->attachment->accept(args);
                    else
                        args->put_Cancel(TRUE);
                    return S_OK;
                }).Get(), &token))) {
            reply(WecomAttachment::failure("document","browser_unavailable",
                QStringLiteral("无法启动企微附件下载，请更新 WebView2 Runtime。")));
            return;
        }
        d->attachment.reset(new AttachmentDownload(this));
    }
    auto &job = *d->attachment;
    job.initial = job.current = url;
    job.name = name;
    job.path = temporaryPath;
    job.expected = expected;
    job.first = first;
    job.end = end;
    job.timeoutMs = timeoutMs;
    ++job.serial;
    job.partial = job.adjusted = false;
    job.validator.clear();
    job.retries = 0;
    job.retryAt = 0;
    job.id = 0;
    job.httpStatus = job.redirects = 0;
    job.gzip = false;
    job.navigationEnded.invalidate();
    job.reply = std::move(reply);
    job.lastReceived = job.lastProgressMs = 0;
    job.elapsed.start();
    job.timer.start(200);
    const auto address = url.toString(QUrl::FullyEncoded).toStdWString();
    if (end) {
        ComPtr<ICoreWebView2_2> web;
        ComPtr<ICoreWebView2Environment> environment;
        ComPtr<ICoreWebView2Environment2> factory;
        ComPtr<ICoreWebView2WebResourceRequest> request;
        const auto headers = QStringLiteral("Range: bytes=%1-%2\r\n").arg(first).arg(end-1).toStdWString();
        if (FAILED(d->web.As(&web)) || FAILED(web->get_Environment(&environment))
            || FAILED(environment.As(&factory))
            || FAILED(factory->CreateWebResourceRequest(address.c_str(),L"GET",nullptr,headers.c_str(),&request))) {
            job.fail("range_unsupported",QStringLiteral("浏览器无法发起分段请求。"));
            return;
        }
        job.startRange(d->web.Get(),[web,request,&job] {
            if (FAILED(web->NavigateWithWebResourceRequest(request.Get())))
                job.fail("range_unsupported",QStringLiteral("浏览器无法发起分段请求。"));
        });
    } else if (FAILED(d->web->Navigate(address.c_str())))
        job.fail("network_error", QStringLiteral("无法发起附件请求。"));
}

void WecomBrowser::cancelRequests()
{
    d->replies.clear();
    if (d->attachment && d->attachment->reply)
        d->attachment->fail("network_error", QStringLiteral("浏览器已停止或断开。"));
}
void WecomBrowser::stop()
{
    cancelRequests();
    d->pendingUrl.clear();
    if (d->web && !d->resetting) d->web->Stop();
}
void WecomBrowser::syncBounds()
{
    if (!d->controller || d->resetting || !d->host || !IsWindow(d->host)) return;
    RECT bounds{}; if (!GetClientRect(d->host, &bounds)) return;
    d->controller->put_Bounds(bounds);
    d->controller->put_IsVisible(isVisible() || d->dataRendering ? TRUE : FALSE);
    d->controller->NotifyParentWindowPositionChanged();
}
void WecomBrowser::setDataRendering(bool enabled)
{
    // The editor initializes its document model on an animation frame, including in a hidden host.
    d->dataRendering = enabled;
    syncBounds();
}
void WecomBrowser::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    // Qt delivers the resize before the child HWND has finished changing size.
    QTimer::singleShot(0, this, [this] { syncBounds(); });
}
void WecomBrowser::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    QTimer::singleShot(0, this, [this] { syncBounds(); });
}
void WecomBrowser::hideEvent(QHideEvent *event) { QWidget::hideEvent(event); syncBounds(); }
