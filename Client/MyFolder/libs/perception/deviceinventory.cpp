#include "deviceinventory.h"
#include "scopedscanner.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QProcess>
#include <QRegularExpression>
#include <QList>
#include <QSettings>
#include <QStorageInfo>
#include <QSysInfo>
#include <QThread>
#include <QTimeZone>
#include <QUuid>
#include <QtConcurrentRun>
#include <algorithm>
#include <stdexcept>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace {
constexpr int MaxRecords = 2000;
constexpr int MaxInventoryBytes = 384 * 1024;
constexpr int MaxCommandBytes = 2 * 1024 * 1024;
#ifdef Q_OS_WIN
QString expandWindowsPath(QString path) {
    path = path.trimmed();
    if (path.startsWith('"') && path.endsWith('"')) path = path.mid(1, path.size() - 2);
    if (path.contains('%') && path.size() <= 4096) {
        const auto native = path.toStdWString();
        wchar_t output[4096];
        const auto size = ExpandEnvironmentStringsW(native.c_str(), output, 4096);
        if (size && size <= 4096) path = QString::fromWCharArray(output, int(size) - 1);
    }
    return QDir::fromNativeSeparators(path);
}
QString windowsAppKey(QString name) {
    name = name.normalized(QString::NormalizationForm_KC).toCaseFolded().trimmed();
    name.remove(QRegularExpression(R"(\s+\(?\s*(?:x64|x86|arm64|\d+-bit)\s*\)?$)"));
    name.remove(QRegularExpression(R"(\s+v?\d+(?:\.\d+)+(?:[-+][\w.]+)?$)"));
    return name.remove(QRegularExpression(R"([^\p{L}\p{N}]+)"));
}
QString localWindowsEntry(const QString &raw, bool requireApp = false) {
    const auto path = expandWindowsPath(raw);
    if (path.size() < 4 || path.size() > 2048 || path[1] != ':' || path[2] != '/' || path.mid(2).contains(':')) return {};
    const auto drive = QDir::toNativeSeparators(path.left(3));
    if (GetDriveTypeW(reinterpret_cast<LPCWSTR>(drive.utf16())) != DRIVE_FIXED) return {};
    const QFileInfo info(path);
    const auto suffix = info.suffix().toLower();
    if ((suffix != "exe" && (requireApp || suffix != "dll")) || ScopedScanner::isLinkedPath(path) || !info.isFile()) return {};
    const auto canonical = QDir::fromNativeSeparators(info.canonicalFilePath());
    const auto systemRoot = QDir::cleanPath(QDir::fromNativeSeparators(qEnvironmentVariable("SystemRoot")));
    if (requireApp && !systemRoot.isEmpty() && canonical.startsWith(systemRoot + '/', Qt::CaseInsensitive)) return {};
    static const QRegularExpression auxiliary(R"(^(?:unins\d*|uninstall|setup|update|installer|launcher|explorer|msiexec|shell32)$)",
        QRegularExpression::CaseInsensitiveOption);
    if (auxiliary.match(info.completeBaseName()).hasMatch()) return {};
    return canonical;
}
using EntryHints = QHash<QString, QStringList>;
void addHint(EntryHints &hints, const QString &app, const QString &target) {
    const auto key = windowsAppKey(app);
    if (key.size() < 2 || target.isEmpty()) return;
    auto &paths = hints[key];
    for (const auto &path : paths) if (path.compare(target, Qt::CaseInsensitive) == 0) return;
    if (paths.size() < 2) paths.append(target);
}
EntryHints windowsAppHints(const std::shared_ptr<std::atomic_bool> &cancelled) {
    EntryHints hints;
    for (const auto &hive : {QString("HKEY_LOCAL_MACHINE"), QString("HKEY_CURRENT_USER")}) {
        for (const auto view : {QSettings::Registry64Format, QSettings::Registry32Format}) {
            QSettings keys(hive + "\\Software\\Microsoft\\Windows\\CurrentVersion\\App Paths", view);
            keys.setFallbacksEnabled(false);
            int limit = 512;
            for (const auto &key : keys.childGroups()) {
                if (cancelled->load() || --limit < 0) break;
                addHint(hints, QFileInfo(key).completeBaseName(), localWindowsEntry(keys.value(key + "/Default").toString(), true));
            }
        }
    }
    for (const auto &base : {qEnvironmentVariable("APPDATA"), qEnvironmentVariable("ProgramData")}) {
        if (base.isEmpty() || cancelled->load()) continue;
        const auto menu = QDir(base).filePath("Microsoft/Windows/Start Menu/Programs");
        if (ScopedScanner::isLinkedPath(menu)) continue;
        QDirIterator links(menu, {"*.lnk"}, QDir::Files | QDir::System, QDirIterator::Subdirectories);
        int limit = 2048;
        while (!cancelled->load() && --limit >= 0 && links.hasNext()) {
            const QFileInfo link(links.next());
            if (ScopedScanner::isLinkedPath(link.absolutePath())) continue;
            addHint(hints, link.completeBaseName(), localWindowsEntry(link.symLinkTarget(), true));
        }
    }
    return hints;
}
#endif
QString stamp() { return QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs); }
QString clipped(const QString &text, int count = 512) { return text.trimmed().left(count); }
bool appendRecord(QJsonArray &rows, QJsonObject row, int &bytes)
{
    const int size = QJsonDocument(row).toJson(QJsonDocument::Compact).size() + 1;
    if (rows.size() >= MaxRecords || size > MaxInventoryBytes - bytes) return false;
    bytes += size;
    rows.append(row);
    return true;
}
QJsonObject record(const QString &name, const QString &version, const QString &publisher,
                   const QString &path, const QString &source, const QString &sourceKey,
                   const QString &architecture = {})
{
    const QByteArray identity = QJsonDocument(QJsonArray{source, sourceKey, version}).toJson(QJsonDocument::Compact);
    return {{"softwareId", QString::fromLatin1(QCryptographicHash::hash(identity, QCryptographicHash::Sha256).toHex())},
            {"name", clipped(name)}, {"version", clipped(version, 128)},
            {"publisher", clipped(publisher)}, {"installLocation", clipped(path, 1024)},
            {"architecture", clipped(architecture, 32)}, {"source", source},
            {"sourceKey", clipped(sourceKey, 1024)}, {"discoveryState", "REGISTERED"},
            {"availability", "UNKNOWN"}};
}
}

DeviceInventory::DeviceInventory(QObject *parent) : QObject(parent)
{
    connect(&m_watcher, &QFutureWatcher<QJsonObject>::finished, this, [this] {
        if (m_runningGeneration != m_generation) {
            m_state = "IDLE";
            emit statusChanged(status());
            return;
        }
        try {
            const auto result = m_watcher.result();
            if (m_cancel->load()) m_state = "CANCELLED";
            else {
                m_snapshot = result;
                m_state = result.value("collection").toObject().value("status").toString("PARTIAL");
            }
        } catch (const std::exception &) {
            m_state = "FAILED";
            m_error = tr("采集异常；没有替换上一次结果");
        } catch (...) {
            m_state = "FAILED";
            m_error = tr("未知采集异常；没有替换上一次结果");
        }
        emit statusChanged(status());
    });
}
DeviceInventory::~DeviceInventory()
{
    if (m_cancel) m_cancel->store(true);
    m_watcher.waitForFinished();
}
bool DeviceInventory::refresh()
{
    if (m_state == "COLLECTING" || m_state == "CANCELLING") return false;
    m_error.clear();
    m_jobId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    m_state = "COLLECTING";
    m_runningGeneration = m_generation;
    m_cancel = std::make_shared<std::atomic_bool>(false);
    const auto cancelFlag = m_cancel;
    m_watcher.setFuture(QtConcurrent::run([cancelFlag] { return collect(cancelFlag); }));
    emit statusChanged(status());
    return true;
}
void DeviceInventory::adoptSnapshot(const QJsonObject &snapshot)
{
    if (m_state == "COLLECTING" || m_state == "CANCELLING") return;
    const auto state = snapshot.value("collection").toObject().value("status").toString();
    if (state != "READY" && state != "PARTIAL") return;
    if (m_snapshot.value("collectedAt").toString() > snapshot.value("collectedAt").toString()) return;
    m_snapshot = snapshot; m_state = state; m_error.clear(); m_jobId.clear();
    emit statusChanged(status());
}
void DeviceInventory::cancel()
{
    if (m_state != "COLLECTING") return;
    m_cancel->store(true);
    m_state = "CANCELLING";
    emit statusChanged(status());
}
void DeviceInventory::clear()
{
    ++m_generation;
    if (m_cancel) m_cancel->store(true);
    m_snapshot = {};
    m_error.clear();
    m_jobId.clear();
    m_state = m_state == "COLLECTING" || m_state == "CANCELLING" ? "CANCELLING" : "IDLE";
    emit statusChanged(status());
}
QJsonObject DeviceInventory::status() const
{
    return {{"state", m_state}, {"busy", m_state == "COLLECTING" || m_state == "CANCELLING"},
            {"jobId", m_jobId}, {"lastError", m_error}, {"snapshot", m_snapshot}};
}
QJsonArray DeviceInventory::parsePackageList(const QByteArray &output, const QString &source,
                                            bool *truncated)
{
    QJsonArray rows;
    int bytes = 0;
    if (truncated) *truncated = false;
    for (const QByteArray &line : output.split('\n')) {
        const auto parts = line.split('\t');
        const bool debian = source == "dpkg";
        const int offset = debian ? 1 : 0;
        if (parts.size() != offset + 3 || (debian && !parts[0].startsWith("ii"))) continue;
        const auto name = QString::fromUtf8(parts[offset]).trimmed();
        if (name.isEmpty()) continue;
        auto row = record(name, QString::fromUtf8(parts[offset + 1]), {}, {}, source,
                          name + ":" + QString::fromUtf8(parts[offset + 2]).trimmed(),
                          QString::fromUtf8(parts[offset + 2]));
        if (!appendRecord(rows, row, bytes)) {
            if (truncated) *truncated = true;
            break;
        }
    }
    return rows;
}
QJsonObject DeviceInventory::collect(const std::shared_ptr<std::atomic_bool> &cancelled)
{
    QElapsedTimer elapsed;
    elapsed.start();
    const auto started = stamp();
    QJsonObject system{{"hostName", QSysInfo::machineHostName()}, {"osName", QSysInfo::prettyProductName()},
                       {"kernelType", QSysInfo::kernelType()}, {"kernelVersion", QSysInfo::kernelVersion()},
                       {"architecture", QSysInfo::currentCpuArchitecture()},
                       {"logicalCpuCount", QThread::idealThreadCount()},
                       {"timeZone", QString::fromUtf8(QTimeZone::systemTimeZoneId())}};
    QJsonArray volumes, software, sources, issues;
    bool truncated = false;
    auto issue = [&](const QString &source, const QString &code) {
        issues.append(QJsonObject{{"source", source}, {"code", code}});
    };
#ifdef Q_OS_WIN
    MEMORYSTATUSEX memory{};
    memory.dwLength = sizeof(memory);
    if (GlobalMemoryStatusEx(&memory)) system.insert("memoryTotalBytes", qint64(memory.ullTotalPhys));
    else issue("system.memory", "MEMORY_QUERY_FAILED");
    // Avoid probing remote, removable or optical media as part of this local snapshot.
    const DWORD drives = GetLogicalDrives();
    for (int i = 0; i < 26 && !cancelled->load(); ++i) {
        if (!(drives & (DWORD(1) << i))) continue;
        const QString path = QString(QChar('A' + i)) + ":/";
        const QString nativePath = QDir::toNativeSeparators(path);
        if (GetDriveTypeW(reinterpret_cast<LPCWSTR>(nativePath.utf16())) != DRIVE_FIXED) continue;
        QStorageInfo volume(path);
        if (!volume.isValid() || !volume.isReady()) continue;
        volumes.append(QJsonObject{{"path", path}, {"totalBytes", volume.bytesTotal()},
                                  {"availableBytes", volume.bytesAvailable()}, {"readOnly", volume.isReadOnly()}});
    }
    int recordBytes = 0;
    const auto appHints = windowsAppHints(cancelled);
    for (const auto &hive : {QString("HKEY_LOCAL_MACHINE"), QString("HKEY_CURRENT_USER")}) {
        for (const auto view : {QSettings::Registry64Format, QSettings::Registry32Format}) {
            if (cancelled->load()) break;
            const auto root = hive + "\\Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall";
            const auto source = hive + (view == QSettings::Registry64Format ? ":64" : ":32");
            QSettings registry(root, view);
            registry.setFallbacksEnabled(false);
            const auto groups = registry.childGroups();
            int scanned = 0;
            for (const auto &key : groups) {
                if (cancelled->load()) break;
                if (++scanned > 4096) { truncated = true; break; }
                registry.beginGroup(key);
                const auto name = registry.value("DisplayName").toString();
                if (!name.trimmed().isEmpty()) {
                    auto location = expandWindowsPath(registry.value("InstallLocation").toString());
                    QString entry;
                    {
                        auto icon = registry.value("DisplayIcon").toString().trimmed();
                        const auto comma = icon.lastIndexOf(',');
                        bool index = false;
                        if (comma >= 0) icon.mid(comma + 1).trimmed().toInt(&index);
                        if (index) icon.truncate(comma);
                        entry = localWindowsEntry(icon);
                    }
                    if (entry.isEmpty()) {
                        const auto alternatives = appHints.value(windowsAppKey(name));
                        if (alternatives.size() == 1) entry = alternatives.first();
                    }
                    auto row = record(name, registry.value("DisplayVersion").toString(),
                                      registry.value("Publisher").toString(),
                                      location,
                                      source, key);
                    if (!entry.isEmpty()) row.insert("entryPath", entry);
                    if (!appendRecord(software, row, recordBytes)) truncated = true;
                }
                registry.endGroup();
                if (truncated) break;
            }
            sources.append(QJsonObject{{"source", source}, {"recordsVisited", scanned},
                                       {"status", registry.status() == QSettings::NoError ? "OK" : "ERROR"}});
            if (registry.status() != QSettings::NoError) issue(source, "REGISTRY_READ_FAILED");
            if (truncated) break;
        }
        if (truncated || cancelled->load()) break;
    }
#elif defined(Q_OS_LINUX)
    QFile memory("/proc/meminfo");
    if (memory.open(QIODevice::ReadOnly)) {
        const auto lines = memory.read(64 * 1024).split('\n');
        for (const auto &line : lines) if (line.startsWith("MemTotal:")) {
            bool ok = false;
            const auto value = line.mid(9).simplified().split(' ').first().toLongLong(&ok);
            if (ok && value > 0) system.insert("memoryTotalBytes", value * 1024);
        }
    }
    if (!system.contains("memoryTotalBytes")) issue("system.memory", "MEMORY_QUERY_FAILED");
    const bool debian = QFileInfo::exists("/usr/bin/dpkg-query");
    const QString program = debian ? "/usr/bin/dpkg-query" :
        QFileInfo::exists("/usr/bin/rpm") ? "/usr/bin/rpm" : QString();
    if (program.isEmpty()) issue("packages", "PACKAGE_MANAGER_UNSUPPORTED");
    else if (!cancelled->load()) {
        QProcess process;
        process.setProgram(program);
        process.setArguments(debian ? QStringList{"-W", "-f=${db:Status-Abbrev}\t${binary:Package}\t${Version}\t${Architecture}\n"} :
                                      QStringList{"-qa", "--qf", "%{NAME}\t%{VERSION}-%{RELEASE}\t%{ARCH}\n"});
        process.start();
        QByteArray output;
        QElapsedTimer timer;
        timer.start();
        bool overflow = false;
        if (process.waitForStarted(1000)) {
            while (process.state() != QProcess::NotRunning && !cancelled->load() && timer.elapsed() < 8000) {
                process.waitForReadyRead(30);
                output += process.readAllStandardOutput();
                process.readAllStandardError();
                if (output.size() > MaxCommandBytes) { overflow = true; break; }
            }
            if (process.state() != QProcess::NotRunning) { process.kill(); process.waitForFinished(1000); }
            output += process.readAllStandardOutput();
            if (overflow || output.size() > MaxCommandBytes) issue("packages", "OUTPUT_LIMIT_EXCEEDED");
            else if (timer.elapsed() >= 8000) issue("packages", "PACKAGE_QUERY_TIMEOUT");
            else if (!cancelled->load() && process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0)
                software = parsePackageList(output, debian ? "dpkg" : "rpm", &truncated);
            else if (!cancelled->load()) issue("packages", "PACKAGE_QUERY_FAILED");
        } else issue("packages", "PACKAGE_QUERY_START_FAILED");
        sources.append(QJsonObject{{"source", debian ? "dpkg" : "rpm"}, {"status", issues.isEmpty() ? "OK" : "PARTIAL"}});
    }
    // Linux disk collection is postponed: a mounted network volume may block statfs.
#else
    issue("software", "PLATFORM_UNSUPPORTED");
#endif
    QList<QJsonObject> ordered;
    for (const auto &entry : software) ordered.append(entry.toObject());
    std::sort(ordered.begin(), ordered.end(), [](const QJsonObject &left, const QJsonObject &right) {
        return QString::compare(left.value("name").toString(), right.value("name").toString(), Qt::CaseInsensitive) < 0;
    });
    software = {};
    for (const auto &entry : ordered) software.append(entry);
    system.insert("volumes", volumes);
    const QString status = cancelled->load() ? "CANCELLED" : issues.isEmpty() && !truncated ? "READY" : "PARTIAL";
    return {{"schemaVersion", "1.0"}, {"reportId", QUuid::createUuid().toString(QUuid::WithoutBraces)},
            {"startedAt", started}, {"collectedAt", stamp()}, {"system", system},
            {"software", software}, {"collection", QJsonObject{{"status", status}, {"truncated", truncated},
            {"recordCount", software.size()}, {"durationMs", elapsed.elapsed()}, {"sources", sources},
            {"issues", issues}, {"scope", "REGISTERED_INSTALLATIONS"},
            {"userInstallationScope", "COLLECTOR_ACCOUNT"}, {"availabilityVerified", false}}}};
}
