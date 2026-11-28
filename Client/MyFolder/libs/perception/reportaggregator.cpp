#include "reportaggregator.h"
#include <QJsonDocument>
#include <functional>

namespace {
constexpr qint64 CapabilityDescriptionTtlMs = 12LL * 60 * 60 * 1000;
QJsonObject module(QJsonObject data, const QString &at, qint64 ttlMs, const QDateTime &now, bool partial = false) {
    const auto time = QDateTime::fromString(at, Qt::ISODateWithMs);
    const auto age = time.isValid() ? time.msecsTo(now) : -1;
    const auto state = data.isEmpty() || !time.isValid() ? "UNKNOWN" : age < -60000 || age > ttlMs ? "STALE" : partial ? "PARTIAL" : "AVAILABLE";
    return {{"state", state}, {"observedAt", at}, {"ttlMs", ttlMs}, {"ageMs", age >= 0 ? QJsonValue(age) : QJsonValue(QJsonValue::Null)}, {"data", data}};
}
QJsonArray bounded(const QJsonArray &rows, int maxBytes, const std::function<QJsonObject(const QJsonObject &)> &sanitize, bool *truncated) {
    QJsonArray result; int bytes = 0;
    for (const auto &entry : rows) {
        const auto row = sanitize(entry.toObject());
        const auto size = maxBytes > 0 ? QJsonDocument(row).toJson(QJsonDocument::Compact).size() + 1 : 0;
        if (maxBytes > 0 && bytes + size > maxBytes) { *truncated = true; break; }
        bytes += size; result.append(row);
    }
    return result;
}
QJsonArray privateVolumes(const QJsonArray &volumes) {
    QJsonArray result;
    for (const auto &value : volumes) {
        auto row = value.toObject(); row.remove("path"); row.insert("volumeId", QString("local-volume-%1").arg(result.size() + 1)); result.append(row);
    }
    return result;
}
}
QJsonObject ReportAggregator::build(const QJsonObject &discovery, const QJsonArray &software,
                                    const QJsonObject &resources, const QJsonObject &capabilities,
                                    const QJsonObject &connection, const QJsonObject &privacy,
                                    const QDateTime &now, const QJsonObject &registeredInventory) {
    const auto metadata = discovery.value("metadata").toObject();
    const auto sample = resources.value("snapshot").toObject();
    const auto inventoryAt = registeredInventory.value("collectedAt").toString();
    const auto inventoryStatus = registeredInventory.value("collection").toObject().value("status").toString();
    const bool hasInventory = (inventoryStatus == "READY" || inventoryStatus == "PARTIAL")
        && QDateTime::fromString(inventoryAt, Qt::ISODateWithMs).isValid();
    const bool registeredOnly = metadata.isEmpty() && hasInventory;
    const auto catalogRows = registeredOnly ? registeredInventory.value("software").toArray() : software;
    const auto catalogAt = registeredOnly ? inventoryAt : metadata.value("collectedAt").toString();
    const auto catalogCount = registeredOnly ? catalogRows.size() : discovery.value("recordCount").toInt();
    const bool names = privacy.value("includeSoftwareNames").toBool(true), addresses = privacy.value("includeNetworkAddresses").toBool(false);
    bool softwareTruncated = false, networkTruncated = false;
    const auto availabilityBySoftware = capabilities.value("availabilityBySoftware").toObject();
    QJsonArray safeSoftware;
    if (names) safeSoftware = bounded(catalogRows, 0, [&availabilityBySoftware](const QJsonObject &row) {
        QJsonObject result;
        for (const auto &key : {"softwareId", "name", "version", "publisher", "architecture", "discoveryState", "presence", "availability", "lastSeenAt"})
            if (row.contains(key)) result.insert(key, row.value(key));
        const auto check = availabilityBySoftware.value(row.value("softwareId").toString()).toObject();
        if (row.value("presence").toString() == "MISSING") {
            result.insert("availability", "UNAVAILABLE");
        } else {
            for (const auto &key : {"availability", "availabilityReason", "checkedAt"})
                if (check.contains(key)) result.insert(key, check.value(key));
        }
        return result;
    }, &softwareTruncated);
    auto safeInterfaces = bounded(sample.value("interfaces").toArray(), 48 * 1024, [addresses](QJsonObject row) {
        if (!addresses) row.remove("addresses"); return row;
    }, &networkTruncated);
    QJsonArray routes;
    for (const auto &value : sample.value("defaultRouteCandidates").toArray()) {
        auto route = value.toObject(); if (!addresses) route.remove("gateway"); routes.append(route);
    }
    const auto at = sample.value("sampledAt").toString();
    auto capabilityData = capabilities.value("data").toObject();
    if (!names) capabilityData.remove("records");
    if (!capabilityData.isEmpty()) capabilityData.insert("namesShared", names);
    // Reporting runs every 15 seconds; tolerate multiple report cycles, not just sample cycles.
    const qint64 resourceTtl = qMax(60000, resources.value("intervalMs").toInt(5000) * 3);
    QJsonObject resourceData;
    for (const auto &key : {"cpu", "memory", "volumes", "volumeSampleAgeMs", "gpu", "diskIo", "sampleWindowMs", "issues"})
        if (sample.contains(key)) resourceData.insert(key, sample.value(key));
    if (resourceData.contains("volumes")) resourceData.insert("volumes", privateVolumes(resourceData.value("volumes").toArray()));
    auto systemData = metadata.value("system").toObject();
    auto systemAt = metadata.value("collectedAt").toString();
    const auto inventorySystem = registeredInventory.value("system").toObject();
    const auto previousSystemAt = QDateTime::fromString(systemAt, Qt::ISODateWithMs);
    const bool useInventorySystem = hasInventory && !inventorySystem.isEmpty()
        && (systemData.isEmpty() || !previousSystemAt.isValid()
            || QDateTime::fromString(inventoryAt, Qt::ISODateWithMs) > previousSystemAt);
    if (useInventorySystem) { systemData = inventorySystem; systemAt = inventoryAt; }
    if (systemData.contains("volumes")) systemData.insert("volumes", privateVolumes(systemData.value("volumes").toArray()));
    QJsonObject softwareData{{"revision", metadata.value("revision").toInteger()}, {"recordCount", catalogCount},
        {"records", safeSoftware}, {"namesShared", names}, {"truncated", softwareTruncated}, {"observedInSession", discovery.value("observedInSession").toBool()},
        {"registeredOnly", registeredOnly || metadata.value("scanSummary").toObject().value("status").toString() == "NOT_RUN"},
        {"scanSummary", QJsonObject{{"status", metadata.value("scanSummary").toObject().value("status")},
            {"truncated", metadata.value("scanSummary").toObject().value("truncated")}}}};
    QJsonObject networkData;
    if (!sample.isEmpty()) networkData = {{"interfaces", safeInterfaces}, {"defaultRouteCandidates", routes}, {"truncated", networkTruncated},
        {"interfaceCount", sample.value("interfaces").toArray().size()}, {"addressesShared", addresses},
        {"controlConnection", connection.value("state")}, {"activeInternetRoute", "UNKNOWN"}, {"proxyConfiguration", "UNKNOWN"}};
    const auto modules = QJsonObject{
        {"system", module(systemData, systemAt, 1800000, now, useInventorySystem && inventoryStatus == "PARTIAL")},
        {"software", module(metadata.isEmpty() && !registeredOnly ? QJsonObject() : softwareData, catalogAt, 1800000, now,
            softwareTruncated || (registeredOnly ? inventoryStatus == "PARTIAL" : discovery.value("state").toString() == "PARTIAL"))},
        {"resources", module(resourceData, at, resourceTtl, now, !sample.value("issues").toArray().isEmpty())},
        {"network", module(networkData, at, resourceTtl, now, networkTruncated)},
        {"capabilities", module(capabilityData, capabilities.value("observedAt").toString(), CapabilityDescriptionTtlMs, now, capabilityData.value("truncated").toBool())}};
    const auto summary = QStringLiteral("软件记录 %1 条（%2）；CPU %3，内存 %4；网络接口 %5 个。能力探索状态：%6。")
        .arg(catalogCount).arg(modules.value("software").toObject().value("state").toString())
        .arg(sample.value("cpu").toObject().value("value").isDouble() ? QString::number(sample.value("cpu").toObject().value("value").toDouble(), 'f', 1) + "%" : QStringLiteral("未知"))
        .arg(sample.value("memory").toObject().value("usedPercent").isDouble() ? QString::number(sample.value("memory").toObject().value("usedPercent").toDouble(), 'f', 1) + "%" : QStringLiteral("未知"))
        .arg(sample.value("interfaces").toArray().size()).arg(modules.value("capabilities").toObject().value("state").toString());
    return {{"schemaVersion", "1.0"}, {"generatedAt", now.toUTC().toString(Qt::ISODateWithMs)}, {"modules", modules},
        {"summary", summary}, {"privacy", QJsonObject{{"includeSoftwareNames", names}, {"includeNetworkAddresses", addresses},
            {"installationPathsShared", false}, {"fileContentsShared", false}}}};
}
