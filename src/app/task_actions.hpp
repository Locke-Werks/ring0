// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QObject>
#include <QQmlEngine>
#include <QVariantList>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

// QML front for the Task Scheduler. Every COM call runs on a pool thread with
// its own apartment; results come back as plain variant lists so the view can
// filter and lay them out without a model class. Failures carry the scheduler's
// own reason through `failed`.
class TaskActions : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(QVariantList tasks READ tasks NOTIFY tasksChanged)
    Q_PROPERTY(QVariantList runs READ runs NOTIFY runsChanged)
    Q_PROPERTY(bool loading READ loading NOTIFY loadingChanged)
    Q_PROPERTY(bool trustPending READ trustPending NOTIFY loadingChanged)
    Q_PROPERTY(QString error READ error NOTIFY tasksChanged)
    Q_PROPERTY(QString historyError READ historyError NOTIFY runsChanged)
    Q_PROPERTY(bool historyLoading READ historyLoading NOTIFY runsChanged)

public:
    explicit TaskActions(QObject* parent = nullptr);

    QVariantList tasks() const { return tasks_; }
    QVariantList runs() const { return runs_; }
    bool loading() const { return loading_; }
    bool trustPending() const { return trustPending_; }
    QString error() const { return error_; }
    QString historyError() const { return historyError_; }
    bool historyLoading() const { return historyLoading_; }

    Q_INVOKABLE void refresh();
    Q_INVOKABLE void refreshHistory();

    Q_INVOKABLE void run(const QString& path);
    Q_INVOKABLE void end(const QString& path);
    Q_INVOKABLE void setEnabled(const QString& path, bool enabled);
    Q_INVOKABLE void remove(const QString& path);
    Q_INVOKABLE void exportXml(const QString& path);
    Q_INVOKABLE void importXml();

    // kind: "once", "daily", "weekly", "boot", "logon". start: ms epoch (local
    // wall time is derived from it). days: bit 0 sunday .. bit 6 saturday.
    Q_INVOKABLE void setTrigger(const QString& path, const QString& kind, double start, int interval, int days);
    Q_INVOKABLE void create(const QVariantMap& spec);

    Q_INVOKABLE void copyText(const QString& text);

signals:
    void tasksChanged();
    void runsChanged();
    void loadingChanged();
    void failed(const QString& action, const QString& path, const QString& message);
    void succeeded(const QString& action, const QString& path);
    void historyTurnedOn();

private:
    template <class F> void act(const QString& action, const QString& path, F work, bool reload = true);

    QVariantList tasks_;
    QVariantList runs_;
    bool loading_ = false;
    bool trustPending_ = false;
    bool historyChecked_ = false;
    bool historyLoading_ = false;
    int generation_ = 0;
    QString error_;
    QString historyError_;
};
