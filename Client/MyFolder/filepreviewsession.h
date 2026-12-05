#pragma once

#include <QByteArray>
#include <QObject>
#include <QPointer>
#include <QUrl>

class QNetworkReply;

class FilePreviewSession : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QString text READ text NOTIFY changed)
    Q_PROPERTY(QUrl image READ image NOTIFY changed)
    Q_PROPERTY(QString error READ error NOTIFY changed)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(int page READ page NOTIFY changed)
    Q_PROPERTY(int pages READ pages NOTIFY changed)
    Q_PROPERTY(bool textMode READ textMode NOTIFY changed)
public:
    explicit FilePreviewSession(QObject *parent = nullptr);
    ~FilePreviewSession() override;
    enum class Kind { None, Text, Image, Pdf, Office };
    static Kind kindForName(const QString &name);
    static qint64 sourceLimit(Kind kind);
    Q_INVOKABLE bool supports(const QString &name) const;
    Q_INVOKABLE void close();
    Q_INVOKABLE void showPage(int page);

    void start(QNetworkReply *reply, Kind kind, const QString &name);
    void fail(const QString &message);
    QString text() const { return m_text; }
    QUrl image() const { return m_image; }
    QString error() const { return m_error; }
    bool busy() const { return m_busy; }
    int page() const { return m_page; }
    int pages() const { return m_pages; }
    bool textMode() const { return m_kind == Kind::Text; }
signals:
    void changed();
private:
    void fetchReady(QNetworkReply *reply);
    void render(int page);
    QPointer<QNetworkReply> m_reply;
    Kind m_kind = Kind::None;
    QByteArray m_data;
    QString m_text;
    QUrl m_image;
    QString m_error;
    qint64 m_limit = 0;
    quint64 m_generation = 0;
    bool m_busy = false;
    bool m_checkText = false;
    int m_page = 0;
    int m_pages = 0;
};
