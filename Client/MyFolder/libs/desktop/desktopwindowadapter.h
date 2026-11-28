#ifndef DESKTOPWINDOWADAPTER_H
#define DESKTOPWINDOWADAPTER_H

#include <QHash>
#include <QJsonObject>
#include <QStringList>

struct DesktopOperationResult
{
    bool ok = false;
    QString code;
    QString message;
    QJsonObject data;
};

// Native details stay here, not in Runtime, IPC or Web. IDs belong to the
// latest snapshot from this Desktop Agent and are never raw HWNDs from callers.
class DesktopWindowAdapter
{
public:
    static QStringList capabilities();
    static QString validate(const QString &action, const QJsonObject &payload);
    DesktopOperationResult execute(const QString &action, const QJsonObject &payload);

private:
    struct WindowReference {
        quintptr handle = 0;
        quint32 processId = 0;
        quint32 threadId = 0;
        quint64 processCreatedAt = 0;
        QString title;
        QString className;
        qint64 expiresAt = 0;
        QJsonObject geometry;
    };
    QHash<QString, WindowReference> m_windows;
#ifdef MYFOLDER_X11
    DesktopOperationResult executeX11(const QString &action, const QJsonObject &payload);
#endif
};

#endif
