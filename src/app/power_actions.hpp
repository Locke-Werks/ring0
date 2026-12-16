// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QObject>
#include <QQmlEngine>
#include <QStringList>
#include <QtQml/qqmlregistration.h>

// QML front for changing power configuration. Every write runs on a worker
// because powercfg and hiberfile changes can take seconds; `busy` holds keys
// with a write in flight, and failures come back with the system's message.
// Plan and setting ids are GUID text without braces.
class PowerActions : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(QStringList busy READ busy NOTIFY busyChanged)

public:
    explicit PowerActions(QObject* parent = nullptr);

    QStringList busy() const { return busy_; }

    Q_INVOKABLE void setValue(const QString& scheme, const QString& subgroup, const QString& setting, bool ac, double value);
    Q_INVOKABLE void setHidden(const QString& subgroup, const QString& setting, bool hidden);
    Q_INVOKABLE void setActive(const QString& scheme);
    Q_INVOKABLE void duplicate(const QString& scheme, const QString& name);
    Q_INVOKABLE void rename(const QString& scheme, const QString& name);
    Q_INVOKABLE void remove(const QString& scheme);
    Q_INVOKABLE void importPlan();
    Q_INVOKABLE void exportPlan(const QString& scheme);
    // "efficiency", "battery", "balanced" or "performance".
    Q_INVOKABLE void setOverlay(const QString& key);
    Q_INVOKABLE void setHibernate(bool on);
    Q_INVOKABLE void setHiberfileFull(bool full);
    Q_INVOKABLE void setFastStartup(bool on);
    Q_INVOKABLE void setWakeArmed(const QString& device, bool armed);

signals:
    void busyChanged();
    void failed(const QString& action, const QString& message);
    void succeeded(const QString& action, const QString& detail);
    // A new plan exists, so the view can browse it straight away.
    void created(const QString& scheme);

private:
    template <class F> void run(const QString& action, const QString& key, const QString& detail, bool tree, F&& work);
    QStringList busy_;
};
