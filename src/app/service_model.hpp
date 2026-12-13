// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/services.hpp"
#include "core/trust.hpp"

#include <QAbstractListModel>
#include <QHash>
#include <QQmlEngine>
#include <QVariantList>
#include <QtQml/qqmlregistration.h>

#include <unordered_map>
#include <vector>

// Every Win32 service with its configuration, live state, host process load, SCM
// failure history and trust findings. Full configuration reloads on a worker every
// minute or after an action; state, pid and load refresh every 1.5 s. Rows are kept
// filtered and sorted in place so the view binds straight to the model.
class ServiceModel : public QAbstractListModel {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(QString filter READ filter WRITE setFilter NOTIFY filterChanged)
    Q_PROPERTY(QString sortKey READ sortKey WRITE setSortKey NOTIFY sortKeyChanged)
    Q_PROPERTY(int count READ rowCount NOTIFY countChanged)
    Q_PROPERTY(int total READ total NOTIFY refreshed)
    Q_PROPERTY(int running READ running NOTIFY refreshed)
    Q_PROPERTY(bool loading READ loading NOTIFY loadingChanged)
    Q_PROPERTY(QString error READ error NOTIFY refreshed)
    Q_PROPERTY(QVariantList flapping READ flapping NOTIFY refreshed)
    Q_PROPERTY(int auditCount READ auditCount NOTIFY refreshed)
    Q_PROPERTY(int findingCount READ findingCount NOTIFY refreshed)
    Q_PROPERTY(quint64 tick READ tick NOTIFY refreshed)

public:
    enum Role {
        NameRole = Qt::UserRole + 1, DisplayRole, DescriptionRole, StateRole, StateCodeRole, StartupRole,
        PidRole, CpuRole, MemoryRole, CrashesRole, LastCrashRole, UptimeRole, FlappingRole, AuditRole,
        FindingsRole, TrustRole, CohostedRole, ShareRole, BinaryRole, AccountRole, TriggerRole,
        CanStopRole, CanPauseRole
    };

    static ServiceModel* instance();
    static ServiceModel* create(QQmlEngine*, QJSEngine*);

    int rowCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    QString filter() const { return filter_; }
    void setFilter(const QString& f);
    QString sortKey() const { return sort_; }
    void setSortKey(const QString& k);
    int total() const { return int(all_.size()); }
    int running() const;
    bool loading() const { return loading_; }
    QString error() const { return error_; }
    QVariantList flapping() const;
    int auditCount() const;
    int findingCount() const;
    quint64 tick() const { return tick_; }

    Q_INVOKABLE int indexOf(const QString& name) const;
    Q_INVOKABLE QVariantMap detail(const QString& name) const;
    Q_INVOKABLE QVariantList servicesForPid(int pid) const;
    Q_INVOKABLE QStringList namesForPid(int pid) const;
    Q_INVOKABLE QString displayName(const QString& name) const;
    // Services that would go down with this one, running ones only, for the blast radius.
    Q_INVOKABLE QVariantList blastRadius(const QString& name) const;
    // Host process series from the sampler history, oldest first.
    Q_INVOKABLE QList<double> cpuSeries(int pid, int n) const;
    Q_INVOKABLE QList<double> memSeries(int pid, int n) const;
    Q_INVOKABLE void reload();
    Q_INVOKABLE void reloadSoon();

signals:
    void filterChanged();
    void sortKeyChanged();
    void countChanged();
    void refreshed();
    void loadingChanged();

private:
    explicit ServiceModel(QObject* parent = nullptr);

    struct History {
        int crashes = 0;          // 7031, 7034
        int start_failures = 0;   // 7000, 7009, 7023
        double last_crash = 0;
        double last_start = 0;    // newest 7036 into running
        QVariantList events;      // newest first, capped
    };
    struct Row {
        ring0::svc::Info info;
        History history;
        double cpu = 0;           // host process share of the machine
        double memory = 0;        // host private bytes
        double uptime_s = -1;
        double share = -1;        // fraction of a shared host's cpu this service's threads used
        int cohosted = 0;
        bool audit = false;
        QString audit_note;
        QStringList findings;
        QString trust;
        QString signer;
    };

    void poll();
    void applyFull(std::vector<ring0::svc::Info> infos, std::vector<ring0::svc::ScmEvent> events, QString err);
    void applyStatus(std::vector<ring0::svc::Status> st, std::vector<ring0::svc::TaggedThread> tags);
    void derive();
    void rebuildOrder(bool force_reset);
    const Row* find(const QString& name) const;
    QString judged(const Row& r) const;   // the binary whose signature and folder count
    QList<double> series(int pid, int n, bool mem) const;

    std::vector<Row> all_;
    std::vector<int> order_;
    QHash<QString, int> by_name_;          // lower-case key name -> index into all_
    QString filter_;
    QString sort_ = QStringLiteral("state");
    QString error_;
    bool loading_ = false;
    bool polling_ = false;
    bool reload_queued_ = false;
    bool stale_ = false;
    quint64 tick_ = 0;
    qint64 last_full_ms_ = 0;
    std::unordered_map<std::uint32_t, std::uint64_t> thread_cpu_;   // tid -> last cumulative time
    ring0::TrustCache trust_;
};
