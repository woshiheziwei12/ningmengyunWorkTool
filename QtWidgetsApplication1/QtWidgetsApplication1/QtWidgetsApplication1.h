#pragma once

#include <QtWidgets/QMainWindow>
#include <QPointer>
#include <QVector>
#include <QHash>
#include "ui_QtWidgetsApplication1.h"

class GlobalData;
class FunctionSelectWidget;
class DeleteAccountSetWidget;
class BackupAccountSetWidget;
class RepairAccountSetWidget;
class JsonQueryWidget;
class WecomDocumentWidget;
class DiagnosticDownloadWidget;
class CaptureBridge;
class WecomLocalServer;
class LocalToolServer;
class BrowserLoginBridge;
class SubjectCodeConflictWidget;
class SubjectCodeSeparatorWidget;
class AttachmentRetryPage;
class ImportPackageUploadWidget;
class SubjectBalanceImportWidget;
class AllowNullAaTypeWidget;
class CounterpartyConversionWidget;
class EmptySubjectNameWidget;
class ReferenceAccountCodeRepairWidget;
class NonLeafVoucherRepairWidget;
class SubjectMergeWidget;
class Access2003ConverterWidget;
class DatabaseCleanupWidget;
class BackupRestoreWidget;
class VoucherGroupNumWidget;
class QStackedWidget;
class QPushButton;
class QLabel;
class QFrame;
class QJsonObject;
class QVBoxLayout;
class QHBoxLayout;
class QResizeEvent;
class QShowEvent;
class QScreen;
class QSystemTrayIcon;
class QCloseEvent;

class QtWidgetsApplication1 : public QMainWindow
{
    Q_OBJECT

public:
    explicit QtWidgetsApplication1(GlobalData *globalData, QWidget *parent = nullptr);
    ~QtWidgetsApplication1();
    bool hasActiveTasks() const;
    bool canSwitchEnvironment();
    void setEnvironmentSwitching(bool switching);
    void restoreFromTray();
    void updateSessionStatus(const QString &message, bool warning);

signals:
    void switchEnvironmentRequested();
    void cancelEnvironmentSwitch();
    void refreshSessionRequested();

protected:
    void resizeEvent(QResizeEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void closeEvent(QCloseEvent *event) override;

private slots:
    void onFunctionSelected(int functionId);
    void onBackToMain();
    void onOpenWebsite();
    void onCopyNingMengCookie();

private:
    void setupTray();
    void requestEnvironmentSwitch();
    void requestExit();
    QSystemTrayIcon *m_trayIcon = nullptr;
    QAction *m_trayRefresh = nullptr;
    QAction *m_traySwitch = nullptr;
    QPushButton *m_cancelSwitch = nullptr;
    bool m_wasMaximized = false;
    QString m_sessionToolTip;
    bool m_sessionWarning = false;
    QString m_environmentName;
    void updatePageHeader(const QString &title, const QString &subtitle, bool isHome = false);
    void updateResponsiveChrome();
    void trackScreen(QScreen *screen);
    void applyScreenConstraints(QScreen *screen);
    void onAvailableGeometryChanged(const QRect &geometry);
    void onScreenChanged(QScreen *screen);
    void showFunctionSelect();
    void showCategory(int category);
    void updateNavigation(int category);
    void prepareToolPage(QWidget *page);
    void addToolPage(QWidget *page);
    void showToolPage(QWidget *page);
    QHash<QWidget*, QWidget*> m_toolContainers;
    QVector<QPushButton*> m_categoryButtons;
    int m_returnCategory = 0;
    void showDeleteAccountSet();
    void showBackupAccountSet(bool restore = false);
    void showRepairAccountSet();
    void showVoucherDateRepair();
    void showSiblingNameRepair();
    void showEmptySubjectNameRepair();
    void showJsonQuery();
    void showWecomDocument();
    void ensureWecomDocument();
    void showSubjectCodeConflict();
    void showSubjectCodeSeparator();
    void showImportPackageUpload();
    void ensureImportPackageUpload();
    void showRetry(bool fromUpload, const QString &id);
    AttachmentRetryPage *m_retry = nullptr;
    bool m_retryFromUpload = false;
    void showSubjectBalanceImport();
    void showAllowNullAaType();
    void showCounterpartyConversion();
    void showReferenceAccountCodeRepair();
    void showNonLeafVoucherRepair();
    void showTrimSubjectName();
    void showSubjectMerge();
    void showAccess2003Converter();
    void showDatabaseCleanup();
    void showBackupRestore(int softwareId = 0);
    void showVoucherGroupNumRepair();
    // Returns the Cookie from the active workbench session.
    QString activeNingMengCookie() const;
    // Serves read-only Cookie requests from the current Windows user's CLI.
    QJsonObject readLocalAuthCookie(const QJsonObject &request) const;

    Ui::QtWidgetsApplication1Class ui;
    GlobalData *m_pGlobalData;

    QStackedWidget *m_pStackedWidget;
    FunctionSelectWidget *m_pFunctionSelectWidget;
    DeleteAccountSetWidget *m_pDeleteAccountSetWidget;
    BackupAccountSetWidget *m_pBackupAccountSetWidget;
    BackupAccountSetWidget *m_cloudRestoreWidget = nullptr;
    RepairAccountSetWidget *m_pRepairAccountSetWidget;
    JsonQueryWidget *m_pJsonQueryWidget;
    WecomDocumentWidget *m_pWecomDocumentWidget = nullptr;
    DiagnosticDownloadWidget *m_diagnostics = nullptr;
    CaptureBridge *m_captureBridge = nullptr;
    WecomLocalServer *m_wecomLocalServer = nullptr;
    LocalToolServer *m_packageLocalServer = nullptr;
    LocalToolServer *m_bakLocalServer = nullptr;
    LocalToolServer *m_authLocalServer = nullptr;
    BrowserLoginBridge *m_browserLoginBridge = nullptr;
    SubjectCodeConflictWidget *m_pSubjectCodeConflictWidget;
    SubjectCodeSeparatorWidget *m_pSubjectCodeSeparatorWidget;
    ImportPackageUploadWidget *m_pImportPackageUploadWidget;
    SubjectBalanceImportWidget *m_pSubjectBalanceImportWidget = nullptr;
    AllowNullAaTypeWidget *m_pAllowNullAaTypeWidget;
    CounterpartyConversionWidget *m_counterpartyConversion = nullptr;
    EmptySubjectNameWidget *m_pEmptySubjectNameWidget;
    EmptySubjectNameWidget *m_pTrimSubjectNameWidget;
    ReferenceAccountCodeRepairWidget *m_pReferenceAccountCodeRepairWidget;
    NonLeafVoucherRepairWidget *m_pNonLeafVoucherRepairWidget;
    SubjectMergeWidget *m_pSubjectMergeWidget;
    Access2003ConverterWidget *m_pAccess2003ConverterWidget;
    BackupRestoreWidget *m_pBackupRestoreWidget = nullptr;
    DatabaseCleanupWidget *m_pDatabaseCleanupWidget = nullptr;
    VoucherGroupNumWidget *m_pVoucherGroupNumWidget = nullptr;
    QPushButton *m_pBtnOpenWebsite;
    QPushButton *m_pBtnHome;
    QPushButton *m_headerBack = nullptr;
    QLabel *m_pHeaderTitle;
    QLabel *m_pHeaderSubtitle;
    QWidget *m_pSideBarWidget;
    QWidget *m_pBrandWidget;
    QLabel *m_pBrandTitle;
    QLabel *m_pBrandSubtitle;
    QLabel *m_pNavCaption;
    QFrame *m_pSessionCard;
    QLabel *m_pSideVersion;
    QVBoxLayout *m_pSideBarLayout;
    QHBoxLayout *m_pBrandLayout;
    QPointer<QScreen> m_pTrackedScreen;
};

