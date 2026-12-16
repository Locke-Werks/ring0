// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/disks.hpp"

#include <QAbstractListModel>
#include <QQmlEngine>
#include <QVariantList>
#include <QtQml/qqmlregistration.h>

#include <vector>

// Every disk with its partition layout, volumes, health and reliability. The
// Storage Management provider takes a second or more to answer, so reads run on
// a worker every 15 s and after each action, never on the UI thread.
class DiskModel : public QAbstractListModel {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(int count READ rowCount NOTIFY refreshed)
    Q_PROPERTY(bool loading READ loading NOTIFY loadingChanged)
    Q_PROPERTY(QString error READ error NOTIFY refreshed)
    Q_PROPERTY(bool elevated READ elevated CONSTANT)
    Q_PROPERTY(quint64 tick READ tick NOTIFY refreshed)

public:
    enum Role {
        NumberRole = Qt::UserRole + 1, NameRole, ModelRole, SizeRole, StyleRole, BusRole, MediaRole, HealthRole,
        OfflineRole, ReadOnlyRole, CriticalRole, DynamicRole, VirtualRole, SegmentsRole, PartitionCountRole,
        UniqueIdRole, LocationRole
    };

    static DiskModel* instance();
    static DiskModel* create(QQmlEngine*, QJSEngine*);

    int rowCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    bool loading() const { return loading_; }
    QString error() const { return error_; }
    bool elevated() const;
    quint64 tick() const { return tick_; }

    // Full detail for one disk: partitions, volumes, reliability, guards.
    Q_INVOKABLE QVariantMap detail(int number) const;
    // What a destructive action would hit, for the confirm text. offset < 0 means the whole disk.
    Q_INVOKABLE QVariantMap impact(int number, double offset) const;
    Q_INVOKABLE QVariantList clusterSizes(const QString& fs) const;
    // Empty when the format request is acceptable.
    Q_INVOKABLE QString checkFormat(const QString& fs, double volumeSize, int cluster, const QString& label) const;
    Q_INVOKABLE QString checkConvert(int number, const QString& style) const;
    Q_INVOKABLE QVariantMap planShrink(double current, double min, double max, double by) const;
    Q_INVOKABLE QVariantMap planExtend(double current, double min, double max, double by) const;
    Q_INVOKABLE QStringList freeLetters() const;
    Q_INVOKABLE void reload();

signals:
    void refreshed();
    void loadingChanged();

private:
    explicit DiskModel(QObject* parent = nullptr);
    void apply(std::vector<ring0::disks::Disk> disks, QString err);
    const ring0::disks::Disk* find(int number) const;
    QVariantList segments(const ring0::disks::Disk& d) const;
    QVariantMap partitionMap(const ring0::disks::Disk& d, const ring0::disks::Partition& p) const;

    std::vector<ring0::disks::Disk> disks_;
    QString error_;
    bool loading_ = false;
    bool queued_ = false;
    quint64 tick_ = 0;
};
