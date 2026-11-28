#ifndef SERVERCONFIG_H
#define SERVERCONFIG_H

#include <QProcessEnvironment>
#include <QString>

namespace MyFolderServerConfig {

inline QString productionUrl() { return QStringLiteral("https://api.myfolder.com.cn"); }
inline QString testUrl() { return QStringLiteral("https://test.myfolder.com.cn"); }

inline QString overrideUrl()
{
    QString value = qEnvironmentVariable("MYFOLDER_BASE_URL").trimmed();
    while (value.endsWith('/')) value.chop(1);
    return value;
}

inline QString baseUrl()
{
    const QString value = overrideUrl();
    return value.isEmpty() ? productionUrl() : value;
}

}

#endif // SERVERCONFIG_H
