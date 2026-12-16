// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/disk_actions.hpp"

#include "app/disk_model.hpp"
#include "core/disks.hpp"
#include "core/elevate.hpp"

#include <QGuiApplication>
#include <QPointer>
#include <QtConcurrent/QtConcurrentRun>

using namespace ring0;
using namespace Qt::StringLiterals;
namespace dk = ring0::disks;

namespace {

dk::Target target(int disk, const QString& uid) { return {std::uint32_t(std::max(0, disk)), uid.toStdWString()}; }
std::uint64_t bytes(double v) { return v > 0 ? std::uint64_t(v) : 0; }
dk::Style style_of(const QString& s) { return s == u"mbr" ? dk::Style::Mbr : dk::Style::Gpt; }
wchar_t letter_of(const QString& s) { return s.isEmpty() ? 0 : wchar_t(s.at(0).toUpper().unicode()); }

} // namespace

DiskActions::DiskActions(QObject* parent) : QObject(parent) {}

// The view already asked; this is the backstop so no QML path can skip it.
bool DiskActions::admit(const QString& action, int disk, const QString& typed)
{
    if (busy()) {
        emit failed(action, u"another disk operation is still running: "_s + job_);
        return false;
    }
    if (!elevate::is_elevated()) {
        emit failed(action, u"disk changes need administrator; restart ring0 elevated"_s);
        return false;
    }
    if (disk < 0) return true;
    const auto imp = DiskModel::instance()->impact(disk, -1);
    if (imp.isEmpty()) {
        emit failed(action, u"disk %1 is not in the current list; refresh"_s.arg(disk));
        return false;
    }
    if (imp.value(u"dynamic"_s).toBool()) {
        emit failed(action, u"dynamic disk: managed read-only here"_s);
        return false;
    }
    if (imp.value(u"critical"_s).toBool() && typed.trimmed() != QString::number(disk)) {
        emit failed(action, u"disk %1 holds the running system; type its number to confirm"_s.arg(disk));
        return false;
    }
    return true;
}

template <class F>
void DiskActions::run(const QString& action, F&& work)
{
    job_ = action;
    progress_ = -1;
    emit busyChanged();
    emit progressChanged();
    QPointer<DiskActions> self(this);
    (void)QtConcurrent::run([self, action, work = std::forward<F>(work)]() mutable {
        const dk::Progress progress = [self](int pct) {
            QMetaObject::invokeMethod(qApp, [self, pct] {
                if (!self) return;
                self->progress_ = pct;
                emit self->progressChanged();
            });
        };
        const dk::Result r = work(progress);
        const QString err = r ? QString() : QString::fromStdWString(r.error()).trimmed();
        QMetaObject::invokeMethod(qApp, [self, action, err] {
            if (!self) return;
            self->job_.clear();
            self->progress_ = -1;
            emit self->busyChanged();
            emit self->progressChanged();
            DiskModel::instance()->reload();
            if (err.isEmpty()) emit self->succeeded(action);
            else emit self->failed(action, err);
        });
    });
}

void DiskActions::initialize(int disk, const QString& uid, const QString& style, const QString& typed)
{
    const QString a = u"initialize disk %1"_s.arg(disk);
    if (!admit(a, disk, typed)) return;
    run(a, [t = target(disk, uid), s = style_of(style)](const dk::Progress&) { return dk::initialize(t, s); });
}

void DiskActions::convert(int disk, const QString& uid, const QString& style, const QString& typed)
{
    const QString a = u"convert disk %1 to %2"_s.arg(disk).arg(style);
    if (!admit(a, disk, typed)) return;
    run(a, [t = target(disk, uid), s = style_of(style)](const dk::Progress&) { return dk::convert(t, s); });
}

void DiskActions::clean(int disk, const QString& uid, bool removeOem, const QString& typed)
{
    const QString a = u"clean disk %1"_s.arg(disk);
    if (!admit(a, disk, typed)) return;
    run(a, [t = target(disk, uid), removeOem](const dk::Progress&) { return dk::clean(t, removeOem); });
}

void DiskActions::setOnline(int disk, const QString& uid, bool online, const QString& typed)
{
    const QString a = (online ? u"online disk %1"_s : u"offline disk %1"_s).arg(disk);
    if (!admit(a, disk, typed)) return;
    run(a, [t = target(disk, uid), online](const dk::Progress&) { return dk::set_online(t, online); });
}

void DiskActions::setReadOnly(int disk, const QString& uid, bool readOnly, const QString& typed)
{
    const QString a = (readOnly ? u"make disk %1 read-only"_s : u"make disk %1 writable"_s).arg(disk);
    if (!admit(a, disk, typed)) return;
    run(a, [t = target(disk, uid), readOnly](const dk::Progress&) { return dk::set_read_only(t, readOnly); });
}

void DiskActions::createPartition(int disk, const QString& uid, double size, const QString& letter, const QString& fs,
                                  const QString& label, int cluster, bool full, const QString& typed)
{
    const QString a = u"create partition on disk %1"_s.arg(disk);
    if (!admit(a, disk, typed)) return;
    dk::CreateSpec spec;
    spec.size = bytes(size);
    spec.letter = letter_of(letter);
    spec.assign_letter = true;
    if (!fs.isEmpty()) spec.format = dk::FormatSpec{fs.toStdWString(), label.toStdWString(), std::uint32_t(std::max(0, cluster)), full};
    run(a, [t = target(disk, uid), spec](const dk::Progress& p) { return dk::create_partition(t, spec, p); });
}

void DiskActions::format(int disk, const QString& uid, double offset, const QString& fs, const QString& label, int cluster,
                         bool full, const QString& typed)
{
    const QString a = u"format on disk %1"_s.arg(disk);
    if (!admit(a, disk, typed)) return;
    dk::FormatSpec spec{fs.toStdWString(), label.toStdWString(), std::uint32_t(std::max(0, cluster)), full};
    run(a, [t = target(disk, uid), o = bytes(offset), spec](const dk::Progress& p) { return dk::format(t, o, spec, p); });
}

void DiskActions::deletePartition(int disk, const QString& uid, double offset, const QString& typed)
{
    const QString a = u"delete partition on disk %1"_s.arg(disk);
    if (!admit(a, disk, typed)) return;
    run(a, [t = target(disk, uid), o = bytes(offset)](const dk::Progress&) { return dk::delete_partition(t, o); });
}

void DiskActions::querySize(int disk, const QString& uid, double offset)
{
    QPointer<DiskActions> self(this);
    (void)QtConcurrent::run([self, disk, t = target(disk, uid), offset] {
        auto r = dk::supported_size(t, bytes(offset));
        const QString err = r ? QString() : QString::fromStdWString(r.error());
        const double lo = r ? double(r->min) : 0, hi = r ? double(r->max) : 0;
        QMetaObject::invokeMethod(qApp, [self, disk, offset, lo, hi, err] {
            if (!self) return;
            if (err.isEmpty()) emit self->sizeRange(disk, offset, lo, hi);
            else emit self->failed(u"read size limits"_s, err);
        });
    });
}

void DiskActions::resize(int disk, const QString& uid, double offset, double newSize, const QString& typed)
{
    const QString a = u"resize partition on disk %1"_s.arg(disk);
    if (!admit(a, disk, typed)) return;
    run(a, [t = target(disk, uid), o = bytes(offset), n = bytes(newSize)](const dk::Progress&) { return dk::resize(t, o, n); });
}

void DiskActions::setLabel(int disk, const QString& uid, double offset, const QString& label, const QString& typed)
{
    const QString a = u"label volume on disk %1"_s.arg(disk);
    if (!admit(a, disk, typed)) return;
    run(a, [t = target(disk, uid), o = bytes(offset), l = label.toStdWString()](const dk::Progress&) { return dk::set_label(t, o, l); });
}

void DiskActions::setLetter(int disk, const QString& uid, double offset, const QString& letter, const QString& typed)
{
    const QString a = letter.isEmpty() ? u"remove drive letter"_s : u"assign %1:"_s.arg(letter.left(1).toUpper());
    if (!admit(a, disk, typed)) return;
    run(a, [t = target(disk, uid), o = bytes(offset), l = letter_of(letter)](const dk::Progress&) { return dk::set_letter(t, o, l); });
}

void DiskActions::addMount(int disk, const QString& uid, double offset, const QString& path, const QString& typed)
{
    const QString a = u"mount at %1"_s.arg(path);
    if (!admit(a, disk, typed)) return;
    run(a, [t = target(disk, uid), o = bytes(offset), p = path.toStdWString()](const dk::Progress&) { return dk::add_access_path(t, o, p); });
}

void DiskActions::removeMount(int disk, const QString& uid, double offset, const QString& path, const QString& typed)
{
    const QString a = u"unmount %1"_s.arg(path);
    if (!admit(a, disk, typed)) return;
    run(a, [t = target(disk, uid), o = bytes(offset), p = path.toStdWString()](const dk::Progress&) { return dk::remove_access_path(t, o, p); });
}

void DiskActions::setAttributes(int disk, const QString& uid, double offset, const QVariantMap& attrs, const QString& typed)
{
    const QString a = u"set partition attributes"_s;
    if (!admit(a, disk, typed)) return;
    dk::PartitionAttributes pa;
    if (attrs.contains(u"readOnly"_s)) pa.read_only = attrs.value(u"readOnly"_s).toBool();
    if (attrs.contains(u"hidden"_s)) pa.hidden = attrs.value(u"hidden"_s).toBool();
    if (attrs.contains(u"active"_s)) pa.active = attrs.value(u"active"_s).toBool();
    if (attrs.contains(u"noDefaultLetter"_s)) pa.no_default_letter = attrs.value(u"noDefaultLetter"_s).toBool();
    if (attrs.contains(u"gptType"_s)) pa.gpt_type = attrs.value(u"gptType"_s).toString().toStdWString();
    if (attrs.contains(u"mbrType"_s)) pa.mbr_type = std::uint16_t(attrs.value(u"mbrType"_s).toInt());
    run(a, [t = target(disk, uid), o = bytes(offset), pa](const dk::Progress&) { return dk::set_attributes(t, o, pa); });
}

void DiskActions::vhdCreate(const QString& path, double size, bool dynamic, bool attach)
{
    const QString a = u"create %1"_s.arg(path);
    if (!admit(a, -1, {})) return;
    run(a, [p = path.toStdWString(), s = bytes(size), dynamic, attach](const dk::Progress&) -> dk::Result {
        if (auto r = dk::vhd_create(p, s, dynamic); !r) return r;
        return attach ? dk::vhd_attach(p, false) : dk::Result{};
    });
}

void DiskActions::vhdAttach(const QString& path, bool readOnly)
{
    const QString a = u"attach %1"_s.arg(path);
    if (!admit(a, -1, {})) return;
    run(a, [p = path.toStdWString(), readOnly](const dk::Progress&) { return dk::vhd_attach(p, readOnly); });
}

void DiskActions::vhdDetach(int disk, const QString& uid, const QString& path, const QString& typed)
{
    const QString a = u"detach %1"_s.arg(path);
    if (!admit(a, disk, typed)) return;
    // virtdisk knows only the file, so prove the file backs the disk that was confirmed.
    const auto d = DiskModel::instance()->detail(disk);
    if (d.value(u"uniqueId"_s).toString() != uid || d.value(u"location"_s).toString().compare(path, Qt::CaseInsensitive) != 0) {
        emit failed(a, u"disk %1 is not backed by that file; refresh"_s.arg(disk));
        return;
    }
    run(a, [p = path.toStdWString()](const dk::Progress&) { return dk::vhd_detach(p); });
}
