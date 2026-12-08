#include "WecomBrowser.h"
#include "WecomDocumentData.h"
#include "LemonWorkToolPaths.h"
#include "WecomSessionStore.h"
#include "../ThirdParty/WebView2/include/WebView2.h"
#include <wrl.h>
#include <QDir>
#include <QFileInfo>
#include <QFile>
#include <QDateTime>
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
}

struct WecomBrowser::Impl {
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
    d->replies.clear();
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
    if (!d->profileLock) {
        auto lock = std::make_shared<QLockFile>(QDir(profile).filePath("reader.lock"));
        lock->setStaleLockTime(0);
        if (!lock->tryLock()) {
            emit browserError(QStringLiteral("企业微信浏览器配置正在使用或无法锁定，请等待其他读取任务退出后再试。"));
            return;
        }
        d->profileLock = std::move(lock);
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
                    state.web->add_NavigationStarting(Callback<ICoreWebView2NavigationStartingEventHandler>(
                        [guard, generation](ICoreWebView2 *, ICoreWebView2NavigationStartingEventArgs *args) -> HRESULT {
                            if (!guard || guard->d->generation != generation) return S_OK;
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
                    state.web->add_NavigationCompleted(Callback<ICoreWebView2NavigationCompletedEventHandler>(
                        [guard, generation](ICoreWebView2 *, ICoreWebView2NavigationCompletedEventArgs *args) -> HRESULT {
                            if (!guard || guard->d->generation != generation) return S_OK;
                            UINT64 navigationId = 0; args->get_NavigationId(&navigationId);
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
                    web2->add_WebResourceResponseReceived(Callback<ICoreWebView2WebResourceResponseReceivedEventHandler>(
                        [guard, generation](ICoreWebView2 *, ICoreWebView2WebResourceResponseReceivedEventArgs *args) -> HRESULT {
                            if (!guard || guard->d->generation != generation) return S_OK;
                            ComPtr<ICoreWebView2WebResourceRequest> request; args->get_Request(&request);
                            LPWSTR uri = nullptr; request->get_Uri(&uri);
                            QUrl url(QString::fromWCharArray(uri ? uri : L"")); CoTaskMemFree(uri);
                            if (!isDocumentOrigin(url)) return S_OK;
                            ComPtr<ICoreWebView2WebResourceResponseView> response; args->get_Response(&response);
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

void WecomBrowser::cancelRequests() { d->replies.clear(); }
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
void WecomBrowser::resizeEvent(QResizeEvent *event) { QWidget::resizeEvent(event); syncBounds(); }
void WecomBrowser::showEvent(QShowEvent *event) { QWidget::showEvent(event); syncBounds(); }
void WecomBrowser::hideEvent(QHideEvent *event) { QWidget::hideEvent(event); syncBounds(); }
