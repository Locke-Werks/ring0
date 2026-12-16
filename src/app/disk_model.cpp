// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/disk_model.hpp"

#include "core/elevate.hpp"

#include <QGuiApplication>
#include <QPointer>
#include <QTimer>
#include <QtConcurrent/QtConcurrentRun>

#include <windows.h>

using namespace ring0;
using namespace ring0::disks;
using namespace Qt::StringLiterals;

namespace {

QString q(const std::wstring& s) { return QString::fromStdWString(s); }
QString q(std::wstring_view s) { return QString::fromWCharArray(s.data(), qsizetype(s.size())); }

QString style_word(Style s)
{
    switch (s) {
    case Style::Mbr: return u"mbr"_s;
    case Style::Gpt: return u"gpt"_s;
    default: return u"not initialized"_s;
    }
}

QString health_word(std::uint16_t h)
{
    switch (h) {
    case 0: return u"healthy"_s;
    case 1: return u"warning"_s;
    case 2: return u"unhealthy"_s;
    default: return u"unknown"_s;
    }
}

QString media_word(std::uint16_t m, std::uint16_t bus)
{
    if (bus == 15) return u"virtual"_s;
    switch (m) {
    case 3: return u"hdd"_s;
    case 4: return u"ssd"_s;
    case 5: return u"scm"_s;
    default: return QString();
    }
}

QString bitlocker_word(int protection, int conversion)
{
    if (protection < 0) return QString();
    switch (conversion) {
    case 2: return u"encrypting"_s;
    case 3: return u"decrypting"_s;
    case 4: return u"encryption paused"_s;
    case 5: return u"decryption paused"_s;
    default: break;
    }
    if (protection == 1) return u"on"_s;
    if (protection == 2) return u"locked"_s;
    return conversion == 1 ? u"encrypted, suspended"_s : u"off"_s;
}

bool critical(const Disk& d) { return is_critical(d.is_system, d.is_boot, d.boot_from_disk, d.holds_pagefile); }

QString disk_name(const Disk& d)
{
    if (!d.friendly.empty()) return q(d.friendly);
    if (!d.model.empty()) return q(d.model);
    return u"disk %1"_s.arg(d.number);
}

} // namespace

DiskModel* DiskModel::instance()
{
    static auto* self = new DiskModel;
    return self;
}

DiskModel* DiskModel::create(QQmlEngine*, QJSEngine*)
{
    auto* self = instance();
    QJSEngine::setObjectOwnership(self, QJSEngine::CppOwnership);
    return self;
}

DiskModel::DiskModel(QObject* parent) : QAbstractListModel(parent)
{
    auto* t = new QTimer(this);
    connect(t, &QTimer::timeout, this, &DiskModel::reload);
    t->start(15000);
    QTimer::singleShot(0, this, &DiskModel::reload);
}

bool DiskModel::elevated() const { return elevate::is_elevated(); }

int DiskModel::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : int(disks_.size());
}

QHash<int, QByteArray> DiskModel::roleNames() const
{
    return {{NumberRole, "number"}, {NameRole, "name"}, {ModelRole, "model"}, {SizeRole, "size"},
            {StyleRole, "style"}, {BusRole, "bus"}, {MediaRole, "media"}, {HealthRole, "health"},
            {OfflineRole, "offline"}, {ReadOnlyRole, "readOnly"}, {CriticalRole, "critical"},
            {DynamicRole, "dynamic"}, {VirtualRole, "isVirtual"}, {SegmentsRole, "segments"},
            {PartitionCountRole, "partitionCount"}, {UniqueIdRole, "uniqueId"}, {LocationRole, "location"}};
}

QVariant DiskModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= int(disks_.size())) return {};
    const Disk& d = disks_[std::size_t(index.row())];
    switch (role) {
    case NumberRole: return int(d.number);
    case NameRole: return disk_name(d);
    case ModelRole: return q(d.model);
    case SizeRole: return double(d.size);
    case StyleRole: return style_word(d.style);
    case BusRole: return q(bus_word(d.bus_type));
    case MediaRole: return media_word(d.media_type, d.bus_type);
    case HealthRole: return health_word(d.health);
    case OfflineRole: return d.offline;
    case ReadOnlyRole: return d.read_only;
    case CriticalRole: return critical(d);
    case DynamicRole: return d.dynamic;
    case VirtualRole: return d.virtual_disk;
    case SegmentsRole: return segments(d);
    case PartitionCountRole: return int(d.partitions.size());
    case UniqueIdRole: return q(d.unique_id);
    case LocationRole: return q(d.location);
    default: return {};
    }
}

void DiskModel::reload()
{
    if (loading_) { queued_ = true; return; }
    loading_ = true;
    emit loadingChanged();
    QPointer<DiskModel> self(this);
    (void)QtConcurrent::run([self] {
        auto r = enumerate();
        QString err = r ? QString() : q(r.error());
        std::vector<Disk> disks = r ? std::move(*r) : std::vector<Disk>{};
        QMetaObject::invokeMethod(qApp, [self, disks = std::move(disks), err]() mutable {
            if (self) self->apply(std::move(disks), err);
        });
    });
}

void DiskModel::apply(std::vector<Disk> disks, QString err)
{
    loading_ = false;
    error_ = err;
    // A failed read keeps the last good layout rather than blanking the view.
    if (err.isEmpty()) {
        beginResetModel();
        disks_ = std::move(disks);
        endResetModel();
    }
    ++tick_;
    emit loadingChanged();
    emit refreshed();
    if (queued_) { queued_ = false; reload(); }
}

const Disk* DiskModel::find(int number) const
{
    for (const auto& d : disks_) if (int(d.number) == number) return &d;
    return nullptr;
}

QVariantMap DiskModel::partitionMap(const Disk& d, const Partition& p) const
{
    const ring0::disks::Role role = partition_role(d.style, p.gpt_type, p.mbr_type);
    QStringList mounts;
    for (const auto& ap : p.access_paths)
        if (!is_volume_guid_path(ap) && !letter_of(ap)) mounts << q(ap);
    return {
        {u"number"_s, int(p.number)},
        {u"offset"_s, double(p.offset)},
        {u"size"_s, double(p.size)},
        {u"letter"_s, p.letter ? QString(QChar(p.letter)) : QString()},
        {u"mounts"_s, mounts},
        {u"role"_s, q(role_word(role))},
        {u"type"_s, d.style == Style::Gpt ? q(gpt_type_name(p.gpt_type)) : q(mbr_type_name(p.mbr_type))},
        {u"gptType"_s, q(p.gpt_type)},
        {u"mbrType"_s, int(p.mbr_type)},
        {u"system"_s, p.is_system},
        {u"boot"_s, p.is_boot},
        {u"hidden"_s, p.is_hidden},
        {u"active"_s, p.is_active},
        {u"readOnly"_s, p.is_read_only},
        {u"offline"_s, p.is_offline},
        {u"noDefaultLetter"_s, p.no_default_letter},
        {u"aligned"_s, is_aligned(p.offset, d.physical_sector)},
        {u"hasVolume"_s, p.has_volume},
        {u"label"_s, q(p.label)},
        {u"fs"_s, q(p.fs)},
        {u"volumeSize"_s, double(p.volume_size)},
        {u"used"_s, double(p.volume_size >= p.volume_free ? p.volume_size - p.volume_free : 0)},
        {u"free"_s, double(p.volume_free)},
        {u"cluster"_s, int(p.cluster)},
        {u"volumeHealth"_s, health_word(p.volume_health)},
        {u"bitlocker"_s, bitlocker_word(p.bitlocker, p.bitlocker_conversion)},
        {u"pagefile"_s, p.pagefile},
    };
}

QVariantList DiskModel::segments(const Disk& d) const
{
    std::vector<Extent> ex;
    for (std::size_t i = 0; i < d.partitions.size(); ++i)
        ex.push_back({d.partitions[i].offset, d.partitions[i].size, int(i)});
    QVariantList out;
    for (const auto& s : build_layout(d.size, d.style, d.logical_sector, ex)) {
        QVariantMap m{{u"kind"_s, s.kind == SegKind::Partition ? u"part"_s : s.kind == SegKind::Free ? u"free"_s : u"reserved"_s},
                      {u"offset"_s, double(s.offset)},
                      {u"size"_s, double(s.size)},
                      {u"frac"_s, d.size ? double(s.size) / double(d.size) : 0.0}};
        if (s.kind == SegKind::Partition && s.index >= 0) {
            const auto& p = d.partitions[std::size_t(s.index)];
            m.insert(partitionMap(d, p));
        }
        out << m;
    }
    return out;
}

QVariantMap DiskModel::detail(int number) const
{
    const Disk* d = find(number);
    if (!d) return {};
    QVariantList parts;
    for (const auto& p : d->partitions) parts << partitionMap(*d, p);
    std::vector<Extent> ex;
    for (std::size_t i = 0; i < d->partitions.size(); ++i) ex.push_back({d->partitions[i].offset, d->partitions[i].size, int(i)});
    const auto free = largest_free(build_layout(d->size, d->style, d->logical_sector, ex));
    const auto& r = d->reliability;
    QVariantMap rel;
    if (r.valid) {
        rel = {{u"temperature"_s, r.temperature}, {u"temperatureMax"_s, r.temperature_max}, {u"wear"_s, r.wear},
               {u"powerOnHours"_s, double(r.power_on_hours)}, {u"readErrors"_s, double(r.read_errors)},
               {u"readErrorsUncorrected"_s, double(r.read_errors_uncorrected)},
               {u"writeErrors"_s, double(r.write_errors)},
               {u"writeErrorsUncorrected"_s, double(r.write_errors_uncorrected)},
               {u"startStop"_s, double(r.start_stop)}, {u"readLatencyMax"_s, double(r.read_latency_max_ms)},
               {u"writeLatencyMax"_s, double(r.write_latency_max_ms)}};
    }
    QStringList why;
    if (d->is_system) why << u"system"_s;
    if (d->is_boot) why << u"boot"_s;
    if (d->boot_from_disk && !d->is_boot) why << u"boots from it"_s;
    if (d->holds_pagefile) why << u"pagefile"_s;
    QStringList ops;
    for (const auto& o : d->operational) ops << q(o);
    return {
        {u"number"_s, int(d->number)},
        {u"name"_s, disk_name(*d)},
        {u"model"_s, q(d->model)},
        {u"serial"_s, q(d->serial)},
        {u"uniqueId"_s, q(d->unique_id)},
        {u"location"_s, q(d->location)},
        {u"firmware"_s, q(d->firmware)},
        {u"size"_s, double(d->size)},
        {u"allocated"_s, double(d->allocated)},
        {u"largestFree"_s, double(free.size)},
        {u"largestFreeOffset"_s, double(free.offset)},
        {u"style"_s, style_word(d->style)},
        {u"initialized"_s, is_initialized(d->style)},
        {u"bus"_s, q(bus_word(d->bus_type))},
        {u"media"_s, media_word(d->media_type, d->bus_type)},
        {u"spindle"_s, int(d->spindle)},
        {u"health"_s, health_word(d->health)},
        {u"operational"_s, ops.join(u", "_s)},
        {u"offline"_s, d->offline},
        {u"readOnly"_s, d->read_only},
        {u"logicalSector"_s, int(d->logical_sector)},
        {u"physicalSector"_s, int(d->physical_sector)},
        {u"critical"_s, critical(*d)},
        {u"criticalWhy"_s, why.join(u", "_s)},
        {u"dynamic"_s, d->dynamic},
        {u"isVirtual"_s, d->virtual_disk},
        {u"reliability"_s, rel},
        {u"partitions"_s, parts},
    };
}

QVariantMap DiskModel::impact(int number, double offset) const
{
    const Disk* d = find(number);
    if (!d) return {};
    QStringList labels;
    double used = 0;
    int volumes = 0;
    for (const auto& p : d->partitions) {
        if (offset >= 0 && p.offset != std::uint64_t(offset)) continue;
        if (!p.has_volume) continue;
        ++volumes;
        used += double(p.volume_size >= p.volume_free ? p.volume_size - p.volume_free : 0);
        QString name = p.label.empty() ? u"(no label)"_s : q(p.label);
        if (p.letter) name += u" "_s + QChar(p.letter) + u":"_s;
        labels << name;
    }
    return {{u"number"_s, int(d->number)}, {u"model"_s, disk_name(*d)}, {u"labels"_s, labels},
            {u"used"_s, used}, {u"volumes"_s, volumes}, {u"critical"_s, critical(*d)},
            {u"uniqueId"_s, q(d->unique_id)}, {u"dynamic"_s, d->dynamic}};
}

QVariantList DiskModel::clusterSizes(const QString& fs) const
{
    QVariantList out;
    for (auto c : cluster_sizes(parse_fs(fs.toStdWString()))) out << int(c);
    return out;
}

QString DiskModel::checkFormat(const QString& fs, double volumeSize, int cluster, const QString& label) const
{
    return q(check_format(parse_fs(fs.toStdWString()), std::uint64_t(std::max(0.0, volumeSize)), std::uint32_t(std::max(0, cluster)),
                          label.toStdWString()));
}

QString DiskModel::checkConvert(int number, const QString& style) const
{
    const Disk* d = find(number);
    if (!d) return u"disk not found"_s;
    return q(check_convert(d->style, style == u"mbr" ? Style::Mbr : Style::Gpt, d->partitions.size(), d->size, d->logical_sector));
}

namespace {
QVariantMap plan_map(const ResizePlan& p)
{
    return {{u"ok"_s, p.ok}, {u"newSize"_s, double(p.new_size)}, {u"delta"_s, double(p.delta)}, {u"why"_s, q(p.why)}};
}
} // namespace

QVariantMap DiskModel::planShrink(double current, double min, double max, double by) const
{
    return plan_map(plan_shrink(std::uint64_t(current), {std::uint64_t(min), std::uint64_t(max)}, std::uint64_t(std::max(0.0, by))));
}

QVariantMap DiskModel::planExtend(double current, double min, double max, double by) const
{
    return plan_map(plan_extend(std::uint64_t(current), {std::uint64_t(min), std::uint64_t(max)}, std::uint64_t(std::max(0.0, by))));
}

QStringList DiskModel::freeLetters() const
{
    const DWORD used = GetLogicalDrives();
    QStringList out;
    for (int i = 2; i < 26; ++i)
        if (!(used & (1u << i))) out << QString(QChar(u'A' + i));
    return out;
}
