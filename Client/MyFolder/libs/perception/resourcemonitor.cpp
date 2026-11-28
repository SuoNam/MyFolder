#include "resourcemonitor.h"
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QHostAddress>
#include <QNetworkInterface>
#include <QRegularExpression>
#include <QStorageInfo>
#include <QtConcurrentRun>
#include <QtEndian>
#include <chrono>
#include <limits>
#ifdef Q_OS_WIN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <netioapi.h>
#endif

namespace {
qint64 monotonic() { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
QByteArray readBounded(const QString &path, qint64 limit) {
    QFile file(path); if (!file.open(QIODevice::ReadOnly)) return {};
    const auto bytes = file.read(limit + 1); return bytes.size() > limit ? QByteArray() : bytes;
}
QString interfaceType(QNetworkInterface::InterfaceType type) {
    switch (type) {
    case QNetworkInterface::Wifi: return "WIFI";
    case QNetworkInterface::Ethernet: return "ETHERNET";
    case QNetworkInterface::Loopback: return "LOOPBACK";
    case QNetworkInterface::Virtual: return "VIRTUAL";
    case QNetworkInterface::Ppp: return "PPP";
    default: return "UNKNOWN";
    }
}
QJsonObject unknownRate(const QString &reason) { return {{"value", QJsonValue::Null}, {"reason", reason}}; }
}

ResourceMonitor::ResourceMonitor(QObject *parent) : QObject(parent) {
    connect(&m_timer, &QTimer::timeout, this, &ResourceMonitor::sampleNow);
    connect(&m_watcher, &QFutureWatcher<ResourceSample>::finished, this, [this] {
        m_active = false;
        if (m_runningGeneration != m_generation) { if (m_enabled) sampleNow(); return; }
        try {
            auto sample = m_watcher.result();
            if (sample.volumesSampled) m_lastVolumeSampleMs = sample.monotonicMs;
            else if (m_previous) sample.volumes = m_previous->volumes;
            m_snapshot = derive(sample, m_previous);
            if (m_lastVolumeSampleMs > 0) m_snapshot.insert("volumeSampleAgeMs", sample.monotonicMs - m_lastVolumeSampleMs);
            m_previous = sample; m_error.clear();
        } catch (...) { m_error = tr("资源采样失败，保留上一份结果"); }
        emit statusChanged(status());
    });
}
ResourceMonitor::~ResourceMonitor() { m_timer.stop(); m_watcher.waitForFinished(); }
void ResourceMonitor::start(int intervalMs) {
    if (!m_enabled) { ++m_generation; m_previous.reset(); m_snapshot = {}; m_lastVolumeSampleMs = 0; }
    m_enabled = true; m_timer.start(qBound(1000, intervalMs, 60000)); sampleNow();
}
void ResourceMonitor::stop() {
    m_enabled = false; m_timer.stop(); ++m_generation; m_previous.reset(); m_snapshot = {}; m_error.clear();
    emit statusChanged(status());
}
void ResourceMonitor::sampleNow() {
    if (!m_enabled || m_active) return;
    m_active = true; m_runningGeneration = m_generation;
    const bool volumes = m_lastVolumeSampleMs == 0 || monotonic() - m_lastVolumeSampleMs >= 30000;
    m_watcher.setFuture(QtConcurrent::run([volumes] { return readNative(volumes); }));
}
QJsonObject ResourceMonitor::status() const {
    return {{"enabled", m_enabled}, {"busy", m_active}, {"intervalMs", m_timer.interval()}, {"lastError", m_error}, {"snapshot", m_snapshot}};
}
ResourceSample ResourceMonitor::readNative(bool includeVolumes) {
    ResourceSample sample;
    sample.sampledAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    sample.monotonicMs = monotonic();
    auto issue = [&](const QString &source, const QString &code) { sample.issues.append(QJsonObject{{"source", source}, {"code", code}}); };
    QMap<int, NetworkCounters> nativeCounters;
    QMap<int, QJsonObject> links;
#ifdef Q_OS_WIN
    FILETIME idle{}, kernel{}, user{};
    auto ticks = [](const FILETIME &time) { return (quint64(time.dwHighDateTime) << 32) | time.dwLowDateTime; };
    if (GetSystemTimes(&idle, &kernel, &user)) {
        sample.cpuAvailable = true; sample.cpuTotal = ticks(kernel) + ticks(user); sample.cpuIdle = ticks(idle);
    } else issue("cpu", "COUNTERS_UNAVAILABLE");
    MEMORYSTATUSEX memory{}; memory.dwLength = sizeof(memory);
    if (GlobalMemoryStatusEx(&memory)) sample.memory = {{"totalBytes", qint64(memory.ullTotalPhys)}, {"availableBytes", qint64(memory.ullAvailPhys)}, {"source", "GlobalMemoryStatusEx"}};
    else issue("memory", "MEMORY_UNAVAILABLE");
    PMIB_IF_TABLE2 table = nullptr;
    if (GetIfTable2(&table) == NO_ERROR && table) {
        for (ULONG i = 0; i < table->NumEntries; ++i) {
            const auto &row = table->Table[i];
            nativeCounters.insert(int(row.InterfaceIndex), {row.InOctets, row.OutOctets, true});
            links.insert(int(row.InterfaceIndex), {{"receiveLinkBitsPerSecond", row.ReceiveLinkSpeed > 0 ? QJsonValue(double(row.ReceiveLinkSpeed)) : QJsonValue(QJsonValue::Null)},
                {"sendLinkBitsPerSecond", row.TransmitLinkSpeed > 0 ? QJsonValue(double(row.TransmitLinkSpeed)) : QJsonValue(QJsonValue::Null)},
                {"tunnelReportedByDriver", row.TunnelType != TUNNEL_TYPE_NONE}, {"source", "GetIfTable2"}});
        }
        FreeMibTable(table);
    } else issue("network", "INTERFACE_COUNTERS_UNAVAILABLE");
    PMIB_IPFORWARD_TABLE2 routes = nullptr;
    if (GetIpForwardTable2(AF_UNSPEC, &routes) == NO_ERROR && routes) {
        for (ULONG i = 0; i < routes->NumEntries && sample.routes.size() < 64; ++i) {
            const auto &row = routes->Table[i];
            if (row.DestinationPrefix.PrefixLength != 0) continue;
            QHostAddress gateway; gateway.setAddress(reinterpret_cast<const sockaddr *>(&row.NextHop));
            sample.routes.append(QJsonObject{{"interfaceIndex", int(row.InterfaceIndex)}, {"gateway", gateway.toString()},
                {"routeMetric", int(row.Metric)}, {"family", row.DestinationPrefix.Prefix.si_family == AF_INET ? "IPv4" : "IPv6"}});
        }
        FreeMibTable(routes);
    } else issue("network.routes", "DEFAULT_ROUTES_UNAVAILABLE");
    if (includeVolumes) {
        sample.volumesSampled = true;
        const DWORD drives = GetLogicalDrives();
        for (int i = 0; i < 26; ++i) {
            if (!(drives & (DWORD(1) << i))) continue;
            const QString path = QString(QChar('A' + i)) + ":/", native = QDir::toNativeSeparators(path);
            if (GetDriveTypeW(reinterpret_cast<LPCWSTR>(native.utf16())) != DRIVE_FIXED) continue;
            QStorageInfo volume(path);
            if (volume.isReady() && volume.isValid()) sample.volumes.append(QJsonObject{{"path", path}, {"totalBytes", volume.bytesTotal()}, {"availableBytes", volume.bytesAvailable()}});
        }
    }
#elif defined(Q_OS_LINUX)
    const auto cpu = readBounded("/proc/stat", 256 * 1024).split('\n').value(0).simplified().split(' ');
    if (cpu.size() >= 9 && cpu[0] == "cpu") {
        bool valid = true;
        for (int i = 1; i <= 8; ++i) {
            bool ok = false; const auto value = cpu[i].toULongLong(&ok); valid = valid && ok;
            sample.cpuTotal += value; if (i == 4 || i == 5) sample.cpuIdle += value;
        }
        sample.cpuAvailable = valid;
    }
    if (!sample.cpuAvailable) issue("cpu", "COUNTERS_UNAVAILABLE");
    qint64 total = 0, available = -1;
    for (const auto &line : readBounded("/proc/meminfo", 64 * 1024).split('\n')) {
        const auto fields = line.simplified().split(' ');
        bool ok = false; const auto value = fields.value(1).toLongLong(&ok);
        if (ok && value >= 0 && value <= std::numeric_limits<qint64>::max() / 1024) {
            if (fields.value(0) == "MemTotal:") total = value * 1024;
            if (fields.value(0) == "MemAvailable:") available = value * 1024;
        }
    }
    if (total > 0) sample.memory = {{"totalBytes", total}, {"availableBytes", available >= 0 ? QJsonValue(available) : QJsonValue(QJsonValue::Null)}, {"source", "/proc/meminfo"}};
    else issue("memory", "MEMORY_UNAVAILABLE");
    QMap<QString, NetworkCounters> byName;
    for (const auto &line : readBounded("/proc/net/dev", 256 * 1024).split('\n')) {
        const int colon = line.indexOf(':'); if (colon < 0) continue;
        const auto fields = line.mid(colon + 1).simplified().split(' ');
        if (fields.size() < 16) continue;
        bool rxOk = false, txOk = false;
        const auto rx = fields[0].toULongLong(&rxOk), tx = fields[8].toULongLong(&txOk);
        byName.insert(QString::fromUtf8(line.left(colon).trimmed()), {rx, tx, rxOk && txOk});
    }
    for (const auto &iface : QNetworkInterface::allInterfaces()) nativeCounters.insert(iface.index(), byName.value(iface.name()));
    for (const auto &line : readBounded("/proc/net/route", 128 * 1024).split('\n')) {
        const auto fields = line.simplified().split(' ');
        if (fields.size() < 8 || fields[1] != "00000000" || fields[7] != "00000000") continue;
        bool gatewayOk = false, flagsOk = false;
        const quint32 gateway = fields[2].toUInt(&gatewayOk, 16), flags = fields[3].toUInt(&flagsOk, 16);
        if (!gatewayOk || !flagsOk || !(flags & 1)) continue;
        sample.routes.append(QJsonObject{{"interfaceIndex", QNetworkInterface::interfaceIndexFromName(QString::fromUtf8(fields[0]))},
            {"gateway", QHostAddress(qFromBigEndian(gateway)).toString()}, {"routeMetric", fields[6].toInt()}, {"family", "IPv4"}});
        if (sample.routes.size() >= 64) break;
    }
    // No arbitrary mounted network volumes are probed. The Linux baseline currently samples rootfs only.
    if (includeVolumes) {
        sample.volumesSampled = true; QStorageInfo volume("/");
        if (volume.isReady() && volume.isValid()) sample.volumes.append(QJsonObject{{"path", "/"}, {"totalBytes", volume.bytesTotal()}, {"availableBytes", volume.bytesAvailable()}});
    }
#else
    issue("platform", "NOT_SUPPORTED");
#endif
    const QRegularExpression tunnelName("(tun|tap|wireguard|tailscale|clash)", QRegularExpression::CaseInsensitiveOption);
    for (const auto &iface : QNetworkInterface::allInterfaces()) {
        if (sample.interfaces.size() >= 128) { issue("network", "INTERFACE_LIMIT"); break; }
        const auto key = QString::number(iface.index()) + ":" + iface.name();
        QJsonArray addresses;
        for (const auto &entry : iface.addressEntries()) {
            if (addresses.size() >= 16) break;
            addresses.append(QJsonObject{{"address", entry.ip().toString()}, {"prefixLength", entry.prefixLength()}});
        }
        auto link = links.value(iface.index());
#ifdef Q_OS_LINUX
        if (QRegularExpression("^[a-zA-Z0-9_.:-]{1,64}$").match(iface.name()).hasMatch()) {
            bool ok = false; const auto speed = readBounded("/sys/class/net/" + iface.name() + "/speed", 64).trimmed().toLongLong(&ok);
            if (ok && speed > 0 && speed < 100000000) link = {{"receiveLinkBitsPerSecond", double(speed) * 1000000}, {"sendLinkBitsPerSecond", double(speed) * 1000000}, {"source", "sysfs.speed"}};
        }
#endif
        sample.interfaces.append(QJsonObject{{"id", key}, {"index", iface.index()}, {"name", iface.humanReadableName().left(256)},
            {"type", interfaceType(iface.type())}, {"up", bool(iface.flags() & QNetworkInterface::IsUp)},
            {"running", bool(iface.flags() & QNetworkInterface::IsRunning)}, {"loopback", bool(iface.flags() & QNetworkInterface::IsLoopBack)},
            {"mtu", iface.maximumTransmissionUnit()}, {"addresses", addresses}, {"link", link},
            {"tunnelSuspectedFromName", tunnelName.match(iface.name() + " " + iface.humanReadableName()).hasMatch()}});
        sample.counters.insert(key, nativeCounters.value(iface.index()));
    }
    return sample;
}
QJsonObject ResourceMonitor::derive(const ResourceSample &current, const std::optional<ResourceSample> &previous) {
    const qint64 window = previous ? current.monotonicMs - previous->monotonicMs : 0;
    QJsonObject cpu = unknownRate(!current.cpuAvailable ? "UNAVAILABLE" : !previous ? "WARMUP" : "COUNTERS_RESET_OR_STALE");
    if (previous && current.cpuAvailable && previous->cpuAvailable && window > 0 && window <= 120000
            && current.cpuTotal > previous->cpuTotal && current.cpuIdle >= previous->cpuIdle) {
        const auto total = current.cpuTotal - previous->cpuTotal, idle = current.cpuIdle - previous->cpuIdle;
        if (idle <= total) cpu = {{"value", (1.0 - double(idle) / double(total)) * 100.0}, {"unit", "percent"}};
    }
    auto memory = current.memory;
    if (memory.value("totalBytes").toDouble() > 0 && memory.value("availableBytes").isDouble())
        memory.insert("usedPercent", qBound(0.0, 100.0 * (1 - memory.value("availableBytes").toDouble() / memory.value("totalBytes").toDouble()), 100.0));
    else memory.insert("usedPercent", QJsonValue::Null);
    QJsonArray interfaces;
    for (const auto &value : current.interfaces) {
        auto row = value.toObject(); const auto key = row.value("id").toString();
        const auto counters = current.counters.value(key);
        const bool hasPrevious = previous && previous->counters.contains(key);
        auto rx = unknownRate(!counters.available ? "UNAVAILABLE" : !hasPrevious ? "WARMUP" : "COUNTERS_RESET_OR_STALE"), tx = rx;
        if (previous && hasPrevious && counters.available && previous->counters.value(key).available
                && window > 0 && window <= 120000 && row.value("running").toBool()) {
            const auto old = previous->counters.value(key);
            if (counters.received >= old.received && counters.sent >= old.sent) {
                rx = {{"value", double(counters.received - old.received) * 1000 / window}, {"unit", "bytes/s"}};
                tx = {{"value", double(counters.sent - old.sent) * 1000 / window}, {"unit", "bytes/s"}};
            }
        }
        row.insert("receiveRate", rx); row.insert("sendRate", tx); interfaces.append(row);
    }
    return {{"schemaVersion", "1.0"}, {"sampledAt", current.sampledAt}, {"sampleWindowMs", window > 0 ? QJsonValue(window) : QJsonValue(QJsonValue::Null)},
        {"cpu", cpu}, {"memory", memory}, {"interfaces", interfaces}, {"defaultRouteCandidates", current.routes}, {"volumes", current.volumes},
        {"issues", current.issues}, {"gpu", QJsonObject{{"status", "NOT_SUPPORTED"}}}, {"diskIo", QJsonObject{{"status", "NOT_SUPPORTED"}}},
        {"notes", QJsonArray{"Interface traffic is not a speed test", "Link speed is not measured throughput", "Tunnel-name matching is only a hint", "Default route candidates do not identify every destination's selected route"}}};
}
