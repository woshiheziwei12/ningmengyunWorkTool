#include "QtWidgetsApplication1.h"
#include "AppVersion.h"
#include "startupwindow.h"
#include "pwdloginwidget.h"
#include "lemoncofighelper.h"
#include "Common/globaldata.h"
#include "Common/logger.h"
#include <QtWidgets/QApplication>
#include <QComboBox>
#include <QEvent>
#include <memory>
#include <functional>

namespace
{
class ComboBoxWheelFilter : public QObject
{
protected:
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (event->type() == QEvent::Wheel && qobject_cast<QComboBox *>(watched)) {
            // Ignore wheel selection even when focused; popup lists keep normal scrolling.
            event->ignore();
            return true;
        }
        return QObject::eventFilter(watched, event);
    }
};
}

int main(int argc, char *argv[])
{
    QCoreApplication::setAttribute(Qt::AA_EnableHighDpiScaling);
    QCoreApplication::setAttribute(Qt::AA_UseHighDpiPixmaps);
    QApplication app(argc, argv);
    app.setApplicationVersion(QStringLiteral(LEMON_VERSION_STRING));
    ComboBoxWheelFilter comboBoxWheelFilter;
    app.installEventFilter(&comboBoxWheelFilter);
    AppLogger::initialize();
    AppLogger::installOperationEventFilter(&app);
    AppLogger::operation(QStringLiteral("程序启动"));

    auto data = std::make_unique<GlobalData>();
    auto login = std::make_unique<StartUpWindow>(data.get());
    login->exec();
    if (!data->m_bLogin) {
        AppLogger::shutdown();
        return 0;
    }

    app.setQuitOnLastWindowClosed(false);
    std::unique_ptr<QtWidgetsApplication1> window;
    std::unique_ptr<GlobalData> nextData;
    std::unique_ptr<StartUpWindow> nextLogin;
    std::function<void(const QByteArray &, bool)> openWorkspace;
    openWorkspace = [&](const QByteArray &geometry, bool visible) {
        window = std::make_unique<QtWidgetsApplication1>(data.get());
        if (!geometry.isEmpty()) window->restoreGeometry(geometry);
        auto *session = login->sessionLogin();
        QObject::connect(session, &PwdLoginWidget::sessionStatusChanged,
            window.get(), &QtWidgetsApplication1::updateSessionStatus);
        QObject::connect(window.get(), &QtWidgetsApplication1::refreshSessionRequested,
            session, &PwdLoginWidget::refreshSession);
        QObject::connect(window.get(), &QtWidgetsApplication1::switchEnvironmentRequested, window.get(), [&]() {
            if (nextLogin || !window->canSwitchEnvironment() || login->sessionLogin()->isBusy()) return;
            const QString previousEnvironment = lemoncofighelper::CurrentHttpEnvironment();
            const QString nextEnvironment = previousEnvironment == "Pro" ? "Dev2" : "Pro";
            login->sessionLogin()->setAutoRefreshEnabled(false);
            window->setEnvironmentSwitching(true);
            lemoncofighelper::SetHttpEnvironment(nextEnvironment);
            nextData = std::make_unique<GlobalData>();
            nextLogin = std::make_unique<StartUpWindow>(nextData.get());
            QObject::connect(window.get(), &QtWidgetsApplication1::cancelEnvironmentSwitch,
                nextLogin.get(), &QDialog::reject);
            // Leave the login callback before releasing either window and its session.
            QObject::connect(nextLogin.get(), &QDialog::finished, &app, [&, previousEnvironment](int result) {
                if (!nextLogin) return;
                if (result != QDialog::Accepted || !nextData->m_bLogin) {
                    nextLogin.reset();
                    nextData.reset();
                    lemoncofighelper::SetHttpEnvironment(previousEnvironment);
                    window->setEnvironmentSwitching(false);
                    login->sessionLogin()->setAutoRefreshEnabled(true);
                    return;
                }
                const auto savedGeometry = window->saveGeometry();
                const bool wasVisible = window->isVisible();
                window.reset();
                login.reset();
                data = std::move(nextData);
                login = std::move(nextLogin);
                openWorkspace(savedGeometry, wasVisible);
            }, Qt::QueuedConnection);
            nextLogin->prepareEnvironmentSwitch();
        }, Qt::QueuedConnection);
        if (visible) window->show();
        window->updateSessionStatus(session->sessionStatusMessage(), !session->nextRefreshAt().isValid());
        session->setAutoRefreshEnabled(true);
    };
    openWorkspace({}, true);
    const int result = app.exec();
    window.reset();
    login.reset();
    AppLogger::operation(QStringLiteral("程序退出，exitCode=%1").arg(result));
    AppLogger::shutdown();
    return result;
}
