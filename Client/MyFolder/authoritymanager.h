#ifndef AUTHORITYMANAGER_H
#define AUTHORITYMANAGER_H

#include <QObject>
#include <QtQml/qqmlregistration.h>

class AuthorityManager : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(QString preset READ preset NOTIFY authorityChanged)
    Q_PROPERTY(QString harnessPolicy READ harnessPolicy NOTIFY authorityChanged)
    Q_PROPERTY(QString osExecutor READ osExecutor NOTIFY authorityChanged)
    Q_PROPERTY(QString approvalPolicy READ approvalPolicy NOTIFY authorityChanged)
    Q_PROPERTY(QString lifetime READ lifetime NOTIFY authorityChanged)
    Q_PROPERTY(QString activationState READ activationState NOTIFY authorityChanged)
    Q_PROPERTY(QString statusText READ statusText NOTIFY authorityChanged)

public:
    explicit AuthorityManager(QObject *parent = nullptr);

    QString preset() const { return m_preset; }
    QString harnessPolicy() const { return m_harnessPolicy; }
    QString osExecutor() const { return m_osExecutor; }
    QString approvalPolicy() const { return m_approvalPolicy; }
    QString lifetime() const { return m_lifetime; }
    QString activationState() const { return m_activationState; }
    QString statusText() const { return m_statusText; }

    Q_INVOKABLE bool requestPreset(const QString &preset);
    Q_INVOKABLE bool confirmExternalActivation(const QString &preset,
                                               const QString &osExecutor);
    Q_INVOKABLE void endSession();
    Q_INVOKABLE void revokeSession();

signals:
    void authorityChanged();
    void activationRequired(const QString &preset);

private:
    void apply(const QString &preset, const QString &state, const QString &message);
    void load();
    void save() const;

    QString m_preset = "STANDARD";
    QString m_harnessPolicy = "STANDARD";
    QString m_osExecutor = "USER";
    QString m_approvalPolicy = "INTERACTIVE";
    QString m_lifetime = "APP_SESSION";
    QString m_activationState = "ACTIVE";
    QString m_statusText;
};

#endif
