#include "updatemanager.h"

#include "serverconfig.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkRequest>
#include <QProcess>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QSysInfo>
#include <QUuid>
#include <QUrlQuery>
#include <QVersionNumber>
#include <QtConcurrent>

namespace {
constexpr auto kSettingsGroup = "updates";

bool isSha256(const QString &value)
{
    static const QRegularExpression pattern(QStringLiteral("^[0-9a-fA-F]{64}$"));
    return pattern.match(value).hasMatch();
}
}

UpdateManager::UpdateManager(QObject *parent)
    : QObject(parent), m_baseUrl(MyFolderServerConfig::baseUrl())
{
    QSettings settings;
    settings.beginGroup(kSettingsGroup);
    m_channel = settings.value("channel", "stable").toString();
    if (m_channel != "stable" && m_channel != "beta") m_channel = "stable";
    m_automaticCheck = settings.value("automaticCheck", true).toBool();
    m_automaticDownload = settings.value("automaticDownload", false).toBool();
    m_automaticInstall = settings.value("automaticInstall", false).toBool();
    if (!m_automaticDownload) m_automaticInstall = false;
    m_skippedVersion = settings.value("skippedVersion").toString();
    m_installationId = settings.value("installationId").toString();
    if (m_installationId.isEmpty()) {
        m_installationId = QUuid::createUuid().toString(QUuid::WithoutBraces);
        settings.setValue("installationId", m_installationId);
    }
    const QString lastInstallTarget = settings.value("lastInstallTarget").toString();
    const QString lastInstallSource = settings.value("lastInstallSource").toString();
    if (!lastInstallTarget.isEmpty()) {
        if (compareVersions(currentVersion(), lastInstallTarget) >= 0) {
            settings.remove("lastInstallTarget");
            settings.remove("lastInstallSource");
            QDir completedUpdates(updateDirectory());
            const QStringList staleFiles = completedUpdates.entryList(
                {QStringLiteral("*.part"), QStringLiteral("MyFolder-*-Setup.exe"),
                 QStringLiteral("myfolder-client_*_amd64.deb")}, QDir::Files);
            for (const QString &fileName : staleFiles) completedUpdates.remove(fileName);
            m_state = "upToDate";
            m_statusMessage = QStringLiteral("已从 %1 更新到 %2")
                                  .arg(lastInstallSource, currentVersion());
        } else {
            m_state = "error";
            m_statusMessage = QStringLiteral("上次更新到 %1 未完成，当前版本 %2 仍可继续使用")
                                  .arg(lastInstallTarget, currentVersion());
        }
    }
    settings.endGroup();

    m_periodicTimer.setInterval(6 * 60 * 60 * 1000);
    m_periodicTimer.setSingleShot(false);
    connect(&m_periodicTimer, &QTimer::timeout, this, [this]() {
        if (m_automaticCheck) checkForUpdates(false);
    });
}

QString UpdateManager::currentVersion() const
{
    return QCoreApplication::applicationVersion();
}

void UpdateManager::setBaseUrl(const QString &value)
{
    QString normalized = value.trimmed();
    while (normalized.endsWith('/')) normalized.chop(1);
    if (normalized == m_baseUrl) return;
    m_baseUrl = normalized;
    emit baseUrlChanged();
}

void UpdateManager::setChannel(const QString &value)
{
    QString normalized = value.trimmed().toLower();
    if (normalized != "stable" && normalized != "beta") return;
    if (normalized == m_channel) return;
    m_channel = normalized;
    m_skippedVersion.clear();
    savePreferences();
    emit preferencesChanged();
}

void UpdateManager::setAutomaticCheck(bool value)
{
    if (m_automaticCheck == value) return;
    m_automaticCheck = value;
    if (value && m_startedAutomaticChecks) m_periodicTimer.start();
    else if (!value) m_periodicTimer.stop();
    savePreferences();
    emit preferencesChanged();
}

void UpdateManager::setAutomaticDownload(bool value)
{
    if (m_automaticDownload == value) return;
    m_automaticDownload = value;
    if (!value) m_automaticInstall = false;
    savePreferences();
    emit preferencesChanged();
}

void UpdateManager::setAutomaticInstall(bool value)
{
    if (value && !m_automaticDownload) return;
    if (m_automaticInstall == value) return;
    m_automaticInstall = value;
    savePreferences();
    emit preferencesChanged();
}

bool UpdateManager::canDownload() const
{
    const QUrl url(m_downloadUrl);
    return m_updateAvailable && url.isValid() && url.scheme().compare("https", Qt::CaseInsensitive) == 0
           && m_expectedSize > 0 && isSha256(m_expectedSha256);
}

void UpdateManager::startAutomaticChecks()
{
    if (m_startedAutomaticChecks) return;
    m_startedAutomaticChecks = true;
    if (!m_automaticCheck) return;
    m_periodicTimer.start();
    QTimer::singleShot(12000, this, [this]() {
        if (m_automaticCheck && !m_checkReply) checkForUpdates(false);
    });
}

void UpdateManager::checkForUpdates(bool manual)
{
    if (m_checkReply || m_downloadReply) return;
    m_manualCheck = manual;
    setState("checking", QStringLiteral("正在检查更新…"));

    QUrl url(m_baseUrl + "/api/v1/updates/desktop");
    QUrlQuery query;
    query.addQueryItem("platform", platformName());
    query.addQueryItem("arch", QSysInfo::currentCpuArchitecture());
    query.addQueryItem("channel", m_channel);
    query.addQueryItem("currentVersion", currentVersion());
    query.addQueryItem("protocolVersion", QStringLiteral("1"));
    query.addQueryItem("installationId", m_installationId);
    url.setQuery(query);

    QNetworkRequest request(url);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setHeader(QNetworkRequest::UserAgentHeader,
                      QStringLiteral("MyFolder/%1 (%2; %3)")
                          .arg(currentVersion(), platformName(), QSysInfo::currentCpuArchitecture()));
    m_checkReply = m_network.get(request);
    connect(m_checkReply, &QNetworkReply::finished, this, [this]() {
        QNetworkReply *reply = m_checkReply;
        m_checkReply = nullptr;
        const QByteArray payload = reply->readAll();
        if (reply->error() != QNetworkReply::NoError) {
            m_manualCheck = false;
            setState("error", QStringLiteral("检查更新失败：%1").arg(reply->errorString()));
        } else {
            applyManifest(payload);
        }
        reply->deleteLater();
    });
}

void UpdateManager::applyManifest(const QByteArray &payload)
{
    const bool manualCheck = m_manualCheck;
    m_manualCheck = false;
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(payload, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        setState("error", QStringLiteral("更新清单格式无效"));
        return;
    }
    const QJsonObject object = document.object();
    m_latestVersion = object.value("latestVersion").toString();
    m_releaseNotes = object.value("releaseNotes").toString();
    m_downloadUrl = object.value("downloadUrl").toString();
    m_fileName = QFileInfo(object.value("fileName").toString()).fileName();
    if (!m_fileName.isEmpty()) {
        const QDir directory(updateDirectory());
        m_partialFilePath = directory.filePath(m_fileName + ".part");
        m_downloadedFilePath = directory.filePath(m_fileName);
    }
    m_expectedSize = static_cast<qint64>(object.value("size").toDouble());
    m_expectedSha256 = object.value("sha256").toString().trimmed().toLower();
    m_signatureUrl = object.value("signatureUrl").toString();
    m_mandatory = object.value("mandatory").toBool(false);
    const bool withdrawn = object.value("withdrawn").toBool(false);
    const bool rolloutEligible = object.value("rolloutEligible").toBool(true);
    m_updateAvailable = object.value("updateAvailable").toBool(false)
                        && compareVersions(currentVersion(), m_latestVersion) < 0;
    if (!m_mandatory && m_latestVersion == m_skippedVersion) m_updateAvailable = false;
    emit manifestChanged();

    if (withdrawn) {
        QFile::remove(m_partialFilePath);
        QFile::remove(m_downloadedFilePath);
        m_updateAvailable = false;
        emit manifestChanged();
        setState("withdrawn", QStringLiteral("版本 %1 已由发布方撤回").arg(m_latestVersion));
        return;
    }

    if (!m_updateAvailable) {
        setState("upToDate", !rolloutEligible
                 ? QStringLiteral("版本 %1 正在分批发布，暂未覆盖此设备").arg(m_latestVersion)
                 : manualCheck ? QStringLiteral("当前已是最新版本") : QString());
        return;
    }
    if (!canDownload()) {
        setState("available", QStringLiteral("发现 %1，但发布文件尚未完成安全校验配置").arg(m_latestVersion));
        return;
    }
    setState("available", m_mandatory
              ? QStringLiteral("发现必须安装的安全更新 %1").arg(m_latestVersion)
              : QStringLiteral("发现新版本 %1").arg(m_latestVersion));
    if (m_automaticDownload || m_mandatory) downloadUpdate();
}

void UpdateManager::downloadUpdate()
{
    if (m_downloadReply || !canDownload()) return;
    QDir directory(updateDirectory());
    if (!directory.mkpath(".")) {
        setState("error", QStringLiteral("无法创建更新下载目录"));
        return;
    }
    if (m_fileName.isEmpty()) m_fileName = QStringLiteral("MyFolder-update-%1").arg(m_latestVersion);
    m_partialFilePath = directory.filePath(m_fileName + ".part");
    m_downloadedFilePath = directory.filePath(m_fileName);
    if (QFileInfo(m_downloadedFilePath).size() == m_expectedSize) {
        QFile::remove(m_partialFilePath);
        if (QFile::rename(m_downloadedFilePath, m_partialFilePath)) {
            setState("verifying", QStringLiteral("正在校验已下载的更新文件…"));
            verifyDownloadedFile();
            return;
        }
    } else {
        QFile::remove(m_downloadedFilePath);
    }
    const qint64 resumeOffset = QFileInfo(m_partialFilePath).exists()
        ? QFileInfo(m_partialFilePath).size() : 0;
    if (resumeOffset == m_expectedSize) {
        setState("verifying", QStringLiteral("正在校验已下载的更新文件…"));
        verifyDownloadedFile();
        return;
    }
    const qint64 validOffset = resumeOffset > 0 && resumeOffset < m_expectedSize ? resumeOffset : 0;
    QStorageInfo storage(directory.absolutePath());
    const qint64 required = qMax<qint64>(0, m_expectedSize - validOffset) + 64LL * 1024 * 1024;
    if (storage.isValid() && storage.isReady() && storage.bytesAvailable() < required) {
        setState("error", QStringLiteral("磁盘空间不足，至少还需要 %1 MB")
                 .arg((required - storage.bytesAvailable() + 1024 * 1024 - 1) / (1024 * 1024)));
        return;
    }
    beginDownload(validOffset);
}

void UpdateManager::beginDownload(qint64 resumeOffset)
{
    if (resumeOffset == 0) QFile::remove(m_partialFilePath);
    m_downloadFile.setFileName(m_partialFilePath);
    if (!m_downloadFile.open(resumeOffset > 0 ? QIODevice::WriteOnly | QIODevice::Append
                                               : QIODevice::WriteOnly | QIODevice::Truncate)) {
        setState("error", QStringLiteral("无法写入更新文件：%1").arg(m_downloadFile.errorString()));
        return;
    }
    m_resumeOffset = resumeOffset;
    m_pausing = false;
    m_cancelling = false;
    resetProgress();
    m_bytesReceived = resumeOffset;
    m_totalBytes = m_expectedSize;
    m_progress = m_expectedSize > 0 ? static_cast<double>(resumeOffset) / m_expectedSize : 0;
    m_speedTimer.restart();
    emit progressChanged();

    QNetworkRequest request{QUrl(m_downloadUrl)};
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("MyFolder-Updater/%1").arg(currentVersion()));
    if (resumeOffset > 0) request.setRawHeader("Range", QByteArray("bytes=") + QByteArray::number(resumeOffset) + '-');
    m_downloadReply = m_network.get(request);
    setState("downloading", resumeOffset > 0 ? QStringLiteral("正在继续下载更新…") : QStringLiteral("正在下载更新…"));

    connect(m_downloadReply, &QNetworkReply::metaDataChanged, this, [this]() {
        if (!m_downloadReply || m_resumeOffset == 0) return;
        const int status = m_downloadReply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status != 206) {
            m_downloadFile.close();
            m_downloadFile.open(QIODevice::WriteOnly | QIODevice::Truncate);
            m_resumeOffset = 0;
        }
    });
    connect(m_downloadReply, &QIODevice::readyRead, this, [this]() {
        if (!m_downloadReply || !m_downloadFile.isOpen()) return;
        const QByteArray chunk = m_downloadReply->readAll();
        if (m_downloadFile.write(chunk) != chunk.size()) {
            setState("error", QStringLiteral("写入更新文件失败"));
            m_downloadReply->abort();
        }
    });
    connect(m_downloadReply, &QNetworkReply::downloadProgress, this,
            [this](qint64 received, qint64 total) {
        m_bytesReceived = m_resumeOffset + received;
        m_totalBytes = m_expectedSize > 0 ? m_expectedSize : (total > 0 ? m_resumeOffset + total : 0);
        m_progress = m_totalBytes > 0 ? qBound(0.0, static_cast<double>(m_bytesReceived) / m_totalBytes, 1.0) : 0;
        const qint64 elapsed = m_speedTimer.elapsed();
        if (elapsed > 250) m_bytesPerSecond = qMax<qint64>(0, (m_bytesReceived - m_resumeOffset) * 1000 / elapsed);
        emit progressChanged();
    });
    connect(m_downloadReply, &QNetworkReply::finished, this, [this]() {
        QNetworkReply *reply = m_downloadReply;
        m_downloadReply = nullptr;
        finishDownload(reply);
    });
}

void UpdateManager::finishDownload(QNetworkReply *reply)
{
    if (m_downloadFile.isOpen()) {
        const QByteArray remaining = reply->readAll();
        if (!remaining.isEmpty()) m_downloadFile.write(remaining);
        m_downloadFile.flush();
        m_downloadFile.close();
    }
    if (m_cancelling) {
        QFile::remove(m_partialFilePath);
        resetProgress();
        setState("available", QStringLiteral("更新下载已取消"));
    } else if (m_pausing) {
        setState("paused", QStringLiteral("更新下载已暂停"));
    } else if (reply->error() != QNetworkReply::NoError) {
        setState("error", QStringLiteral("更新下载失败：%1").arg(reply->errorString()));
    } else {
        setState("verifying", QStringLiteral("正在校验更新文件…"));
        verifyDownloadedFile();
    }
    reply->deleteLater();
}

void UpdateManager::verifyDownloadedFile()
{
    const QString path = m_partialFilePath;
    const QString expectedHash = m_expectedSha256;
    const qint64 expectedSize = m_expectedSize;
    auto *watcher = new QFutureWatcher<QPair<qint64, QByteArray>>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, path, expectedHash, expectedSize]() {
        const auto result = watcher->result();
        watcher->deleteLater();
        if (result.first != expectedSize || QString::fromLatin1(result.second).compare(expectedHash, Qt::CaseInsensitive) != 0) {
            QFile::remove(path);
            setState("error", result.first != expectedSize
                     ? QStringLiteral("更新文件大小不匹配，已删除损坏文件")
                     : QStringLiteral("更新文件 SHA-256 校验失败，已删除损坏文件"));
            return;
        }
        QFile::remove(m_downloadedFilePath);
        if (!QFile::rename(path, m_downloadedFilePath)) {
            setState("error", QStringLiteral("无法保存已校验的更新文件"));
            return;
        }
        m_progress = 1;
        m_bytesReceived = result.first;
        m_totalBytes = result.first;
        m_bytesPerSecond = 0;
        emit progressChanged();
        setState("ready", QStringLiteral("版本 %1 已下载并通过 SHA-256 校验").arg(m_latestVersion));
        if (m_automaticInstall) installUpdate();
    });
    watcher->setFuture(QtConcurrent::run([path]() {
        return qMakePair(QFileInfo(path).size(), calculateSha256(path));
    }));
}

void UpdateManager::pauseDownload()
{
    if (!m_downloadReply) return;
    m_pausing = true;
    m_downloadReply->abort();
}

void UpdateManager::cancelDownload()
{
    if (m_downloadReply) {
        m_cancelling = true;
        m_downloadReply->abort();
        return;
    }
    QFile::remove(m_partialFilePath);
    resetProgress();
    setState(m_updateAvailable ? "available" : "idle", QStringLiteral("更新下载已取消"));
}

void UpdateManager::installUpdate()
{
    if (m_state != "ready" || !QFileInfo::exists(m_downloadedFilePath)) return;
    {
        QSettings settings;
        settings.beginGroup(kSettingsGroup);
        settings.setValue("lastInstallSource", currentVersion());
        settings.setValue("lastInstallTarget", m_latestVersion);
        settings.endGroup();
        settings.sync();
    }
    bool started = false;
#ifdef Q_OS_WIN
    started = QProcess::startDetached(m_downloadedFilePath,
        {QStringLiteral("/SP-"), QStringLiteral("/SILENT"), QStringLiteral("/CLOSEAPPLICATIONS"),
         QStringLiteral("/RESTARTAPPLICATIONS")});
#elif defined(Q_OS_LINUX)
    const QString pkexec = QStringLiteral("/usr/bin/pkexec");
    if (QFileInfo(pkexec).isExecutable()) {
        const QString script = QStringLiteral(
            "/usr/bin/pkexec /usr/bin/apt install -y -- \"$1\" && "
            "nohup /usr/bin/myfolder >/dev/null 2>&1 &");
        started = QProcess::startDetached(QStringLiteral("/bin/sh"),
            {QStringLiteral("-c"), script, QStringLiteral("myfolder-update"), m_downloadedFilePath});
    }
#endif
    if (!started) {
        QSettings settings;
        settings.beginGroup(kSettingsGroup);
        settings.remove("lastInstallSource");
        settings.remove("lastInstallTarget");
        settings.endGroup();
        setState("error", QStringLiteral("无法启动系统安装程序，请手动打开已下载的更新文件"));
        return;
    }
    setState("installing", QStringLiteral("安装程序已启动，MyFolder 即将退出"));
    emit installStarted();
    QTimer::singleShot(250, QCoreApplication::instance(), []() { QCoreApplication::quit(); });
}

void UpdateManager::skipVersion()
{
    if (m_mandatory || m_latestVersion.isEmpty()) return;
    m_skippedVersion = m_latestVersion;
    savePreferences();
    m_updateAvailable = false;
    emit manifestChanged();
    setState("upToDate", QStringLiteral("已跳过版本 %1").arg(m_latestVersion));
}

void UpdateManager::openDownloadPage()
{
    const QUrl url(m_downloadUrl);
    if (url.isValid() && url.scheme() == "https") QDesktopServices::openUrl(url);
}

int UpdateManager::compareVersions(const QString &left, const QString &right)
{
    auto normalized = [](QString value) {
        value = value.trimmed();
        if (value.startsWith('v', Qt::CaseInsensitive)) value.remove(0, 1);
        value = value.section(QRegularExpression("[-+]"), 0, 0);
        return QVersionNumber::fromString(value);
    };
    return QVersionNumber::compare(normalized(left), normalized(right));
}

QByteArray UpdateManager::calculateSha256(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    QCryptographicHash hash(QCryptographicHash::Sha256);
    while (!file.atEnd()) hash.addData(file.read(1024 * 1024));
    return hash.result().toHex();
}

void UpdateManager::savePreferences()
{
    QSettings settings;
    settings.beginGroup(kSettingsGroup);
    settings.setValue("channel", m_channel);
    settings.setValue("automaticCheck", m_automaticCheck);
    settings.setValue("automaticDownload", m_automaticDownload);
    settings.setValue("automaticInstall", m_automaticInstall);
    settings.setValue("skippedVersion", m_skippedVersion);
    settings.endGroup();
}

void UpdateManager::setState(const QString &state, const QString &message)
{
    m_state = state;
    m_statusMessage = message;
    emit stateChanged();
}

void UpdateManager::resetProgress()
{
    m_progress = 0;
    m_bytesReceived = 0;
    m_totalBytes = 0;
    m_bytesPerSecond = 0;
    emit progressChanged();
}

QString UpdateManager::platformName() const
{
#ifdef Q_OS_WIN
    return QStringLiteral("windows");
#elif defined(Q_OS_LINUX)
    return QStringLiteral("linux");
#else
    return QStringLiteral("unsupported");
#endif
}

QString UpdateManager::updateDirectory() const
{
    return QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).filePath("updates");
}
