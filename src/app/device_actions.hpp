// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QObject>
#include <QQmlEngine>
#include <QStringList>
#include <QtQml/qqmlregistration.h>

// QML front for changing devices and the driver store. Every change runs on a
// worker because class installers can block for seconds; `busy` holds the device
// ids and package names with a change in flight. Results come back through
// `succeeded` (with whether a restart is needed) or `failed` with the system's text.
class DeviceActions : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(QStringList busy READ busy NOTIFY busyChanged)
    Q_PROPERTY(bool scanning READ scanning NOTIFY busyChanged)

public:
    explicit DeviceActions(QObject* parent = nullptr);

    QStringList busy() const { return busy_; }
    bool scanning() const { return busy_.contains(QStringLiteral("*scan")); }

    Q_INVOKABLE void setEnabled(const QString& id, bool enabled);
    Q_INVOKABLE void uninstall(const QString& id, bool deletePackage);
    Q_INVOKABLE void scan();
    Q_INVOKABLE void updateDriver(const QString& id, const QString& path);
    Q_INVOKABLE void rollback(const QString& id);
    Q_INVOKABLE void removePackage(const QString& inf, bool force);
    // Native picker for an .inf file or a folder to search. Empty when cancelled.
    Q_INVOKABLE QString browse(bool folder);
    Q_INVOKABLE void openLocation(const QString& path);

signals:
    void busyChanged();
    void failed(const QString& action, const QString& name, const QString& message);
    void succeeded(const QString& action, const QString& name, bool restart);

private:
    template <class F> void run(const QString& action, const QString& key, const QString& name, bool store, F&& work);
    QStringList busy_;
};
