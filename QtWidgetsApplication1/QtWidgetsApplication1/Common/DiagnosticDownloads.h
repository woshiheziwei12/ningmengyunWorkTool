#pragma once

#include <QJsonObject>
#include <functional>

namespace DiagnosticDownloads {
// One request may download several attachments serially. Allow the CLI to receive the server timeout.
constexpr int FileTimeoutMs = 60 * 60 * 1000;
constexpr int FileIdleTimeoutMs = 10 * 60 * 1000;
constexpr int RequestTimeoutMs = 6 * FileTimeoutMs;
constexpr int CliTimeoutMs = RequestTimeoutMs + 10000;

// Blocking operations. Report only the stage and counts, never file names or URLs.
using Progress = std::function<void(const QString &)>;
// Internal only. No caller-supplied URLs, local paths or cookies are accepted on the pipe.
using PersonalRequest = std::function<QJsonObject(const QJsonObject &)>;
QJsonObject execute(const QJsonObject &request, Progress progress = {}, PersonalRequest personal = {});
QJsonObject configure(const QString &origin, const QString &username, const QString &password);
QJsonObject settingsSummary();
bool forget();
}
