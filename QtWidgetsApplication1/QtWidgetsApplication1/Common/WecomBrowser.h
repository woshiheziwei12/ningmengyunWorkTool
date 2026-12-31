#pragma once
#include <QWidget>
#include <QJsonObject>
#include <QUrl>
#include <functional>
#include <memory>

// An isolated official-site browser session, with a current-user encrypted cookie backup.
// This is the transport seam used by the reusable reader; it is not a DOM scraper.
class WecomBrowser : public QWidget
{
    Q_OBJECT
public:
    using Reply = std::function<void(const QJsonObject &, const QString &)>;
    using SessionReply = std::function<void(const QString &error)>;
    explicit WecomBrowser(QWidget *parent = nullptr, const QString &profileDirectory = QString());
    ~WecomBrowser() override;
    // GUI and standalone CLI share the current Windows user's WebView2 profile.
    static QString defaultProfileDirectory();
    QString diagnosticId() const;
    virtual void navigate(const QUrl &url);
    // Returns a target with resolved table/view, or an empty URL when navigation is needed.
    // Every operation must still check the live editor, permissions and collaboration state.
    virtual QUrl reusableDocumentUrl(const QUrl &url) const;
    static QUrl resolveReusableTarget(const QUrl &navigation, const QUrl &requested,
        const QJsonObject &initialTarget);
    // Runs a fixed editor operation against this exact document and requested tab/view.
    virtual void runDataRequest(const QJsonObject &request, Reply reply);
    WecomBrowser *createVerificationBrowser();
    void setDataRendering(bool enabled);
    virtual void get(const QUrl &url, Reply reply);
    // On the dedicated diagnostics peer only. WebView2 owns the redirect and cookie policy.
    using DownloadReply = std::function<void(const QJsonObject &)>;
    virtual void downloadAttachment(const QUrl &url, const QString &name, const QString &temporaryPath,
                                    qint64 expected, DownloadReply reply);
    void downloadAttachmentRange(const QUrl &url, const QString &name, const QString &temporaryPath,
                                 qint64 expected, qint64 first, qint64 end, int timeoutMs, DownloadReply reply);
    virtual void cancelRequests();
    virtual void stop();
    virtual bool hasSavedSession() const;
    virtual void saveSession(SessionReply reply);
signals:
    void attachmentProgress(qint64 received, qint64 total);
    void documentDomLoaded();
    void bootstrapReceived(const QUrl &requestUrl, const QJsonObject &response);
    void browserError(const QString &message);
    void navigationFinished(bool success);
    void sessionStatus(const QString &message);
protected:
    void resizeEvent(QResizeEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
private:
    struct Impl;
    std::unique_ptr<Impl> d;
    void initialize();
    quintptr ensureNativeHost();
    void navigatePending();
    void reportBrowserError(const QString &stage, long result);
    // Releases the failed controller outside the WebView2 event callback.
    void resetFailedBrowser(const QString &message);
    void syncBounds();
    void restoreSession();
};
