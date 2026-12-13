// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/service_actions.hpp"

#include "app/service_model.hpp"
#include "core/actions.hpp"
#include "core/services.hpp"

#include <QGuiApplication>
#include <QPointer>
#include <QtConcurrent/QtConcurrentRun>

using namespace ring0;
using namespace Qt::StringLiterals;

ServiceActions::ServiceActions(QObject* parent) : QObject(parent) {}

template <class F>
void ServiceActions::run(const QString& action, const QString& name, F&& work)
{
    busy_ << name;
    emit busyChanged();
    QPointer<ServiceActions> self(this);
    (void)QtConcurrent::run([self, action, name, work = std::forward<F>(work)]() mutable {
        const svc::Result r = work();
        const QString err = r ? QString() : QString::fromStdWString(r.error()).trimmed();
        QMetaObject::invokeMethod(qApp, [self, action, name, err] {
            if (!self) return;
            self->busy_.removeOne(name);
            emit self->busyChanged();
            ServiceModel::instance()->reload();
            if (err.isEmpty()) emit self->succeeded(action, name);
            else emit self->failed(action, name, err);
        });
    });
}

void ServiceActions::start(const QString& name)
{
    run(u"start"_s, name, [n = name.toStdWString()] { return svc::start(n); });
}

void ServiceActions::stop(const QString& name, bool withDependents)
{
    run(u"stop"_s, name, [n = name.toStdWString(), withDependents] { return svc::stop(n, withDependents); });
}

void ServiceActions::stopMany(const QStringList& names)
{
    for (const auto& n : names) stop(n, true);
}

void ServiceActions::restart(const QString& name)
{
    run(u"restart"_s, name, [n = name.toStdWString()] { return svc::restart(n); });
}

void ServiceActions::pause(const QString& name)
{
    run(u"pause"_s, name, [n = name.toStdWString()] { return svc::pause(n); });
}

void ServiceActions::resume(const QString& name)
{
    run(u"continue"_s, name, [n = name.toStdWString()] { return svc::resume(n); });
}

void ServiceActions::setStartup(const QString& name, const QString& startup)
{
    svc::Start s = svc::Start::Manual;
    if (startup == u"auto") s = svc::Start::Auto;
    else if (startup == u"delayed") s = svc::Start::AutoDelayed;
    else if (startup == u"disabled") s = svc::Start::Disabled;
    run(u"startup"_s, name, [n = name.toStdWString(), s] { return svc::set_start(n, s); });
}

void ServiceActions::setRecovery(const QString& name, double resetDays, const QVariantList& actions)
{
    std::vector<svc::FailureAction> v;
    for (const auto& a : actions) {
        const auto m = a.toMap();
        v.push_back({std::clamp(m.value(u"type"_s).toInt(), 0, 3),
                     std::uint32_t(std::max(0.0, m.value(u"delayS"_s).toDouble()) * 1000.0)});
    }
    const auto reset = std::uint32_t(std::max(0.0, resetDays) * 86400.0);
    run(u"recovery"_s, name, [n = name.toStdWString(), reset, v] { return svc::set_failure_actions(n, reset, v); });
}

void ServiceActions::remove(const QString& name)
{
    run(u"delete"_s, name, [n = name.toStdWString()] { return svc::remove(n); });
}

void ServiceActions::openLocation(const QString& path)
{
    const auto r = open_file_location(path.toStdWString());
    if (!r) emit failed(u"open location"_s, path, QString::fromStdWString(r.error()).trimmed());
}
