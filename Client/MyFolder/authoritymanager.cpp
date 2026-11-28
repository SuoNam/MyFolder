#include "authoritymanager.h"

#include <QSettings>

AuthorityManager::AuthorityManager(QObject *parent)
    : QObject(parent)
{
    load();
}

bool AuthorityManager::requestPreset(const QString &requested)
{
    const QString normalized = requested.trimmed().toUpper();
    if (normalized == "STANDARD") {
        apply(normalized, "ACTIVE", tr("常规限制与逐项审批已启用"));
        save();
        return true;
    }
    if (normalized == "FULL_ACCESS") {
        apply(normalized, "ACTIVE", tr("Harness 已完全放开；系统权限仍为当前用户"));
        save();
        return true;
    }
    if (normalized == "FULL_TRUST" || normalized == "SYSTEM_MODE") {
        // The state model is available in the first v2 vertical slice, but we
        // never claim an elevated token before the executor/service proves it.
        m_preset = normalized;
        m_harnessPolicy = "FULL_ACCESS";
        m_osExecutor = "USER";
        m_approvalPolicy = "NEVER";
        m_lifetime = "APP_SESSION";
        m_activationState = "ACTIVATION_REQUIRED";
        m_statusText = normalized == "FULL_TRUST"
                ? tr("需要通过一次 UAC 启动 High Integrity Executor")
                : tr("需要安装并启动 LocalSystem Agent Service");
        emit authorityChanged();
        emit activationRequired(normalized);
        return false;
    }
    m_activationState = "FAILED";
    m_statusText = tr("未知权限预设");
    emit authorityChanged();
    return false;
}

bool AuthorityManager::confirmExternalActivation(const QString &preset,
                                                  const QString &osExecutor)
{
    const QString normalizedPreset = preset.trimmed().toUpper();
    const QString normalizedExecutor = osExecutor.trimmed().toUpper();
    const bool valid = (normalizedPreset == "SYSTEM_MODE"
                        && normalizedExecutor == "SYSTEM_SERVICE")
            || (normalizedPreset == "FULL_TRUST"
                && normalizedExecutor == "ADMIN_SESSION");
    if (!valid || m_preset != normalizedPreset || m_activationState != "ACTIVATION_REQUIRED")
        return false;
    apply(normalizedPreset, "ACTIVE",
          normalizedPreset == "SYSTEM_MODE"
              ? tr("LocalSystem Agent Service 已启动")
              : tr("High Integrity Executor 已启动"));
    save();
    return true;
}

void AuthorityManager::endSession()
{
    // Full Trust must never survive explicit application exit. Until the
    // elevated executor is implemented, this also guarantees persisted state
    // cannot incorrectly claim administrator authority after a restart.
    if (m_preset == "FULL_TRUST") {
        apply("STANDARD", "ACTIVE", tr("Full Trust 会话已结束"));
        save();
    }
}

void AuthorityManager::revokeSession()
{
    apply("STANDARD", "ACTIVE", tr("远程权限会话已撤销"));
    save();
}

void AuthorityManager::apply(const QString &preset, const QString &state, const QString &message)
{
    m_preset = preset;
    m_activationState = state;
    m_statusText = message;
    if (preset == "STANDARD") {
        m_harnessPolicy = "STANDARD";
        m_osExecutor = "USER";
        m_approvalPolicy = "INTERACTIVE";
        m_lifetime = "APP_SESSION";
    } else if (preset == "FULL_ACCESS") {
        m_harnessPolicy = "FULL_ACCESS";
        m_osExecutor = "USER";
        m_approvalPolicy = "NEVER";
        m_lifetime = "APP_SESSION";
    } else if (preset == "FULL_TRUST") {
        m_harnessPolicy = "FULL_ACCESS";
        m_osExecutor = "ADMIN_SESSION";
        m_approvalPolicy = "NEVER";
        m_lifetime = "APP_SESSION";
    } else {
        m_harnessPolicy = "FULL_ACCESS";
        m_osExecutor = "SYSTEM_SERVICE";
        m_approvalPolicy = "NEVER";
        m_lifetime = "PERSIST_ACROSS_RESTART";
    }
    emit authorityChanged();
}

void AuthorityManager::load()
{
    QSettings settings;
    const QString saved = settings.value("agent/authorityPreset", "STANDARD").toString();
    // Session-scoped elevated authority is deliberately not restored.
    if (saved == "FULL_ACCESS" || saved == "STANDARD")
        apply(saved, "ACTIVE", QString());
    else
        apply("STANDARD", "ACTIVE", tr("会话级高权限未跨启动恢复"));
}

void AuthorityManager::save() const
{
    QSettings settings;
    settings.setValue("agent/authorityPreset", m_preset);
}
