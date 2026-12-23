#ifndef PWDLOGINFORM_H
#define PWDLOGINFORM_H

#include <QWidget>
#include <QPointer>
#include <QDateTime>
#include "Common/globaldata.h"

class QNetworkReply;
class QTimer;
class GlobalData;

namespace Ui {
class PwdLoginWidget;
}

class PwdLoginWidget : public QWidget
{
    Q_OBJECT

public:
    explicit PwdLoginWidget(GlobalData *globalData, QWidget *parent = nullptr,
                            const QString &credentialsDirectory = {}, const QString &userCredentialsDirectory = {});
    ~PwdLoginWidget();
    void setEnvironment(const QString &environment);
    void setAutoRefreshEnabled(bool enabled);
    bool isBusy() const { return m_busy; }
    bool hasSavedPassword() const;
    void loginWithSavedPassword();
    QString sessionStatusMessage() const;
    QDateTime nextRefreshAt() const { return m_nextRefreshAt; }
    QDateTime sessionExpiresAt() const { return m_expiresAt; }

public slots:
    void refreshSession();
    void checkSessionExpiry();

private slots:
    void on_btnForgetPwd_clicked();
    void on_btnPwdLogin_clicked();
    void onLoginFinished(QNetworkReply *reply);
    void onJwtFinished(QNetworkReply *reply);
    void onFetchServiceParamsFinished(QNetworkReply *reply);
    void onFetchPlanFinished(QNetworkReply *reply);

signals:
    void login_success();
    void loginFailed();
    void tologin();
    void loginBusyChanged(bool busy);
    void sessionStatusChanged(const QString &message, bool warning);

private:
    void fetchJwtToken();
    void completeLogin();
    void fetchServiceParams();
    void finishServiceLookup();
    void fetchPlanServiceParams();
    QString saveCredentials(bool onlyIfMissing = false);
    void loadCredentials();
    QString credentialsPath(const QString &directory) const;
    QString legacyCredentialsPath() const;
    void showCredentialError(const QString &message);
    void resetSession();
    void setLoginBusy(bool busy);
    void failLogin(const QString &message);
    void abortReplies();
    void watchReply(QNetworkReply *reply, void (PwdLoginWidget::*handler)(QNetworkReply *));

    Ui::PwdLoginWidget *ui;
    GlobalData *m_pGlobalData;
    GlobalData m_pendingSession;
    QTimer *m_refreshTimer = nullptr;
    QDateTime m_attemptStartedAt, m_pendingExpiresAt, m_expiresAt, m_nextRefreshAt;
    bool m_refreshing = false;
    bool m_autoRefreshEnabled = false;
    QString forgetPwdUrl;
    QString m_environment, m_credentialsDirectory;
    QString m_userCredentialsDirectory;
    QList<QPointer<QNetworkReply>> m_replies;
    bool m_usingSavedLogin = false;
    int m_loginSerial = 0;
    bool m_busy = false;
    QString m_credentialSaveWarning;
};

#endif // PWDLOGINFORM_H
