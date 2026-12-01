#pragma once
#include <QJsonObject>
#include <functional>

class WecomBrowser;
namespace WecomData {
using Reply = std::function<void(const QJsonObject &)>;
QString validate(const QJsonObject &request);
// Ownership of the browser stays with the caller for the whole operation.
void run(WecomBrowser *browser, const QJsonObject &request, Reply reply);
}
