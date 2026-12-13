// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QObject>
#include <QQmlEngine>
#include <QStringList>
#include <QVariantList>
#include <QtQml/qqmlregistration.h>

// QML front for acting on services. Every control runs on a worker because the SCM
// can take seconds to reach a state; `busy` lists services with an action in flight,
// and failures come back through `failed` with the system's own message.
class ServiceActions : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(QStringList busy READ busy NOTIFY busyChanged)

public:
    explicit ServiceActions(QObject* parent = nullptr);

    QStringList busy() const { return busy_; }

    Q_INVOKABLE void start(const QString& name);
    // Stops running dependents first when asked; without it the SCM refuses a
    // service that others depend on.
    Q_INVOKABLE void stop(const QString& name, bool withDependents = true);
    Q_INVOKABLE void stopMany(const QStringList& names);
    Q_INVOKABLE void restart(const QString& name);
    Q_INVOKABLE void pause(const QString& name);
    Q_INVOKABLE void resume(const QString& name);
    // startup: "auto", "delayed", "manual", "disabled".
    Q_INVOKABLE void setStartup(const QString& name, const QString& startup);
    // actions: up to three { type: 0 none | 1 restart | 2 reboot | 3 run, delayS }.
    Q_INVOKABLE void setRecovery(const QString& name, double resetDays, const QVariantList& actions);
    Q_INVOKABLE void remove(const QString& name);
    Q_INVOKABLE void openLocation(const QString& path);

signals:
    void busyChanged();
    void failed(const QString& action, const QString& name, const QString& message);
    void succeeded(const QString& action, const QString& name);

private:
    template <class F> void run(const QString& action, const QString& name, F&& work);
    QStringList busy_;
};
