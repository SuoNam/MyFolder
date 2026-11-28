#pragma once
#include <QJsonObject>
#include <QJsonArray>
#include <QDateTime>

namespace ReportAggregator {
QJsonObject build(const QJsonObject &discovery, const QJsonArray &software,
                   const QJsonObject &resources, const QJsonObject &capabilities,
                   const QJsonObject &connection, const QJsonObject &privacy = {},
                   const QDateTime &now = QDateTime::currentDateTimeUtc(),
                   const QJsonObject &registeredInventory = {});
}
