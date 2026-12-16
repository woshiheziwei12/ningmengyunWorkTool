#pragma once

#include <QJsonObject>
#include <functional>

namespace DiagnosticDownloads {
// Blocking operations. The desktop runs one job at a time off the GUI thread.
using Progress = std::function<void(int, int)>;
QJsonObject execute(const QJsonObject &request, Progress progress = {});
QJsonObject configure(const QString &origin, const QString &username, const QString &password);
QJsonObject settingsSummary();
bool forget();
}
