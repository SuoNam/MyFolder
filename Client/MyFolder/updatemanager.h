#ifndef UPDATEMANAGER_H
#define UPDATEMANAGER_H

#include <QElapsedTimer>
#include <QFile>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QObject>
#include <QTimer>
#include <QtQml/qqmlregistration.h>

class UpdateManager : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(QString baseUrl READ baseUrl WRITE setBaseUrl NOTIFY baseUrlChanged)
    Q_PROPERTY(QString currentVersion READ currentVersion CONSTANT)
    Q_PROPERTY(QString channel READ channel WRITE setChannel NOTIFY preferencesChanged)
    Q_PROPERTY(bool automaticCheck READ automaticCheck WRITE setAutomaticCheck NOTIFY preferencesChanged)
    Q_PROPERTY(bool automaticDownload READ automaticDownload WRITE setAutomaticDownload NOTIFY preferencesChanged)
    Q_PROPERTY(bool automaticInstall READ automaticInstall WRITE setAutomaticInstall NOTIFY preferencesChanged)
    Q_PROPERTY(QString state READ state NOTIFY stateChanged)
    Q_PROPERTY(QString statusMessage READ statusMessage NOTIFY stateChanged)
    Q_PROPERTY(QString latestVersion READ latestVersion NOTIFY manifestChanged)
    Q_PROPERTY(QString releaseNotes READ releaseNotes NOTIFY manifestChanged)
    Q_PROPERTY(bool updateAvailable READ updateAvailable NOTIFY manifestChanged)
    Q_PROPERTY(bool mandatory READ mandatory NOTIFY manifestChanged)
    Q_PROPERTY(bool canDownload READ canDownload NOTIFY manifestChanged)
    Q_PROPERTY(double progress READ progress NOTIFY progressChanged)
    Q_PROPERTY(qint64 bytesReceived READ bytesReceived NOTIFY progressChanged)
    Q_PROPERTY(qint64 totalBytes READ totalBytes NOTIFY progressChanged)
    Q_PROPERTY(qint64 bytesPerSecond READ bytesPerSecond NOTIFY progressChanged)
    Q_PROPERTY(QString downloadedFilePath READ downloadedFilePath NOTIFY stateChanged)

public:
    explicit UpdateManager(QObject *parent = nullptr);

    QString baseUrl() const { return m_baseUrl; }
    void setBaseUrl(const QString &value);
    QString currentVersion() const;
    QString channel() const { return m_channel; }
    void setChannel(const QString &value);
    bool automaticCheck() const { return m_automaticCheck; }
    void setAutomaticCheck(bool value);
    bool automaticDownload() const { return m_automaticDownload; }
    void setAutomaticDownload(bool value);
    bool automaticInstall() const { return m_automaticInstall; }
    void setAutomaticInstall(bool value);
    QString state() const { return m_state; }
    QString statusMessage() const { return m_statusMessage; }
    QString latestVersion() const { return m_latestVersion; }
    QString releaseNotes() const { return m_releaseNotes; }
    bool updateAvailable() const { return m_updateAvailable; }
    bool mandatory() const { return m_mandatory; }
    bool canDownload() const;
    double progress() const { return m_progress; }
    qint64 bytesReceived() const { return m_bytesReceived; }
    qint64 totalBytes() const { return m_totalBytes; }
    qint64 bytesPerSecond() const { return m_bytesPerSecond; }
    QString downloadedFilePath() const { return m_downloadedFilePath; }

    Q_INVOKABLE void startAutomaticChecks();
    Q_INVOKABLE void checkForUpdates(bool manual = true);
    Q_INVOKABLE void downloadUpdate();
    Q_INVOKABLE void pauseDownload();
    Q_INVOKABLE void cancelDownload();
    Q_INVOKABLE void installUpdate();
    Q_INVOKABLE void skipVersion();
    Q_INVOKABLE void openDownloadPage();

    static int compareVersions(const QString &left, const QString &right);
    static QByteArray calculateSha256(const QString &path);

signals:
    void baseUrlChanged();
    void preferencesChanged();
    void stateChanged();
    void manifestChanged();
    void progressChanged();
    void installStarted();

private:
    void savePreferences();
    void setState(const QString &state, const QString &message);
    void applyManifest(const QByteArray &payload);
    void beginDownload(qint64 resumeOffset);
    void finishDownload(QNetworkReply *reply);
    void verifyDownloadedFile();
    void resetProgress();
    QString platformName() const;
    QString updateDirectory() const;

    QNetworkAccessManager m_network;
    QNetworkReply *m_checkReply = nullptr;
    QNetworkReply *m_downloadReply = nullptr;
    QFile m_downloadFile;
    QTimer m_periodicTimer;
    QElapsedTimer m_speedTimer;
    QString m_baseUrl;
    QString m_channel = "stable";
    bool m_automaticCheck = true;
    bool m_automaticDownload = false;
    bool m_automaticInstall = false;
    bool m_startedAutomaticChecks = false;
    bool m_manualCheck = false;
    bool m_pausing = false;
    bool m_cancelling = false;
    QString m_state = "idle";
    QString m_statusMessage;
    QString m_latestVersion;
    QString m_releaseNotes;
    QString m_downloadUrl;
    QString m_fileName;
    QString m_expectedSha256;
    QString m_signatureUrl;
    QString m_downloadedFilePath;
    QString m_partialFilePath;
    QString m_skippedVersion;
    QString m_installationId;
    bool m_updateAvailable = false;
    bool m_mandatory = false;
    qint64 m_expectedSize = 0;
    qint64 m_resumeOffset = 0;
    qint64 m_bytesReceived = 0;
    qint64 m_totalBytes = 0;
    qint64 m_bytesPerSecond = 0;
    double m_progress = 0;
};

#endif // UPDATEMANAGER_H
