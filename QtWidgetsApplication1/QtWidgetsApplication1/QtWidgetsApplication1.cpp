#include "BackupRestoreWidget.h"
#include "vouchergroupnumwidget.h"
#include "QtWidgetsApplication1.h"
#include "counterpartyconversionwidget.h"
#include "functionselectwidget.h"
#include "WorkspaceArt.h"
#include "deleteaccountsetwidget.h"
#include "backupaccountsetwidget.h"
#include "repairaccountsetwidget.h"
#include "jsonquerywidget.h"
#include "wecomdocumentwidget.h"
#include "DiagnosticDownloadWidget.h"
#include "Common/DiagnosticDownloads.h"
#include "subjectcodeconflictwidget.h"
#include "subjectcodeseparatorwidget.h"
#include "importpackageuploadwidget.h"
#include "attachmentretrypage.h"
#include "subjectbalanceimportwidget.h"
#include "allownullaatypewidget.h"
#include "emptysubjectnamewidget.h"
#include "referenceaccountcoderepairwidget.h"
#include "nonleafvoucherrepairwidget.h"
#include "subjectmergewidget.h"
#include "access2003converterwidget.h"
#include "DatabaseCleanupWidget.h"
#include "lemoncofighelper.h"
#include "Common/globaldata.h"
#include "Common/logger.h"
#include "Common/BrowserLoginBridge.h"
#include "Common/LemonWorkToolPaths.h"
#include "Common/LocalToolEndpoint.h"
#include "Common/LocalToolServer.h"
#include "Common/CloudCommands.h"
#include "Common/CaptureBridge.h"
#include "Common/BakLocalCommands.h"
#include <QFile>
#include <QStackedWidget>
#include <QMessageBox>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QPushButton>
#include <QLabel>
#include <QFrame>
#include <QPixmap>
#include <QUrl>
#include <QDesktopServices>
#include <QClipboard>
#include <QApplication>
#include <QGuiApplication>
#include <QScreen>
#include <QResizeEvent>
#include <QShowEvent>
#include <QStyle>
#include <QStandardPaths>
#include <QWindow>
#include <QAbstractItemView>
#include <QHeaderView>
#include <QTableView>
#include <QScrollArea>
#include <QTimer>
#include <QSystemTrayIcon>
#include <QCloseEvent>
#include <QMenu>
#include <QPainter>
#include <cstdlib>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif
#include "httprequesthelper.h"

QtWidgetsApplication1::QtWidgetsApplication1(GlobalData *globalData, QWidget *parent)
    : QMainWindow(parent),
      m_pGlobalData(globalData),
      m_pFunctionSelectWidget(nullptr),
      m_pDeleteAccountSetWidget(nullptr),
      m_pBackupAccountSetWidget(nullptr),
      m_pRepairAccountSetWidget(nullptr),
      m_pJsonQueryWidget(nullptr),
      m_pSubjectCodeConflictWidget(nullptr),
      m_pSubjectCodeSeparatorWidget(nullptr),
      m_pImportPackageUploadWidget(nullptr),
      m_pAllowNullAaTypeWidget(nullptr),
      m_pEmptySubjectNameWidget(nullptr),
      m_pTrimSubjectNameWidget(nullptr),
      m_pReferenceAccountCodeRepairWidget(nullptr),
      m_pNonLeafVoucherRepairWidget(nullptr),
      m_pSubjectMergeWidget(nullptr),
      m_pAccess2003ConverterWidget(nullptr),
      m_pBtnOpenWebsite(nullptr),
      m_pBtnHome(nullptr),
      m_pHeaderTitle(nullptr),
      m_pHeaderSubtitle(nullptr),
      m_pSideBarWidget(nullptr),
      m_pBrandWidget(nullptr),
      m_pBrandTitle(nullptr),
      m_pBrandSubtitle(nullptr),
      m_pNavCaption(nullptr),
      m_pSessionCard(nullptr),
      m_pSideVersion(nullptr),
      m_pSideBarLayout(nullptr),
      m_pBrandLayout(nullptr),
      m_pTrackedScreen(nullptr)
{
    ui.setupUi(this);
    ui.menuBar->hide();
    ui.mainToolBar->hide();
    ui.statusBar->hide();
    m_cancelSwitch = new QPushButton(QStringLiteral("取消切换"), ui.statusBar);
    m_cancelSwitch->setObjectName("cancelEnvironmentSwitch");
    ui.statusBar->addPermanentWidget(m_cancelSwitch);
    m_cancelSwitch->hide();
    connect(m_cancelSwitch, &QPushButton::clicked, this, &QtWidgetsApplication1::cancelEnvironmentSwitch);
    connect(ui.statusBar, &QStatusBar::messageChanged, this, [this](const QString &message) {
        ui.statusBar->setVisible(!message.isEmpty());
    });

    const bool production = lemoncofighelper::CurrentHttpEnvironment() == "Pro";
    m_environmentName = production ? QStringLiteral("正式环境") : QStringLiteral("测试环境");
    const QString versionText = QStringLiteral("v%1").arg(QCoreApplication::applicationVersion());
    setWindowTitle(QStringLiteral("柠檬云工作助手 %1 · %2").arg(versionText, m_environmentName));
    setProperty("environment", production ? "pro" : "test");
    setupTray();

    QSize minimumWindowSize(800, 480);
    QSize preferredWindowSize(1240, 780);
    if (QScreen *screen = QGuiApplication::primaryScreen())
    {
        const QRect available = screen->availableGeometry();
        const int safeWidth = qMax(1, available.width() - 24);
        const int safeHeight = qMax(1, available.height() - 24);
        minimumWindowSize.setWidth(qMin(minimumWindowSize.width(), safeWidth));
        minimumWindowSize.setHeight(qMin(minimumWindowSize.height(), safeHeight));
        preferredWindowSize.setWidth(qMin(preferredWindowSize.width(),
                                          qMax(minimumWindowSize.width(), available.width() - 64)));
        preferredWindowSize.setHeight(qMin(preferredWindowSize.height(),
                                           qMax(minimumWindowSize.height(), available.height() - 64)));
    }
    setMinimumSize(minimumWindowSize);
    resize(preferredWindowSize);

    // 主框架：固定导航侧栏 + 页面内容区。
    QWidget *shell = new QWidget(this);
    shell->setObjectName("mainShell");
    QHBoxLayout *mainLayout = new QHBoxLayout(shell);
    mainLayout->setContentsMargins(0, 0, 0, 0);
    mainLayout->setSpacing(0);

    m_pSideBarWidget = new QWidget(shell);
    QWidget *sideBarWidget = m_pSideBarWidget;
    sideBarWidget->setObjectName("sideBar");
    sideBarWidget->setFixedWidth(212);
    m_pSideBarLayout = new QVBoxLayout(sideBarWidget);
    QVBoxLayout *sideBarLayout = m_pSideBarLayout;
    sideBarLayout->setContentsMargins(20, 24, 20, 20);
    sideBarLayout->setSpacing(6);

    m_pBrandWidget = new QWidget(sideBarWidget);
    QWidget *brandWidget = m_pBrandWidget;
    brandWidget->setObjectName("brandBlock");
    m_pBrandLayout = new QHBoxLayout(brandWidget);
    QHBoxLayout *brandLayout = m_pBrandLayout;
    brandLayout->setContentsMargins(0, 0, 0, 0);
    brandLayout->setSpacing(11);

    QLabel *brandIcon = new QLabel(brandWidget);
    brandIcon->setObjectName("brandIcon");
    brandIcon->setFixedSize(42, 42);
    brandIcon->setPixmap(QPixmap(":/Resource/Images/logo-reverse.png")
                             .scaled(42, 42, Qt::KeepAspectRatio, Qt::SmoothTransformation));
    brandIcon->setAlignment(Qt::AlignCenter);
    brandLayout->addWidget(brandIcon);

    QVBoxLayout *brandTextLayout = new QVBoxLayout();
    brandTextLayout->setContentsMargins(0, 1, 0, 0);
    brandTextLayout->setSpacing(1);
    m_pBrandTitle = new QLabel(QStringLiteral("\u67e0\u6aac\u4e91\u52a9\u624b"), brandWidget);
    QLabel *brandTitle = m_pBrandTitle;
    brandTitle->setObjectName("brandTitle");
    m_pBrandSubtitle = new QLabel(QStringLiteral("LEMON WORKSPACE"), brandWidget);
    QLabel *brandSubtitle = m_pBrandSubtitle;
    brandSubtitle->setObjectName("brandSubtitle");
    brandTextLayout->addWidget(brandTitle);
    brandTextLayout->addWidget(brandSubtitle);
    brandLayout->addLayout(brandTextLayout, 1);
    sideBarLayout->addWidget(brandWidget);
    sideBarLayout->addSpacing(22);

    m_pNavCaption = new QLabel(QStringLiteral("\u5bfc\u822a"), sideBarWidget);
    QLabel *navCaption = m_pNavCaption;
    navCaption->setObjectName("sideSectionCaption");
    sideBarLayout->addWidget(navCaption);

    m_pBtnHome = new QPushButton(QStringLiteral("\u5de5\u4f5c\u53f0"), sideBarWidget);
    m_pBtnHome->setObjectName("btnSidebarHome");
    m_pBtnHome->setCheckable(true);
    m_pBtnHome->setChecked(true);
    m_pBtnHome->setCursor(Qt::PointingHandCursor);
    sideBarLayout->addWidget(m_pBtnHome);
    m_pBtnHome->setIconSize(QSize(20, 20));
    for (int category = 1; category <= 5; ++category) {
        auto *button = new QPushButton(sideBarWidget);
        button->setObjectName(QString("navCategory%1").arg(category));
        button->setProperty("sideNav", true);
        button->setIconSize(QSize(20, 20));
        button->setCheckable(true);
        button->setCursor(Qt::PointingHandCursor);
        button->setToolTip(FunctionSelectWidget::categoryTitle(category));
        button->setAccessibleName(button->toolTip());
        m_categoryButtons.append(button);
        sideBarLayout->addWidget(button);
        connect(button, &QPushButton::clicked, this, [this, category]() { showCategory(category); });
    }
    sideBarLayout->addStretch();

    m_pSessionCard = new QFrame(sideBarWidget);
    QFrame *sessionCard = m_pSessionCard;
    sessionCard->setObjectName("sideSessionCard");
    QVBoxLayout *sessionLayout = new QVBoxLayout(sessionCard);
    sessionLayout->setContentsMargins(14, 13, 14, 13);
    sessionLayout->setSpacing(6);
    QLabel *sessionCaption = new QLabel(QStringLiteral("\u5f53\u524d\u4f1a\u8bdd"), sessionCard);
    sessionCaption->setObjectName("sessionCaption");
    sessionLayout->addWidget(sessionCaption);

    QWidget *sessionState = new QWidget(sessionCard);
    QHBoxLayout *sessionStateLayout = new QHBoxLayout(sessionState);
    sessionStateLayout->setContentsMargins(0, 0, 0, 0);
    sessionStateLayout->setSpacing(7);
    QLabel *statusDot = new QLabel(sessionState);
    statusDot->setObjectName("sessionStatusDot");
    statusDot->setFixedSize(8, 8);
    QLabel *statusText = new QLabel(QStringLiteral("\u5df2\u5b89\u5168\u8fde\u63a5"), sessionState);
    statusText->setObjectName("sessionStatusText");
    sessionStateLayout->addWidget(statusDot);
    sessionStateLayout->addWidget(statusText);
    sessionStateLayout->addStretch();
    sessionLayout->addWidget(sessionState);

    QString displayName = m_pGlobalData->m_strUserName.trimmed();
    if (displayName.isEmpty())
        displayName = m_pGlobalData->m_strAuthName.trimmed();
    if (displayName.isEmpty())
        displayName = QStringLiteral("\u67e0\u6aac\u4e91\u8d26\u53f7");
    QLabel *accountLabel = new QLabel(displayName, sessionCard);
    accountLabel->setObjectName("sessionAccount");
    accountLabel->setToolTip(displayName);
    accountLabel->setTextFormat(Qt::PlainText);
    accountLabel->setText(accountLabel->fontMetrics().elidedText(displayName, Qt::ElideMiddle, 132));
    sessionLayout->addWidget(accountLabel);
    auto *refreshButton = new QPushButton(QStringLiteral("立即刷新授权"), sessionCard);
    refreshButton->setCursor(Qt::PointingHandCursor);
    refreshButton->setObjectName("btnRefreshSession");
    connect(refreshButton, &QPushButton::clicked, this, &QtWidgetsApplication1::refreshSessionRequested);
    sessionLayout->addWidget(refreshButton);
    sideBarLayout->addWidget(sessionCard);

    m_pSideVersion = new QLabel(QStringLiteral("桌面工具  ·  %1").arg(versionText), sideBarWidget);
    QLabel *versionLabel = m_pSideVersion;
    versionLabel->setObjectName("sideVersion");
    sideBarLayout->addWidget(versionLabel);

    mainLayout->addWidget(sideBarWidget);

    QWidget *contentWidget = new QWidget(shell);
    contentWidget->setObjectName("contentShell");
    QVBoxLayout *contentLayout = new QVBoxLayout(contentWidget);
    contentLayout->setContentsMargins(0, 0, 0, 0);
    contentLayout->setSpacing(0);

    QWidget *topBarWidget = new QWidget(contentWidget);
    topBarWidget->setObjectName("topBar");
    QHBoxLayout *topBar = new QHBoxLayout(topBarWidget);
    topBar->setContentsMargins(26, 12, 26, 12);
    topBarWidget->setMinimumHeight(66);
    topBar->setSpacing(10);

    m_headerBack = new QPushButton(topBarWidget);
    m_headerBack->setObjectName("btnHeaderBack");
    m_headerBack->setIconSize(QSize(18, 18));
    m_headerBack->setCursor(Qt::PointingHandCursor);
    topBar->addWidget(m_headerBack);
    connect(m_headerBack, &QPushButton::clicked, this, [this]() {
        if (m_pStackedWidget->currentWidget() == m_pFunctionSelectWidget)
            showFunctionSelect();
        else
            onBackToMain();
    });
    QVBoxLayout *pageHeaderLayout = new QVBoxLayout();
    pageHeaderLayout->setContentsMargins(0, 0, 0, 0);
    pageHeaderLayout->setSpacing(2);
    m_pHeaderTitle = new QLabel(topBarWidget);
    m_pHeaderTitle->setObjectName("headerTitle");
    m_pHeaderTitle->setWordWrap(true);
    m_pHeaderSubtitle = new QLabel(topBarWidget);
    m_pHeaderSubtitle->setObjectName("headerSubtitle");
    m_pHeaderSubtitle->setWordWrap(true);
    pageHeaderLayout->addWidget(m_pHeaderTitle);
    pageHeaderLayout->addWidget(m_pHeaderSubtitle);
    topBar->addLayout(pageHeaderLayout, 1);

    m_pBtnOpenWebsite = new QPushButton(topBarWidget);
    m_pBtnOpenWebsite->setObjectName("btnOpenWebsite");
    m_pBtnOpenWebsite->setCursor(Qt::PointingHandCursor);
    m_pBtnOpenWebsite->setToolTip(QStringLiteral("打开柠檬云官网"));
    auto *themeButton = new QPushButton(topBarWidget);
    themeButton->setObjectName("btnTheme");
    themeButton->setCursor(Qt::PointingHandCursor);
    themeButton->setIconSize(QSize(18, 18));
    auto *environmentButton = new QPushButton(m_environmentName, topBarWidget);
    environmentButton->setIcon(windowIcon());
    environmentButton->setIconSize(QSize(19, 19));
    environmentButton->setCursor(Qt::PointingHandCursor);
    environmentButton->setObjectName("btnSwitchEnvironment");
    environmentButton->setProperty("environment", production ? "pro" : "test");
    environmentButton->setToolTip(QStringLiteral("使用已保存的账号密码切换环境"));
    auto *environmentMenu = new QMenu(environmentButton);
    auto *switchAction = environmentMenu->addAction(production ? QStringLiteral("切换到测试环境") : QStringLiteral("切换到正式环境"),
        this, &QtWidgetsApplication1::requestEnvironmentSwitch);
    switchAction->setObjectName("actionSwitchEnvironment");
    environmentMenu->addAction(QStringLiteral("退出工具"), this, &QtWidgetsApplication1::requestExit);
    environmentButton->setMenu(environmentMenu);
    topBar->addWidget(themeButton);
    topBar->addWidget(environmentButton);
    topBar->addWidget(m_pBtnOpenWebsite);

    contentLayout->addWidget(topBarWidget);

    connect(m_pBtnOpenWebsite, &QPushButton::clicked, this, &QtWidgetsApplication1::onOpenWebsite);
    connect(m_pBtnHome, &QPushButton::clicked, this, &QtWidgetsApplication1::showFunctionSelect);

    // 使用 QStackedWidget 管理页面导航
    m_pStackedWidget = new QStackedWidget(contentWidget);
    m_pStackedWidget->setObjectName("mainStack");
    contentLayout->addWidget(m_pStackedWidget, 1);

    mainLayout->addWidget(contentWidget, 1);

    setCentralWidget(shell);
    WorkspaceArt::installThemeMenu(this, themeButton, production);

    // 功能选择页 (index 0)
    m_pFunctionSelectWidget = new FunctionSelectWidget(m_pGlobalData, this);
    m_pStackedWidget->addWidget(m_pFunctionSelectWidget);
    connect(m_pFunctionSelectWidget, &FunctionSelectWidget::functionSelected,
            this, &QtWidgetsApplication1::onFunctionSelected);

    connect(m_pFunctionSelectWidget, &FunctionSelectWidget::categoryChanged, this, [this](int category) {
        m_returnCategory = category;
        updatePageHeader(FunctionSelectWidget::categoryTitle(category),
            QString(), category == 0);
        updateNavigation(category);
    });
    connect(m_pStackedWidget, &QStackedWidget::currentChanged, this, [this](int) {
        prepareToolPage(m_pStackedWidget->currentWidget());
    });
    updateResponsiveChrome();
    showFunctionSelect();
    m_wecomLocalServer = new WecomLocalServer([this](const QDate &date, const QString &documentId, const QUrl &url,
                                                  WecomLocalServer::Reply reply) {
        if (!centralWidget()->isEnabled() || QApplication::activeModalWidget()) {
            reply(WecomLocalServer::error("busy", QStringLiteral("工具正在切换环境或等待对话框操作，请稍后重试。"))); return;
        }
        ensureWecomDocument();
        m_pWecomDocumentWidget->readForAssistant(date, documentId, url, std::move(reply));
    }, [this]() {
        if (!centralWidget()->isEnabled() || QApplication::activeModalWidget())
            return WecomLocalServer::error("busy", QStringLiteral("工具正在切换环境或等待对话框操作，请稍后重试。"));
        ensureWecomDocument();
        return m_pWecomDocumentWidget->assistantDocuments();
    }, this);
    m_wecomLocalServer->start();
    m_packageLocalServer = new LocalToolServer([this](const QJsonObject &request, LocalToolServer::Reply reply) {
        if (!centralWidget()->isEnabled() || QApplication::activeModalWidget()) {
            reply(LocalToolServer::error("busy", QStringLiteral("工作助手正在切换环境或等待对话框操作。")));
            return;
        }
        ensureImportPackageUpload();
        m_pImportPackageUploadWidget->handleLocalRequest(request, std::move(reply));
    }, 600000, LocalToolServer::error("read_timeout",
        QStringLiteral("等待工作助手响应超时，请先查看导入任务记录。")), this);
    QString packageEndpoint = LocalToolEndpoint::name("Packages");
    if (!packageEndpoint.isEmpty() && QStandardPaths::isTestModeEnabled())
        packageEndpoint += ".test." + QString::number(QCoreApplication::applicationPid());
    const QString dataDirectory = LemonWorkToolPaths::userDataDirectory();
    m_retry = new AttachmentRetryPage(m_pGlobalData, this);
    addToolPage(m_retry);
    auto *retryServer = new LocalToolServer([this](const QJsonObject &req, LocalToolServer::Reply reply) {
        if (!centralWidget()->isEnabled() || QApplication::activeModalWidget())
            return reply(LocalToolServer::error("busy", QStringLiteral("工作台暂时不可用。")));
        m_retry->handle(req, std::move(reply));
    }, 600000, LocalToolServer::error("read_timeout", QStringLiteral("请求超时，请先查补传记录。")), this);
    QString retryEndpoint = LocalToolEndpoint::name("Attachments");
    if (!retryEndpoint.isEmpty() && QStandardPaths::isTestModeEnabled())
        retryEndpoint += ".test." + QString::number(QCoreApplication::applicationPid());
    if (!dataDirectory.isEmpty() && !retryServer->start(retryEndpoint, QDir(dataDirectory).filePath("DesktopBridge")))
        AppLogger::warning(retryServer->errorText());
    auto *cloud = new CloudCommands(m_pGlobalData, [this](const QJsonObject &request, LocalToolServer::Reply reply) {
        ensureImportPackageUpload();
        m_pImportPackageUploadWidget->handleLocalRequest(request, std::move(reply));
    }, this);
    auto *cloudServer = new LocalToolServer([this, cloud](const QJsonObject &request, LocalToolServer::Reply reply) {
        if (!centralWidget()->isEnabled() || QApplication::activeModalWidget())
            return reply(LocalToolServer::error("busy", QStringLiteral("工作台暂时不可用。")));
        cloud->handle(request, std::move(reply));
    }, 1800000, LocalToolServer::error("read_timeout", QStringLiteral("云端操作超时，请先核对执行结果。")), this);
    QString cloudEndpoint = LocalToolEndpoint::name("Cloud");
    if (!cloudEndpoint.isEmpty() && QStandardPaths::isTestModeEnabled())
        cloudEndpoint += ".test." + QString::number(QCoreApplication::applicationPid());
    if (!dataDirectory.isEmpty() && !cloudServer->start(cloudEndpoint, QDir(dataDirectory).filePath("DesktopBridge")))
        AppLogger::warning(cloudServer->errorText());
    m_captureBridge = new CaptureBridge(this);
    auto *captureServer = new LocalToolServer([this](const QJsonObject &req, LocalToolServer::Reply reply, quint32 peerPid) {
        m_captureBridge->handle(req, reply, peerPid);
    }, 65000, LocalToolServer::error("timeout", QStringLiteral("抓包工作台响应超时。")), this);
    QString captureEndpoint = LocalToolEndpoint::name("Capture");
    if (!captureEndpoint.isEmpty() && QStandardPaths::isTestModeEnabled())
        captureEndpoint += ".test." + QString::number(QCoreApplication::applicationPid());
    if (!dataDirectory.isEmpty() && !captureServer->start(captureEndpoint, QDir(dataDirectory).filePath("DesktopBridge")))
        AppLogger::warning(captureServer->errorText());
    m_diagnostics = new DiagnosticDownloadWidget(this);
    m_diagnostics->createDocumentPeer = [this] {
        ensureWecomDocument();
        return m_pWecomDocumentWidget->createDocumentPeer();
    };
    addToolPage(m_diagnostics);
    auto *diagnosticServer = new LocalToolServer([this](const QJsonObject &request, LocalToolServer::Reply reply) {
        if (!centralWidget()->isEnabled() || QApplication::activeModalWidget()) {
            reply(LocalToolServer::error("busy", QStringLiteral("工作台暂时不可用。")));
            return;
        }
        m_diagnostics->dispatch(request, std::move(reply));
    }, DiagnosticDownloads::RequestTimeoutMs, LocalToolServer::error("read_timeout", QStringLiteral("下载超时，请在工作台核对进度。")), this);
    QString diagnosticEndpoint = LocalToolEndpoint::name("Diagnostics");
    if (!diagnosticEndpoint.isEmpty() && QStandardPaths::isTestModeEnabled())
        diagnosticEndpoint += ".test." + QString::number(QCoreApplication::applicationPid());
    if (!dataDirectory.isEmpty() && !diagnosticServer->start(diagnosticEndpoint, QDir(dataDirectory).filePath("DesktopBridge")))
        AppLogger::warning(diagnosticServer->errorText());
    auto *editorServer = new LocalToolServer([this](const QJsonObject &request, LocalToolServer::Reply reply) {
        if (!centralWidget()->isEnabled() || QApplication::activeModalWidget()) {
            reply(LocalToolServer::error("busy", QStringLiteral("工作台暂时不可用。"))); return;
        }
        ensureWecomDocument();
        m_pWecomDocumentWidget->handleEditorRequest(request, std::move(reply));
    }, 75000, LocalToolServer::error("editor_timeout", QStringLiteral("编辑器响应超时，请核对文档后再操作。")),
        this, LocalToolEndpoint::MaxEditorRequestBytes);
    QString editorEndpoint = LocalToolEndpoint::name("WecomEditor");
    if (!editorEndpoint.isEmpty() && QStandardPaths::isTestModeEnabled())
        editorEndpoint += ".test." + QString::number(QCoreApplication::applicationPid());
    if (!dataDirectory.isEmpty() && !editorServer->start(editorEndpoint, QDir(dataDirectory).filePath("DesktopBridge")))
        AppLogger::warning(editorServer->errorText());
    if (!dataDirectory.isEmpty() && !m_packageLocalServer->start(packageEndpoint, QDir(dataDirectory).filePath("DesktopBridge"))) {
        AppLogger::warning(m_packageLocalServer->errorText());
    }
    auto *bakCommands = new BakLocalCommands(this);
    bakCommands->busyChanged = [this](bool busy) {
        setProperty("localDatabaseCommandBusy", busy);
        if (m_pDatabaseCleanupWidget) m_pDatabaseCleanupWidget->setEnabled(!busy);
        if (m_pBackupRestoreWidget) m_pBackupRestoreWidget->setEnabled(!busy);
    };
    m_bakLocalServer = new LocalToolServer([this, bakCommands](const QJsonObject &request, LocalToolServer::Reply reply) {
        if (request.value("action") != QJsonValue("status") && request.value("action") != QJsonValue("cleanup_status")
            && (!centralWidget()->isEnabled() || QApplication::activeModalWidget()
                || (m_pBackupRestoreWidget && m_pBackupRestoreWidget->isBusy())
                || (m_pDatabaseCleanupWidget && m_pDatabaseCleanupWidget->property("sessionBusysetBusy").toBool()))) {
            reply(LocalToolServer::error("busy", QStringLiteral("工作台正忙或已有数据库操作正在进行。")));
            return;
        }
        bakCommands->dispatch(request, std::move(reply));
    }, 600000, LocalToolServer::error("read_timeout", QStringLiteral("等待工作助手读取备份超时。")), this);
    QString bakEndpoint = LocalToolEndpoint::name("Bak");
    if (!bakEndpoint.isEmpty() && QStandardPaths::isTestModeEnabled())
        bakEndpoint += ".test." + QString::number(QCoreApplication::applicationPid());
    if (!dataDirectory.isEmpty() && !m_bakLocalServer->start(bakEndpoint, QDir(dataDirectory).filePath("DesktopBridge"))) {
        AppLogger::warning(m_bakLocalServer->errorText());
    }
    m_authLocalServer = new LocalToolServer([this](const QJsonObject &request, LocalToolServer::Reply reply) {
        reply(readLocalAuthCookie(request));
    }, 5000, LocalToolServer::error("read_timeout", QStringLiteral("读取工作台登录会话超时。")), this);
    QString authEndpoint = LocalToolEndpoint::name("Auth");
    if (!authEndpoint.isEmpty() && QStandardPaths::isTestModeEnabled())
        authEndpoint += ".test." + QString::number(QCoreApplication::applicationPid());
    if (!dataDirectory.isEmpty() && !m_authLocalServer->start(authEndpoint, QDir(dataDirectory).filePath("DesktopBridge"))) {
        AppLogger::warning(m_authLocalServer->errorText());
    }
}

QtWidgetsApplication1::~QtWidgetsApplication1()
{
    delete m_wecomLocalServer;
    delete m_packageLocalServer;
    delete m_bakLocalServer;
    delete m_authLocalServer;
}

void QtWidgetsApplication1::resizeEvent(QResizeEvent *event)
{
    QMainWindow::resizeEvent(event);
    updateResponsiveChrome();
}

void QtWidgetsApplication1::showEvent(QShowEvent *event)
{
    QMainWindow::showEvent(event);
    if (QWindow *handle = windowHandle())
    {
        connect(handle, &QWindow::screenChanged,
                this, &QtWidgetsApplication1::onScreenChanged,
                Qt::UniqueConnection);
        trackScreen(handle->screen());
    }
}

void QtWidgetsApplication1::trackScreen(QScreen *screen)
{
    if (!screen)
        return;

    if (m_pTrackedScreen != screen)
    {
        if (m_pTrackedScreen)
        {
            disconnect(m_pTrackedScreen.data(), &QScreen::availableGeometryChanged,
                       this, &QtWidgetsApplication1::onAvailableGeometryChanged);
        }
        m_pTrackedScreen = screen;
        connect(screen, &QScreen::availableGeometryChanged,
                this, &QtWidgetsApplication1::onAvailableGeometryChanged,
                Qt::UniqueConnection);
    }
    applyScreenConstraints(screen);
}

void QtWidgetsApplication1::applyScreenConstraints(QScreen *screen)
{
    if (!screen)
        return;

    const QRect available = screen->availableGeometry();
    const int frameWidth = isVisible()
        ? qMax(0, frameGeometry().width() - geometry().width()) : 0;
    const int frameHeight = isVisible()
        ? qMax(0, frameGeometry().height() - geometry().height()) : 0;
    const int safeWidth = qMax(1, available.width() - 24 - frameWidth);
    const int safeHeight = qMax(1, available.height() - 24 - frameHeight);
    const QSize minimumWindowSize(qMin(800, safeWidth), qMin(480, safeHeight));
    setMinimumSize(minimumWindowSize);

    if (!isMaximized() && !isFullScreen())
    {
        const QSize fittedSize(qMin(width(), safeWidth), qMin(height(), safeHeight));
        if (fittedSize != size())
            resize(fittedSize);
    }
}

void QtWidgetsApplication1::onAvailableGeometryChanged(const QRect &geometry)
{
    Q_UNUSED(geometry);
    applyScreenConstraints(m_pTrackedScreen.data());
}

void QtWidgetsApplication1::onScreenChanged(QScreen *screen)
{
    trackScreen(screen);
}

void QtWidgetsApplication1::updateResponsiveChrome()
{
    if (!m_pSideBarWidget || !m_pSideBarLayout || !m_pBrandLayout || !m_pBtnHome)
        return;

    const bool compactSidebar = width() < 1040;
    const bool shortWindow = height() < 680;
    const int sideBarWidth = compactSidebar ? 74 : 212;
    const int contentWidth = qMax(0, width() - sideBarWidth);
    for (int index = 0; index < m_categoryButtons.size(); ++index) {
        auto *button = m_categoryButtons.at(index);
        button->setText(compactSidebar ? QString() : "  " + FunctionSelectWidget::categoryTitle(index + 1));
        if (!button->property("compact").isValid() || button->property("compact").toBool() != compactSidebar) {
            button->setProperty("compact", compactSidebar);
            button->style()->unpolish(button);
            button->style()->polish(button);
        }
    }
    const bool styleChanged = m_pBtnHome->property("compact").toBool() != compactSidebar;

    if (m_pSideBarWidget->width() != sideBarWidth)
        m_pSideBarWidget->setFixedWidth(sideBarWidth);
    m_pSideBarLayout->setContentsMargins(compactSidebar ? 10 : 16, 18, compactSidebar ? 10 : 16, 16);
    m_pBrandLayout->setContentsMargins(compactSidebar ? 6 : 4, 0, compactSidebar ? 6 : 0, 0);
    m_pBrandLayout->setSpacing(compactSidebar ? 0 : 11);

    if (m_pBrandTitle)
        m_pBrandTitle->setVisible(!compactSidebar);
    if (m_pBrandSubtitle)
        m_pBrandSubtitle->setVisible(!compactSidebar);
    if (m_pNavCaption)
        m_pNavCaption->setVisible(!compactSidebar);
    if (m_pSessionCard)
        m_pSessionCard->setVisible(!compactSidebar && !shortWindow);
    if (m_pSideVersion)
        m_pSideVersion->setVisible(!compactSidebar && !shortWindow);

    m_pBtnHome->setText(compactSidebar ? QString() : QStringLiteral("  工作台"));
    m_pBtnHome->setToolTip(QStringLiteral("\u8fd4\u56de\u5de5\u4f5c\u53f0"));
    m_pBtnHome->setAccessibleName(QStringLiteral("\u5de5\u4f5c\u53f0"));
    m_pBtnHome->setProperty("compact", compactSidebar);
    m_pSideBarWidget->setProperty("compact", compactSidebar);

    if (m_pHeaderSubtitle)
        m_pHeaderSubtitle->setVisible(!m_pHeaderSubtitle->text().isEmpty() && contentWidth >= 640 && !shortWindow);
    if (m_pBtnOpenWebsite)
        m_pBtnOpenWebsite->setText(contentWidth < 860 ? QStringLiteral("官网") : QStringLiteral("柠檬云官网"));

    if (styleChanged)
    {
        m_pBtnHome->style()->unpolish(m_pBtnHome);
        m_pBtnHome->style()->polish(m_pBtnHome);
        m_pBtnHome->update();
    }
}

void QtWidgetsApplication1::showFunctionSelect()
{
    showCategory(0);
}

void QtWidgetsApplication1::showCategory(int category)
{
    m_pFunctionSelectWidget->showCategory(category);
    m_pStackedWidget->setCurrentWidget(m_pFunctionSelectWidget);
}

void QtWidgetsApplication1::updateNavigation(int category)
{
    m_pBtnHome->setChecked(category == 0);
    for (int index = 0; index < m_categoryButtons.size(); ++index)
        m_categoryButtons.at(index)->setChecked(category == index + 1);
}

void QtWidgetsApplication1::prepareToolPage(QWidget *page)
{
    if (!page || page == m_pFunctionSelectWidget)
        return;
    if (!page->property("workspacePrepared").toBool()) {
        page->setProperty("workspacePrepared", true);
        for (auto *table : page->findChildren<QTableView*>()) {
            table->setAlternatingRowColors(true);
            table->setShowGrid(false);
            table->verticalHeader()->setDefaultSectionSize(38);
        }
        for (auto *button : page->findChildren<QPushButton*>()) {
            button->setCursor(Qt::PointingHandCursor);
            if (button->objectName() == "btnBackToMain" || button->objectName() == "btnResultBack") {
                button->setMaximumWidth(140);
                button->setText(QStringLiteral("← 返回分类"));
            }
        }
        for (auto *label : page->findChildren<QLabel*>())
            if (label->objectName() == "labelRepairDropArea" || label->objectName() == "labelPageTitle")
                label->setWordWrap(true);
    }
}

void QtWidgetsApplication1::addToolPage(QWidget *page)
{
    auto *scroll = new QScrollArea(m_pStackedWidget);
    scroll->setObjectName("toolPageScroll");
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    if (page->layout())
        page->layout()->setSizeConstraint(QLayout::SetMinimumSize);
    scroll->setWidget(page);
    m_toolContainers.insert(page, scroll);
    m_pStackedWidget->addWidget(scroll);
}

void QtWidgetsApplication1::showToolPage(QWidget *page)
{
    // Keep result headings and instructions, suppress only a redundant page title.
    for (auto *label : page->findChildren<QLabel*>("labelPageTitle", Qt::FindDirectChildrenOnly)) {
        if (label->text() == m_pHeaderTitle->text()) label->hide();
    }
    m_pStackedWidget->setCurrentWidget(m_toolContainers.value(page));
}

void QtWidgetsApplication1::updatePageHeader(const QString &title, const QString &subtitle, bool isHome)
{
    m_headerBack->setVisible(!isHome);
    m_headerBack->setToolTip(subtitle.isEmpty() ? QStringLiteral("返回工作台") :
        QStringLiteral("返回") + FunctionSelectWidget::categoryTitle(m_returnCategory));
    m_headerBack->setAccessibleName(m_headerBack->toolTip());
    if (m_pHeaderTitle)
        m_pHeaderTitle->setText(title);
    if (m_pHeaderSubtitle) {
        m_pHeaderSubtitle->setText(subtitle);
        m_pHeaderSubtitle->setVisible(!subtitle.isEmpty() && height() >= 680 && width() - m_pSideBarWidget->width() >= 640);
    }
    if (m_pBtnHome)
        m_pBtnHome->setChecked(isHome);
}

void QtWidgetsApplication1::showDeleteAccountSet()
{
    AppLogger::operation(QStringLiteral("显示删除账套页"));
    updatePageHeader(QStringLiteral("\u5220\u9664\u8d26\u5957"),
                     QStringLiteral("\u9009\u62e9\u9700\u8981\u79fb\u9664\u7684\u4e91\u7aef\u8d26\u5957\uff0c\u8bf7\u8c28\u614e\u64cd\u4f5c"));
    if (!m_pDeleteAccountSetWidget)
    {
        m_pDeleteAccountSetWidget = new DeleteAccountSetWidget(m_pGlobalData, this);
        addToolPage(m_pDeleteAccountSetWidget);
        connect(m_pDeleteAccountSetWidget, &DeleteAccountSetWidget::backToMain,
                this, &QtWidgetsApplication1::onBackToMain);
    }
    showToolPage(m_pDeleteAccountSetWidget);
    m_pDeleteAccountSetWidget->loadAccountSetList();
}

void QtWidgetsApplication1::showBackupAccountSet(bool restore)
{
    if (restore)
        updatePageHeader(QStringLiteral("恢复为新账套"), QStringLiteral("选择一个已有账套暂存备份包，在同一服务下创建新账套"));
    else
        updatePageHeader(QStringLiteral("备份下载"), QStringLiteral("将云端账套安全归档到本地"));
    auto *&page = restore ? m_cloudRestoreWidget : m_pBackupAccountSetWidget;
    if (!page)
    {
        page = new BackupAccountSetWidget(m_pGlobalData, this, restore);
        addToolPage(page);
        connect(page, &BackupAccountSetWidget::backToMain, this, &QtWidgetsApplication1::onBackToMain);
    }
    showToolPage(page);
    page->loadAccountSetList();
}

void QtWidgetsApplication1::showRepairAccountSet()
{
    AppLogger::operation(QStringLiteral("显示修复账套页"));
    updatePageHeader(QStringLiteral("\u4fee\u590d\u8d26\u5957"),
                     QStringLiteral("\u6309\u987a\u5e8f\u5904\u7406\u79d1\u76ee\u7f16\u7801\u51b2\u7a81\u3001\u540c\u7ea7\u79d1\u76ee\u91cd\u540d\u548c\u8f85\u52a9\u6838\u7b97\u975e\u5fc5\u5f55"));
    if (!m_pRepairAccountSetWidget)
    {
        m_pRepairAccountSetWidget = new RepairAccountSetWidget(m_pGlobalData, this);
        addToolPage(m_pRepairAccountSetWidget);
        connect(m_pRepairAccountSetWidget, &RepairAccountSetWidget::backToMain,
                this, &QtWidgetsApplication1::onBackToMain);
    }
    m_pRepairAccountSetWidget->setDateRepairOnly(false);
    showToolPage(m_pRepairAccountSetWidget);
    m_pRepairAccountSetWidget->loadAccountSetList();
}

void QtWidgetsApplication1::showVoucherDateRepair()
{
    AppLogger::operation(QStringLiteral("\u663e\u793a\u51ed\u8bc1\u65e5\u671f\u5f02\u5e38\u4fee\u590d\u9875"));
    updatePageHeader(QStringLiteral("\u51ed\u8bc1\u65e5\u671f\u5f02\u5e38\u4fee\u590d"),
                     QStringLiteral("\u5c06\u8d8a\u754c\u51ed\u8bc1\u65e5\u671f\u8c03\u6574\u4e3a\u5f53\u6708\u6700\u540e\u4e00\u5929"));
    if (!m_pRepairAccountSetWidget)
    {
        m_pRepairAccountSetWidget = new RepairAccountSetWidget(m_pGlobalData, this);
        addToolPage(m_pRepairAccountSetWidget);
        connect(m_pRepairAccountSetWidget, &RepairAccountSetWidget::backToMain,
                this, &QtWidgetsApplication1::onBackToMain);
    }
    m_pRepairAccountSetWidget->setDateRepairOnly(true);
    showToolPage(m_pRepairAccountSetWidget);
    m_pRepairAccountSetWidget->loadAccountSetList();
}

void QtWidgetsApplication1::showSiblingNameRepair()
{
    AppLogger::operation(QStringLiteral("显示同级科目重名处理页"));
    updatePageHeader(QStringLiteral("同级科目重名处理"),
                     QStringLiteral("优先保留一个使用过的科目原名，其余重名科目按编码生成唯一名称"));
    if (!m_pRepairAccountSetWidget)
    {
        m_pRepairAccountSetWidget = new RepairAccountSetWidget(m_pGlobalData, this);
        addToolPage(m_pRepairAccountSetWidget);
        connect(m_pRepairAccountSetWidget, &RepairAccountSetWidget::backToMain,
                this, &QtWidgetsApplication1::onBackToMain);
    }
    m_pRepairAccountSetWidget->setSiblingNameRepairOnly(true);
    showToolPage(m_pRepairAccountSetWidget);
    m_pRepairAccountSetWidget->loadAccountSetList();
}

void QtWidgetsApplication1::showEmptySubjectNameRepair()
{
    AppLogger::operation(QStringLiteral("\u663e\u793a\u7a7a\u79d1\u76ee\u540d\u79f0\u4fee\u590d\u9875"));
    updatePageHeader(QStringLiteral("\u7a7a\u79d1\u76ee\u540d\u79f0\u4fee\u590d"),
                     QStringLiteral("\u79d1\u76ee\u540d\u79f0\u4e3a\u7a7a\u65f6\uff0c\u4f7f\u7528\u79d1\u76ee\u7f16\u7801\u81ea\u52a8\u586b\u5145"));
    if (!m_pEmptySubjectNameWidget)
    {
        m_pEmptySubjectNameWidget = new EmptySubjectNameWidget(m_pGlobalData, this);
        addToolPage(m_pEmptySubjectNameWidget);
        connect(m_pEmptySubjectNameWidget, &EmptySubjectNameWidget::backToMain,
                this, &QtWidgetsApplication1::onBackToMain);
    }
    showToolPage(m_pEmptySubjectNameWidget);
    m_pEmptySubjectNameWidget->refreshInputFiles();
}

void QtWidgetsApplication1::showJsonQuery()
{
    AppLogger::operation(QStringLiteral("显示 JSON 查询页"));
    updatePageHeader(QStringLiteral("JSON \u6570\u636e\u67e5\u8be2"),
                     QStringLiteral("\u5feb\u901f\u68c0\u7d22\u548c\u67e5\u770b\u672c\u5730\u8d26\u5957\u6570\u636e"));
    if (!m_pJsonQueryWidget)
    {
        m_pJsonQueryWidget = new JsonQueryWidget(m_pGlobalData, this);
        addToolPage(m_pJsonQueryWidget);
        connect(m_pJsonQueryWidget, &JsonQueryWidget::backToMain,
                this, &QtWidgetsApplication1::onBackToMain);
    }
    showToolPage(m_pJsonQueryWidget);
    m_pJsonQueryWidget->loadFileList();
}

void QtWidgetsApplication1::showWecomDocument()
{
    updatePageHeader(QStringLiteral("企业微信文档读写"), QStringLiteral("通过链接查看或编辑文档，获取工作表并导出 JSON"));
    ensureWecomDocument();
    showToolPage(m_pWecomDocumentWidget);
}
void QtWidgetsApplication1::ensureWecomDocument()
{
    if (!m_pWecomDocumentWidget) {
        m_pWecomDocumentWidget = new WecomDocumentWidget(this);
        addToolPage(m_pWecomDocumentWidget);
        connect(m_pWecomDocumentWidget, &WecomDocumentWidget::backToMain, this, &QtWidgetsApplication1::onBackToMain);
    }
    if (m_wecomLocalServer) m_pWecomDocumentWidget->setAssistantStatus(m_wecomLocalServer->statusText());
}

void QtWidgetsApplication1::showSubjectCodeConflict()
{
    AppLogger::operation(QStringLiteral("\u663e\u793a\u79d1\u76ee\u7f16\u7801\u51b2\u7a81\u5904\u7406\u9875"));
    updatePageHeader(QStringLiteral("\u79d1\u76ee\u7f16\u7801\u51b2\u7a81\u5904\u7406"),
                     QStringLiteral("\u68c0\u67e5\u4f7f\u7528\u5e74\u5ea6\uff0c\u9009\u62e9\u4fdd\u7559\u79d1\u76ee\u5e76\u8f93\u51fa\u5904\u7406\u540e ZIP"));
    if (!m_pSubjectCodeConflictWidget)
    {
        m_pSubjectCodeConflictWidget = new SubjectCodeConflictWidget(m_pGlobalData, this);
        addToolPage(m_pSubjectCodeConflictWidget);
        connect(m_pSubjectCodeConflictWidget, &SubjectCodeConflictWidget::backToMain,
                this, &QtWidgetsApplication1::onBackToMain);
    }
    showToolPage(m_pSubjectCodeConflictWidget);
    m_pSubjectCodeConflictWidget->loadInputDirectory();
}

void QtWidgetsApplication1::showSubjectCodeSeparator()
{
    AppLogger::operation(QStringLiteral("显示科目编码添加分隔符页"));
    updatePageHeader(QStringLiteral("\u79d1\u76ee\u7f16\u7801\u6dfb\u52a0\u5206\u9694\u7b26"),
                     QStringLiteral("\u6279\u91cf\u89c4\u8303\u79d1\u76ee\u7f16\u7801\u7684\u5c42\u7ea7\u683c\u5f0f"));
    if (!m_pSubjectCodeSeparatorWidget)
    {
        m_pSubjectCodeSeparatorWidget = new SubjectCodeSeparatorWidget(m_pGlobalData, this);
        addToolPage(m_pSubjectCodeSeparatorWidget);
        connect(m_pSubjectCodeSeparatorWidget, &SubjectCodeSeparatorWidget::backToMain,
                this, &QtWidgetsApplication1::onBackToMain);
    }
    showToolPage(m_pSubjectCodeSeparatorWidget);
    m_pSubjectCodeSeparatorWidget->refreshInputFiles();
}

void QtWidgetsApplication1::showSubjectBalanceImport()
{
    updatePageHeader(QStringLiteral("科目余额表导账"), QStringLiteral("上传原始表格，新建企业专业版账套并跟踪结果"));
    if (!m_pSubjectBalanceImportWidget) {
        m_pSubjectBalanceImportWidget = new SubjectBalanceImportWidget(m_pGlobalData, this);
        addToolPage(m_pSubjectBalanceImportWidget);
        connect(m_pSubjectBalanceImportWidget, &SubjectBalanceImportWidget::backToMain,
                this, &QtWidgetsApplication1::onBackToMain);
    }
    showToolPage(m_pSubjectBalanceImportWidget);
    m_pSubjectBalanceImportWidget->reloadHistory();
}

void QtWidgetsApplication1::showImportPackageUpload()
{
    AppLogger::operation(QStringLiteral("显示上传压缩包页面"));
    updatePageHeader(QStringLiteral("\u4e0a\u4f20\u4e13\u4e1a\u7248\u8d26\u5957"),
                     QStringLiteral("\u4e0a\u4f20\u6570\u636e\u5305\u5e76\u8ddf\u8e2a\u5bfc\u5165\u8fdb\u5ea6"));
    ensureImportPackageUpload();
    showToolPage(m_pImportPackageUploadWidget);
    m_pImportPackageUploadWidget->reloadImportHistory();
}

void QtWidgetsApplication1::ensureImportPackageUpload()
{
    if (!m_pImportPackageUploadWidget)
    {
        m_pImportPackageUploadWidget = new ImportPackageUploadWidget(m_pGlobalData, this);
        addToolPage(m_pImportPackageUploadWidget);
        connect(m_pImportPackageUploadWidget, &ImportPackageUploadWidget::retryRequested,
            this, [this](const QString &id) { showRetry(true, id); });
        connect(m_pImportPackageUploadWidget, &ImportPackageUploadWidget::backToMain,
                this, &QtWidgetsApplication1::onBackToMain);
    }
}

void QtWidgetsApplication1::showCounterpartyConversion()
{
    updatePageHeader(QStringLiteral("往来单位转客户/供应商"), QStringLiteral("按科目名称转换辅助核算类别并合并同名单位"));
    if (!m_counterpartyConversion) {
        m_counterpartyConversion = new CounterpartyConversionWidget(this);
        addToolPage(m_counterpartyConversion);
        connect(m_counterpartyConversion, &CounterpartyConversionWidget::backToMain, this, &QtWidgetsApplication1::onBackToMain);
    }
    showToolPage(m_counterpartyConversion);
    m_counterpartyConversion->refreshInputFiles();
}

void QtWidgetsApplication1::showAllowNullAaType()
{
    AppLogger::operation(QStringLiteral("\u663e\u793a\u51ed\u8bc1\u8f85\u52a9\u6838\u7b97\u8865\u975e\u5fc5\u5f55\u9875\u9762"));
    updatePageHeader(QStringLiteral("\u51ed\u8bc1\u8f85\u52a9\u6838\u7b97"),
                     QStringLiteral("\u8865\u9f50\u8f85\u52a9\u6838\u7b97\u7684\u975e\u5fc5\u5f55\u914d\u7f6e"));
    if (!m_pAllowNullAaTypeWidget)
    {
        m_pAllowNullAaTypeWidget = new AllowNullAaTypeWidget(m_pGlobalData, this);
        addToolPage(m_pAllowNullAaTypeWidget);
        connect(m_pAllowNullAaTypeWidget, &AllowNullAaTypeWidget::backToMain,
                this, &QtWidgetsApplication1::onBackToMain);
    }
    showToolPage(m_pAllowNullAaTypeWidget);
    m_pAllowNullAaTypeWidget->refreshInputFiles();
}

void QtWidgetsApplication1::showReferenceAccountCodeRepair()
{
    AppLogger::operation(QStringLiteral("\u663e\u793a\u51ed\u8bc1\u4f59\u989d\u79d1\u76ee\u7f16\u7801\u4fee\u590d\u9875"));
    updatePageHeader(QStringLiteral("\u51ed\u8bc1\u4f59\u989d\u79d1\u76ee\u7f16\u7801\u4fee\u590d"),
                     QStringLiteral("\u4ece\u79d1\u76ee\u7f16\u7801\u63a8\u5bfc\u5c42\u7ea7\uff0c\u7edf\u4e00\u51ed\u8bc1\u548c\u4f59\u989d\u7684\u79d1\u76ee\u4f4d\u6570"));
    if (!m_pReferenceAccountCodeRepairWidget)
    {
        m_pReferenceAccountCodeRepairWidget = new ReferenceAccountCodeRepairWidget(m_pGlobalData, this);
        addToolPage(m_pReferenceAccountCodeRepairWidget);
        connect(m_pReferenceAccountCodeRepairWidget, &ReferenceAccountCodeRepairWidget::backToMain,
                this, &QtWidgetsApplication1::onBackToMain);
    }
    showToolPage(m_pReferenceAccountCodeRepairWidget);
    m_pReferenceAccountCodeRepairWidget->refreshInputFiles();
}

void QtWidgetsApplication1::showNonLeafVoucherRepair()
{
    AppLogger::operation(QStringLiteral("\u663e\u793a\u51ed\u8bc1\u975e\u672b\u7ea7\u79d1\u76ee\u8f6c\u6362\u9875"));
    updatePageHeader(QStringLiteral("\u51ed\u8bc1\u975e\u672b\u7ea7\u79d1\u76ee\u8f6c\u6362"),
                     QStringLiteral("\u91cd\u65b0\u63a8\u5bfc\u79d1\u76ee\u5c42\u7ea7\uff0c\u7531\u7528\u6237\u786e\u8ba4\u975e\u672b\u7ea7\u51ed\u8bc1\u7684\u76ee\u6807\u672b\u7ea7\u79d1\u76ee"));
    if (!m_pNonLeafVoucherRepairWidget)
    {
        m_pNonLeafVoucherRepairWidget = new NonLeafVoucherRepairWidget(m_pGlobalData, this);
        addToolPage(m_pNonLeafVoucherRepairWidget);
        connect(m_pNonLeafVoucherRepairWidget, &NonLeafVoucherRepairWidget::backToMain,
                this, &QtWidgetsApplication1::onBackToMain);
    }
    showToolPage(m_pNonLeafVoucherRepairWidget);
    m_pNonLeafVoucherRepairWidget->refreshInputFiles();
}

void QtWidgetsApplication1::showTrimSubjectName()
{
    AppLogger::operation(QStringLiteral("显示科目名称两侧空格清理页"));
    updatePageHeader(QStringLiteral("科目名称两侧空格清理"),
                     QStringLiteral("去除 AcctName 左右两侧的空白字符，保留名称中间内容"));
    if (!m_pTrimSubjectNameWidget)
    {
        m_pTrimSubjectNameWidget = new EmptySubjectNameWidget(
            m_pGlobalData, this, EmptySubjectNameWidget::TrimNameWhitespace);
        addToolPage(m_pTrimSubjectNameWidget);
        connect(m_pTrimSubjectNameWidget, &EmptySubjectNameWidget::backToMain,
                this, &QtWidgetsApplication1::onBackToMain);
    }
    showToolPage(m_pTrimSubjectNameWidget);
    m_pTrimSubjectNameWidget->refreshInputFiles();
}

void QtWidgetsApplication1::showSubjectMerge()
{
    AppLogger::operation(QStringLiteral("显示会计科目合并页"));
    updatePageHeader(QStringLiteral("会计科目合并"),
                     QStringLiteral("选择同父级科目，递归合并子科目、期初余额和凭证科目"));
    if (!m_pSubjectMergeWidget)
    {
        m_pSubjectMergeWidget = new SubjectMergeWidget(m_pGlobalData, this);
        addToolPage(m_pSubjectMergeWidget);
        connect(m_pSubjectMergeWidget, &SubjectMergeWidget::backToMain,
                this, &QtWidgetsApplication1::onBackToMain);
    }
    showToolPage(m_pSubjectMergeWidget);
    m_pSubjectMergeWidget->refreshInputFiles();
}

void QtWidgetsApplication1::showAccess2003Converter()
{
    AppLogger::operation(QStringLiteral("显示 Access 2003 批量转换页"));
    updatePageHeader(QStringLiteral("Access 2003 批量转换"),
                     QStringLiteral("调用本机 Access 2003，将 AIS、AIY、MDB 批量转换为 Access 2002-2003 格式"));
    if (!m_pAccess2003ConverterWidget)
    {
        m_pAccess2003ConverterWidget = new Access2003ConverterWidget(m_pGlobalData, this);
        addToolPage(m_pAccess2003ConverterWidget);
        connect(m_pAccess2003ConverterWidget, &Access2003ConverterWidget::backToMain,
                this, &QtWidgetsApplication1::onBackToMain);
    }
    showToolPage(m_pAccess2003ConverterWidget);
}

void QtWidgetsApplication1::showDatabaseCleanup()
{
    if (property("localDatabaseCommandBusy").toBool()) {
        ui.statusBar->showMessage(QStringLiteral("本地数据库命令执行中，请稍后再试。"), 5000);
        return;
    }
    updatePageHeader(QString::fromUtf8(u8"选择删除数据库"),
                     QString::fromUtf8(u8"勾选要删除的用户数据库，支持全选，保留系统数据库"));
    if (!m_pDatabaseCleanupWidget) {
        m_pDatabaseCleanupWidget = new DatabaseCleanupWidget(this);
        addToolPage(m_pDatabaseCleanupWidget);
        connect(m_pDatabaseCleanupWidget, &DatabaseCleanupWidget::backToMain,
                this, &QtWidgetsApplication1::onBackToMain);
    }
    showToolPage(m_pDatabaseCleanupWidget);
}

void QtWidgetsApplication1::showBackupRestore(int softwareId)
{
    if (property("localDatabaseCommandBusy").toBool()) {
        ui.statusBar->showMessage(QStringLiteral("本地数据库命令执行中，请稍后再试。"), 5000);
        return;
    }
    updatePageHeader(QStringLiteral("恢复备份包"),
        QStringLiteral("选择备份类型，恢复到数据库或将利信 LBK 转为 MDB 文件"));
    if (!m_pBackupRestoreWidget) {
        m_pBackupRestoreWidget = new BackupRestoreWidget(this);
        addToolPage(m_pBackupRestoreWidget);
        connect(m_pBackupRestoreWidget, &BackupRestoreWidget::backToMain,
            this, &QtWidgetsApplication1::onBackToMain);
    }
    if (softwareId) m_pBackupRestoreWidget->selectSoftware(softwareId);
    showToolPage(m_pBackupRestoreWidget);
}

void QtWidgetsApplication1::showRetry(bool fromUpload, const QString &id)
{
    m_retryFromUpload = fromUpload;
    updatePageHeader(QStringLiteral("附件补传"), QStringLiteral("查询原导入记录，补齐缺件或向单据新增附件"));
    if (fromUpload) {
        m_headerBack->setToolTip(QStringLiteral("返回上传专业版账套"));
        m_headerBack->setAccessibleName(m_headerBack->toolTip());
    }
    m_retry->enter(id);
    showToolPage(m_retry);
}

void QtWidgetsApplication1::onBackToMain()
{
    if (m_retryFromUpload && m_pStackedWidget->currentWidget() == m_toolContainers.value(m_retry)) {
        updatePageHeader(QStringLiteral("上传专业版账套"), QStringLiteral("上传数据包并跟踪导入进度"));
        showToolPage(m_pImportPackageUploadWidget);
        return;
    }
    showCategory(m_returnCategory);
}

void QtWidgetsApplication1::showVoucherGroupNumRepair()
{
    updatePageHeader(QStringLiteral("凭证编号修复"), QStringLiteral("将小数凭证编号转为整数，并展示编号调整明细"));
    if (!m_pVoucherGroupNumWidget) {
        m_pVoucherGroupNumWidget = new VoucherGroupNumWidget(m_pGlobalData, this);
        addToolPage(m_pVoucherGroupNumWidget);
        connect(m_pVoucherGroupNumWidget, &VoucherGroupNumWidget::backToMain,
            this, &QtWidgetsApplication1::onBackToMain);
    }
    showToolPage(m_pVoucherGroupNumWidget);
    m_pVoucherGroupNumWidget->refreshInputFiles();
}

void QtWidgetsApplication1::onFunctionSelected(int functionId)
{
    AppLogger::operation(QStringLiteral("选择功能 functionId=%1").arg(functionId));
    if (functionId == 31) {
        const QString error = m_captureBridge->open();
        if (!error.isEmpty() && !error.contains(QStringLiteral("已取消")))
            QMessageBox::warning(this, QStringLiteral("网络抓包"), error);
        return;
    }
    if (functionId == 33) {
        m_returnCategory = m_pFunctionSelectWidget->currentCategory();
        showRetry(false, {});
        return;
    }
    if (functionId != 7) {
        m_returnCategory = FunctionSelectWidget::categoryForFunction(functionId);
        updateNavigation(m_returnCategory);
    }
    switch (functionId)
    {
    case 1:
        showDeleteAccountSet();
        break;
    case 2:
        showBackupAccountSet();
        break;
    case 32:
        showBackupAccountSet(true);
        break;
    case 3:
        showRepairAccountSet();
        break;
    case 5:
        showSubjectCodeConflict();
        break;
    case 6:
        showSiblingNameRepair();
        break;
    case 7:
        onCopyNingMengCookie();
        break;
    case 8:
        showJsonQuery();
        break;
    case 29:
        showCounterpartyConversion();
        break;
    case 28:
        showWecomDocument();
        break;
    case 30:
        updatePageHeader(QStringLiteral("问题资料下载"), QStringLiteral("按日期和手机号筛选排查包，或按问题编号收集企微资料"));
        showToolPage(m_diagnostics);
        break;
    case 9:
        showSubjectCodeSeparator();
        break;
    case 10:
        showImportPackageUpload();
        break;
    case 11:
        showAllowNullAaType();
        break;
    case 12:
        showVoucherDateRepair();
        break;
    case 13:
        showEmptySubjectNameRepair();
        break;
    case 14:
        showReferenceAccountCodeRepair();
        break;
    case 15:
        showNonLeafVoucherRepair();
        break;
    case 16:
        showTrimSubjectName();
        break;
    case 17:
        showSubjectMerge();
        break;
    case 18:
        showAccess2003Converter();
        break;
    case 19:
        showBackupRestore(19);
        break;
    case 20:
        showBackupRestore();
        break;
    case 24:
        showSubjectBalanceImport();
        break;
    case 23:
        showVoucherGroupNumRepair();
        break;
    case 27:
        showBackupRestore(27);
        break;
    case 26:
        showBackupRestore(26);
        break;
    case 25:
        showBackupRestore(25);
        break;
    case 22:
        showBackupRestore(22);
        break;
    case 21:
        showDatabaseCleanup();
        break;
    }
}

void QtWidgetsApplication1::onOpenWebsite()
{
    AppLogger::operation(QStringLiteral("打开柠檬云官网"));
    lemoncofighelper configHelper;
    const QString wbgateUrl = configHelper.GetAccountUrlByKey("wbgateMenuUrl");
    if (wbgateUrl.isEmpty())
    {
        QMessageBox::warning(this, QStringLiteral("提示"),
                             QStringLiteral("wbgateMenuUrl 未配置"));
        return;
    }

    if (!m_browserLoginBridge) {
        m_browserLoginBridge = new BrowserLoginBridge(this);
        m_browserLoginBridge->finished = [](bool success) {
            if (success) AppLogger::operation(QStringLiteral("浏览器登录同步完成"));
            else AppLogger::operation(QStringLiteral("浏览器登录同步未完成，请检查扩展后重新打开官网"));
        };
    }
    QString error;
    const QUrl handoffUrl = m_browserLoginBridge->start(m_pGlobalData->m_strNingMengCookie, QUrl(wbgateUrl), &error);
    if (handoffUrl.isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("打开官网失败"), error);
        return;
    }
    if (!QDesktopServices::openUrl(handoffUrl))
    {
        m_browserLoginBridge->cancel();
        AppLogger::error(QStringLiteral("使用默认浏览器打开柠檬云官网失败"));
        QMessageBox::warning(this, QStringLiteral("提示"),
                             QStringLiteral("无法打开柠檬云官网，请检查系统默认浏览器设置"));
    }
    else
    {
        AppLogger::operation(QStringLiteral("已请求默认浏览器连接登录助手"));
    }
}

QString QtWidgetsApplication1::activeNingMengCookie() const
{
    return m_pGlobalData && m_pGlobalData->m_bLogin ? m_pGlobalData->m_strNingMengCookie : QString();
}

QJsonObject QtWidgetsApplication1::readLocalAuthCookie(const QJsonObject &request) const
{
    if (request.value("protocolVersion") != QJsonValue(LocalToolEndpoint::ProtocolVersion))
        return LocalToolServer::error("unsupported_version", QStringLiteral("本机接口版本不匹配。"));
    if (request.value("action") != QJsonValue("read_cookie"))
        return LocalToolServer::error("unsupported_action", QStringLiteral("本机登录接口支持读取当前 Cookie。"));
    for (const auto &key : request.keys()) {
        if (key != "protocolVersion" && key != "action" && key != "environment" && key != "reveal")
            return LocalToolServer::error("invalid_request", QStringLiteral("请求包含不支持的字段。"));
    }
    if (!request.value("reveal").isBool())
        return LocalToolServer::error("invalid_request", QStringLiteral("reveal 必须为布尔值。"));
    if (!centralWidget()->isEnabled())
        return LocalToolServer::error("busy", QStringLiteral("工作助手正在切换环境，请稍后重试。"));

    const QString active = lemoncofighelper::CurrentHttpEnvironment();
    if (request.contains("environment")) {
        const QString expected = request.value("environment").toString();
        if (expected != "Pro" && expected != "Dev2")
            return LocalToolServer::error("invalid_environment", QStringLiteral("预期环境只接受 Pro 或 Dev2。"));
        if (expected != active)
            return LocalToolServer::error("environment_mismatch", QStringLiteral("工作助手登录环境与命令指定的环境不一致。"),
                {{"requestedEnvironment", expected}, {"activeEnvironment", active}});
    }
    const QString cookie = activeNingMengCookie();
    if (cookie.trimmed().isEmpty())
        return LocalToolServer::error("auth_required", QStringLiteral("请先在工作助手登录柠檬云。"));
    const bool reveal = request.value("reveal").toBool();
    return LocalToolServer::success({{"source", "desktop"}, {"environment", active},
        {"revealed", reveal}, {"ningmengCookie", reveal ? cookie : QStringLiteral("***")}});
}

void QtWidgetsApplication1::onCopyNingMengCookie()
{
    AppLogger::operation(QStringLiteral("复制 ningmengcookie"));
    const QString cookie = activeNingMengCookie();
    if (cookie.isEmpty())
    {
        QMessageBox::warning(this, QStringLiteral("\u63d0\u793a"),
                             QStringLiteral("ningmengcookie \u4e3a\u7a7a"));
        return;
    }
    QClipboard *clipboard = QApplication::clipboard();
    clipboard->setText(cookie);
    QMessageBox::information(this, QStringLiteral("\u83b7\u53d6ningmengcookie"),
                             QStringLiteral("ningmengcookie \u5df2\u590d\u5236\u5230\u526a\u8d34\u677f\uff1a\n") + cookie);
}


void QtWidgetsApplication1::setupTray()
{
    const bool production = lemoncofighelper::CurrentHttpEnvironment() == "Pro";
    QIcon icon;
    for (int size : {16, 24, 32, 48, 64}) {
        QPixmap pixmap(size, size);
        pixmap.fill(Qt::transparent);
        QPainter painter(&pixmap);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(production ? "#287de0" : "#ed922b"));
        if (production) painter.drawEllipse(QRectF(1, 1, size - 2, size - 2));
        else painter.drawRoundedRect(QRectF(1, 1, size - 2, size - 2), size / 5.0, size / 5.0);
        QFont font("Arial"); font.setBold(true); font.setPixelSize(size * 0.65);
        painter.setFont(font);
        painter.setPen(production ? Qt::white : Qt::black);
        painter.drawText(pixmap.rect(), Qt::AlignCenter, production ? "P" : "T");
        painter.end();
        icon.addPixmap(pixmap);
    }
    setWindowIcon(icon);
    m_trayIcon = new QSystemTrayIcon(icon, this);
    m_sessionToolTip = QStringLiteral("柠檬云工作助手 · ") + m_environmentName;
    m_trayIcon->setToolTip(m_sessionToolTip);
    auto *menu = new QMenu(this);
    menu->addAction(QStringLiteral("打开主窗口"), this, &QtWidgetsApplication1::restoreFromTray);
    m_trayRefresh = menu->addAction(QStringLiteral("立即刷新授权"), this, &QtWidgetsApplication1::refreshSessionRequested);
    m_traySwitch = menu->addAction(production ? QStringLiteral("切换到测试环境") : QStringLiteral("切换到正式环境"),
        this, &QtWidgetsApplication1::requestEnvironmentSwitch);
    menu->addSeparator();
    menu->addAction(QStringLiteral("退出工具"), this, &QtWidgetsApplication1::requestExit);
    m_trayIcon->setContextMenu(menu);
    connect(m_trayIcon, &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason reason) {
        if (reason == QSystemTrayIcon::Trigger || reason == QSystemTrayIcon::DoubleClick) restoreFromTray();
    });
    m_trayIcon->show();
}

void QtWidgetsApplication1::closeEvent(QCloseEvent *event)
{
    if (!QSystemTrayIcon::isSystemTrayAvailable()) {
        event->ignore();
        showMinimized();
        return;
    }
    event->ignore();
    m_wasMaximized = isMaximized();
    hide();
    // Switching environments recreates this window. Explain the tray only once per run.
    static bool trayHintShown = false;
    if (!trayHintShown) {
        trayHintShown = true;
        m_trayIcon->showMessage(QStringLiteral("已在后台运行 · ") + m_environmentName,
            QStringLiteral("点击托盘图标恢复窗口；右键菜单可切换环境或退出。授权将继续自动刷新。"));
    }
}

void QtWidgetsApplication1::restoreFromTray()
{
    if (m_wasMaximized) showMaximized(); else showNormal();
#ifdef Q_OS_WIN
    // Qt skips showing an already "visible" widget if only its HWND was hidden.
    if (!testAttribute(Qt::WA_DontShowOnScreen) && windowHandle()) {
        const auto hwnd = reinterpret_cast<HWND>(windowHandle()->winId());
        if (hwnd && !::IsWindowVisible(hwnd))
            ::ShowWindow(hwnd, isMaximized() ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL);
    }
#endif
    raise();
    activateWindow();
}

bool QtWidgetsApplication1::hasActiveTasks() const
{
    for (auto *object : findChildren<QObject*>()) {
        for (const auto &name : object->dynamicPropertyNames())
            if (name.startsWith("sessionBusy") && object->property(name.constData()).toBool()) return true;
    }
    for (auto *reply : CHttpRequestHelper::networkManager()->findChildren<QNetworkReply*>())
        if (!reply->isFinished()) return true;
    return false;
}

void QtWidgetsApplication1::requestEnvironmentSwitch()
{
    if (canSwitchEnvironment()) emit switchEnvironmentRequested();
}

bool QtWidgetsApplication1::canSwitchEnvironment()
{
    if (!centralWidget()->isEnabled() || QApplication::activeModalWidget()) return false;
    if (hasActiveTasks()) {
        if (!isVisible() || isMinimized()) restoreFromTray();
        ui.statusBar->showMessage(QStringLiteral("当前有任务或网络请求正在进行，请等它完成或停止任务后再切换环境。"), 5000);
        return false;
    }
    return true;
}

void QtWidgetsApplication1::setEnvironmentSwitching(bool switching)
{
    centralWidget()->setEnabled(!switching);
    m_trayRefresh->setEnabled(!switching);
    m_traySwitch->setEnabled(!switching);
    m_cancelSwitch->setVisible(switching);
    if (switching) {
        const auto message = QStringLiteral("正在%1…").arg(m_traySwitch->text());
        ui.statusBar->showMessage(message);
        m_trayIcon->setToolTip(message);
    } else {
        ui.statusBar->clearMessage();
        m_trayIcon->setToolTip(m_sessionToolTip);
    }
}

void QtWidgetsApplication1::requestExit()
{
    // Explicit exit takes precedence over backup polling, modal dialogs and
    // worker teardown. Do not run destructors or wait for background tasks.
#ifdef Q_OS_WIN
    ::TerminateProcess(::GetCurrentProcess(), 0);
#endif
    std::_Exit(0);
}

void QtWidgetsApplication1::updateSessionStatus(const QString &message, bool warning)
{
    for (const char *name : {"sessionStatusDot", "sessionStatusText"}) {
        auto *item = findChild<QLabel*>(name);
        if (item && warning != m_sessionWarning) {
            item->setProperty("warning", warning);
            item->style()->unpolish(item);
            item->style()->polish(item);
            item->update();
        }
    }
    if (auto *label = findChild<QLabel*>("sessionStatusText")) {
        label->setText(warning ? QStringLiteral("授权需要关注") : QStringLiteral("授权自动续期"));
        label->setToolTip(message);
    }
    if (auto *card = findChild<QFrame*>("sideSessionCard")) card->setToolTip(message);
    if (warning && !m_sessionWarning)
        m_trayIcon->showMessage(QStringLiteral("登录授权 · ") + m_environmentName, message, QSystemTrayIcon::Warning);
    m_sessionWarning = warning;
    m_sessionToolTip = QStringLiteral("柠檬云工作助手 · ") + m_environmentName + "\n" + message;
    m_trayIcon->setToolTip(m_sessionToolTip);
}
