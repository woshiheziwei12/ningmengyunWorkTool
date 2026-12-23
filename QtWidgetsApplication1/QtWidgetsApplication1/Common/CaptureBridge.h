#pragma once
#include "LocalToolServer.h"
#include <QApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScopedValueRollback>
#include <QStandardPaths>
#include <QTimer>
#include <QUuid>
#include <QWidget>
#include <qt_windows.h>
#include <shellapi.h>
#pragma comment(lib, "Shell32.lib")

// Only the signed-in desktop owns the pipe. The caller never supplies an EXE,
// command line, output path or shell verb.
class CaptureBridge final : public QObject
{
public:
    explicit CaptureBridge(QWidget *owner) : QObject(owner), m_owner(owner)
    {
        auto *timer = new QTimer(this);
        connect(timer, &QTimer::timeout, this, [this] { history(true); });
        timer->start(3600000);
        history(true);
    }

    ~CaptureBridge() override { if (m_helper) CloseHandle(m_helper); }

    QString open()
    {
        if (m_launching) return {};
        if (helperAlive() || QStandardPaths::isTestModeEnabled()) {
            if (m_helper) AllowSetForegroundWindow(GetProcessId(m_helper));
            // A tray window is hidden. Ask the paired process to show itself
            // on its next idle poll or capture progress update.
            m_restoreRequested = true;
            return {};
        }
        QScopedValueRollback<bool> launching(m_launching, true);
        const QDir base(QCoreApplication::applicationDirPath());
        QString path = base.filePath("LemonCapture/LemonCapture.exe");
        if (!QFileInfo::exists(path)) path = base.filePath("../LemonCapture/bin/LemonCapture.exe");
        const QFileInfo exe(path);
        if (!exe.isFile() || !exe.dir().exists("engine.py"))
            return QStringLiteral("找不到 LemonCapture.exe 或 engine.py，请检查抓包工具目录。");
        const std::wstring file = QDir::toNativeSeparators(exe.absoluteFilePath()).toStdWString();
        const std::wstring folder = QDir::toNativeSeparators(exe.absolutePath()).toStdWString();
        const std::wstring args = QStringLiteral("--desktop %1").arg(GetCurrentProcessId()).toStdWString();
        SHELLEXECUTEINFOW info{};
        info.cbSize = sizeof(info);
        info.fMask = SEE_MASK_FLAG_NO_UI | SEE_MASK_NOCLOSEPROCESS;
        info.hwnd = reinterpret_cast<HWND>(m_owner->winId());
        info.lpVerb = L"runas";
        info.lpFile = file.c_str();
        info.lpDirectory = folder.c_str();
        info.lpParameters = args.c_str();
        info.nShow = SW_SHOWNORMAL;
        if (!ShellExecuteExW(&info) || !info.hProcess)
            return GetLastError() == ERROR_CANCELLED ? QStringLiteral("已取消管理员启动。") : QStringLiteral("无法启动网络抓包。");
        m_helper = info.hProcess;
        return {};
    }

    void handle(const QJsonObject &request, LocalToolServer::Reply reply, quint32 peerPid)
    {
        if (request.value("action") != "export-filtered") {
            reply(dispatch(request, peerPid));
            return;
        }
        using Server = LocalToolServer;
        if (request.value("protocolVersion").toInt() != 1 || request.size() != 2) {
            reply(Server::error("invalid_request", QStringLiteral("导出当前筛选结果无需编号或路径。")));
            return;
        }
        if (!helperAlive() && !QStandardPaths::isTestModeEnabled()) {
            reply(Server::error("no_window", QStringLiteral("没有与工作助手配对的抓包窗口。")));
            return;
        }
        if (m_filteredReply || m_state == "opening" || m_state == "starting") {
            reply(Server::error("busy", QStringLiteral("正在切换抓包目标或导出筛选结果，请稍后重试。")));
            return;
        }
        m_filteredReply = reply;
        m_exportTicket = QUuid::createUuid().toString(QUuid::Id128);
        QTimer::singleShot(60000, this, [this, ticket = m_exportTicket] {
            if (m_exportTicket == ticket)
                finishExport(LocalToolServer::error("export_timeout", QStringLiteral("窗口未及时确认，请核对历史记录和抓包工具版本。")));
        });
    }

    QJsonObject dispatch(const QJsonObject &request, quint32 peerPid)
    {
        using Server = LocalToolServer;
        const auto invalid = [] { return Server::error("invalid_request", QStringLiteral("请检查操作、PID 和会话编号。抓包不需要指定时长。")); };
        if (request.value("protocolVersion").toInt() != 1) return invalid();
        const QString action = request.value("action").toString();
        const QString id = request.value("id").toString();
        const bool alive = helperAlive();
        if (action == "available" || action == "progress" || action == "filtered-result") {
            // Never trust a PID supplied in JSON. Only our live child may claim work.
            const DWORD expected = QStandardPaths::isTestModeEnabled() ? GetCurrentProcessId()
                : (alive ? GetProcessId(m_helper) : 0);
            if (!expected || peerPid != expected) return invalid();
        }
        if (action == "filtered-result") {
            if (!m_exportSent || !m_filteredReply || request.value("ticket").toString() != m_exportTicket)
                return invalid();
            const auto count = request.value("count").toInt(-1);
            if (count == 0) {
                finishExport(Server::error("empty_filter", QStringLiteral("当前筛选结果为空。")));
            } else {
                const auto root = folder();
                const QFileInfo file(QDir(root).filePath("manual-" + id + ".json"));
                if (count < 1 || count > 30000 || !validId(id) || root.isEmpty() ||
                    file.isSymLink() || !file.isFile() || file.size() == 0)
                    finishExport(Server::error("export_failed", QStringLiteral("无法保存筛选结果，请检查历史目录和可用空间。")));
                else
                    finishExport(Server::success({{"id",id},{"source","manual"},{"count",count},
                        {"file",QDir::toNativeSeparators(file.absoluteFilePath())}}));
            }
            return Server::success({});
        }
        if (action == "available") {
            // The paired process polls only after releasing its last ticket.
            // Recover if a pipe closed before delivery of the offer or final report.
            if (request.value("idle").toBool() && active() && m_state != "opening")
                m_state = "disconnected";
            if (m_state != "opening" || m_stop) return helperReply({});
            if (request.value("busy").toBool() || creationTime(m_pid) != m_birth) {
                m_state = "cancelled";
                return helperReply({});
            }
            m_state = "starting";
            return helperReply(status());
        }
        if (action == "history") return Server::success({{"items",history(true)}});
        if (action == "export") {
            if (!validId(id)) return invalid();
            for (const auto &entry : history(false))
                if (entry.toObject().value("id").toString() == id) return Server::success(entry.toObject());
            if (id == m_id && m_state == "running" && !m_stop) return snapshot();
            return Server::error("not_found", QStringLiteral("记录未生成或已过期。"));
        }
        if (action == "status") {
            if (!id.isEmpty() && id != m_id) return Server::error("not_found", QStringLiteral("请查询历史记录。"));
            return Server::success(status());
        }
        if (action == "start") {
            const int pid = request.value("pid").toInt();
            if (pid <= 4 || request.size() != 3) return invalid();
            if (active() && !m_stop && pid == m_pid && m_state != "saving" && m_birth == creationTime(pid)) {
                auto data = status();
                data["reused"] = true;
                return Server::success(data);
            }
            if (active() || m_filteredReply || m_launching || !m_owner->isEnabled() || QApplication::activeModalWidget())
                return Server::error("busy",QStringLiteral("已有调试请求或工作助手正在操作，请稍后重试。"));
            DWORD targetSession = 0, currentSession = 0;
            if (!ProcessIdToSessionId(DWORD(pid), &targetSession) ||
                !ProcessIdToSessionId(GetCurrentProcessId(), &currentSession) || targetSession != currentSession)
                return Server::error("invalid_target",QStringLiteral("目标进程已退出或不属于当前桌面。"));
            m_birth = creationTime(pid);
            if (!m_birth) return Server::error("invalid_target",QStringLiteral("无法核实目标进程的启动时间。"));
            m_id = QUuid::createUuid().toString(QUuid::Id128);
            m_length = 0;
            m_pid = pid; m_count = 0; m_stop = false;
            m_state = "opening";
            const QString ticket = m_id;
            // Return the ticket before Windows shows its elevation dialog.
            if (!alive && !QStandardPaths::isTestModeEnabled()) QTimer::singleShot(0, this, [this,ticket] {
                if (ticket != m_id || m_stop || m_state != "opening" || helperAlive()) return;
                if (creationTime(m_pid) != m_birth) {m_state = "cancelled";return;}
                const QString error = open();
                if (!error.isEmpty() && m_id==ticket && !m_stop) m_state = "launch_failed";
            });
            return Server::success(status());
        }
        if (!validId(id) || id != m_id) return invalid();
        if (action == "stop") {
            if (active()) {
                m_stop = true;
                if (m_state == "opening") m_state = "cancelled";
            }
            return Server::success(status());
        }
        if (action == "progress") {
            const QString state = request.value("state").toString();
            const int count = request.value("count").toInt(-1);
            if (count < 0 || !QStringList{"starting","running","saving","completed","cancelled","failed"}.contains(state))
                return invalid();
            if (!active()) return helperReply({{"stop",true}});
            if (state=="running") {
                m_length = request.value("bytes").toString().toLongLong();
            }
            m_state = state;
            m_count = count;
            return helperReply({{"stop",m_stop}});
        }
        return invalid();
    }

private:
    bool helperAlive()
    {
        if (!m_helper) return false;
        if (WaitForSingleObject(m_helper, 0) == WAIT_TIMEOUT) return true;
        CloseHandle(m_helper);
        m_helper = nullptr;
        if (m_filteredReply)
            finishExport(LocalToolServer::error("disconnected", QStringLiteral("抓包窗口已退出。")));
        m_restoreRequested = false;
        if (active()) m_state = "disconnected";
        return false;
    }
    void finishExport(const QJsonObject &result)
    {
        auto reply = m_filteredReply;
        m_filteredReply = {};
        m_exportTicket.clear();
        m_exportSent = false;
        reply(result);
    }
    QJsonObject helperReply(QJsonObject data)
    {
        // Only available/progress replies to the verified helper carry a ticket.
        if (m_filteredReply && !m_exportSent) {
            data["exportFiltered"] = m_exportTicket;
            m_exportSent = true;
        }
        if (m_restoreRequested) {
            data["restore"] = true;
            m_restoreRequested = false;
        }
        return LocalToolServer::success(data);
    }
    static quint64 creationTime(int pid)
    {
        HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, DWORD(pid));
        if (!process) return 0;
        FILETIME creation{}, exit{}, kernel{}, user{};
        const bool ok = GetProcessTimes(process,&creation,&exit,&kernel,&user);
        CloseHandle(process);
        return ok ? (quint64(creation.dwHighDateTime)<<32) | creation.dwLowDateTime : 0;
    }
    static QString folder()
    {
        const QString base = QStandardPaths::isTestModeEnabled()
            ? QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) : qEnvironmentVariable("LOCALAPPDATA");
        if (base.isEmpty()) return {};
        const QDir dir(QDir(base).filePath("LemonCapture/History"));
        if (!dir.exists() || QFileInfo(dir.absolutePath()).isSymLink() || QFileInfo(QDir(base).filePath("LemonCapture")).isSymLink()) return {};
        return dir.absolutePath();
    }
    QJsonObject snapshot() const
    {
        using Server = LocalToolServer;
        const auto fail = [] { return Server::error("snapshot_pending",QStringLiteral("快照暂不可用，请稍后重试或等待最终导出。")); };
        const QString path=folder();
        if (path.isEmpty() || m_length<0) return fail();
        const QString input=QDir(path).filePath("ai-"+m_id+".json.tmp");
        const QString output=QDir(path).filePath("live-"+m_id+".json");
        if (QFileInfo(input).isSymLink() || QFileInfo(output).isSymLink()) return fail();
        QFile source(input);
        QSaveFile dest(output);
        if (!source.open(QIODevice::ReadOnly) || source.size()<m_length || !dest.open(QIODevice::WriteOnly)) return fail();
        // Use only the prefix which the writer flushed after a complete record.
        for (qint64 left=m_length;left>0;) {
            const auto chunk = source.read(qMin<qint64>(left,262144));
            if (chunk.isEmpty() || dest.write(chunk)!=chunk.size()) return fail();
            left -= chunk.size();
        }
        const QByteArray end=m_length ? "]" : "[]";
        if (dest.write(end)!=end.size() || !dest.commit()) return fail();
        return Server::success({{"id",m_id},{"source","live"},{"count",m_count},{"file",QDir::toNativeSeparators(output)}});
    }
    static bool validId(const QString &id)
    {
        return QRegularExpression("^[0-9a-f]{32}$").match(id).hasMatch() && id.size()==32;
    }
    static QJsonArray history(bool clean)
    {
        QJsonArray list;
        const auto path=folder();
        if (path.isEmpty()) return list;
        const QDir dir(path);
        const QRegularExpression pattern("^(manual|ai|live)-([0-9a-f]{32})\\.json$");
        const auto cutoff = QDateTime::currentDateTimeUtc().addDays(-7);
        for (const auto &file : dir.entryInfoList({"*.json"},QDir::Files|QDir::NoSymLinks,QDir::Time)) {
            const auto match = pattern.match(file.fileName());
            if (!match.hasMatch()) continue;
            if (file.lastModified().toUTC() <= cutoff) {
                if (clean) QFile::remove(file.absoluteFilePath());
                continue;
            }
            if (match.captured(1)=="live") continue;
            if (list.size() < 1000) list.append(QJsonObject{{"id",match.captured(2)},{"source",match.captured(1)},
                {"time",file.lastModified().toUTC().toString(Qt::ISODate)},{"file",QDir::toNativeSeparators(file.absoluteFilePath())}});
        }
        return list;
    }
    bool active() const
    {
        return m_state=="opening" || m_state=="starting" || m_state=="running" || m_state=="saving";
    }
    QJsonObject status() const
    {
        return {{"id",m_id},{"state",m_state},{"pid",m_pid},{"count",m_count},
            {"stopRequested",m_stop},{"birth",QString::number(m_birth)}};
    }
    QWidget *m_owner;
    QString m_id, m_state = "idle";
    HANDLE m_helper=nullptr;
    int m_pid=0, m_count=0;
    bool m_stop=false;
    bool m_launching=false;
    bool m_restoreRequested=false;
    LocalToolServer::Reply m_filteredReply;
    QString m_exportTicket;
    bool m_exportSent=false;
    quint64 m_birth=0;
    qint64 m_length=0;
};
