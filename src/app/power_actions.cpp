// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/power_actions.hpp"

#include "app/power_model.hpp"
#include "core/power.hpp"

#include <QGuiApplication>
#include <QPointer>
#include <QWindow>
#include <QtConcurrent/QtConcurrentRun>

#include <windows.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <cmath>

using namespace ring0;
using namespace Qt::StringLiterals;

namespace {

QString qs(const std::wstring& s) { return QString::fromStdWString(s); }

std::optional<power::Guid> id_of(const QString& s) { return power::parse_guid(s.toStdWString()); }

power::Result bad_id() { return std::unexpected(std::wstring(L"not a valid id")); }

QString pick_file(bool save, const QString& suggested)
{
    const HRESULT init = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    QString result;
    {
        Microsoft::WRL::ComPtr<IFileDialog> dlg;
        if (SUCCEEDED(::CoCreateInstance(save ? CLSID_FileSaveDialog : CLSID_FileOpenDialog, nullptr,
                                         CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) {
            const COMDLG_FILTERSPEC spec[] = {{L"power plan", L"*.pow"}, {L"all files", L"*.*"}};
            dlg->SetFileTypes(2, spec);
            dlg->SetDefaultExtension(L"pow");
            if (save && !suggested.isEmpty()) dlg->SetFileName(reinterpret_cast<LPCWSTR>(suggested.utf16()));
            HWND owner = nullptr;
            if (auto* w = QGuiApplication::focusWindow()) owner = reinterpret_cast<HWND>(w->winId());
            if (SUCCEEDED(dlg->Show(owner))) {
                Microsoft::WRL::ComPtr<IShellItem> item;
                PWSTR p = nullptr;
                if (SUCCEEDED(dlg->GetResult(&item)) && SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &p)) && p)
                    result = QString::fromWCharArray(p);
                ::CoTaskMemFree(p);
            }
        }
    }
    if (SUCCEEDED(init)) ::CoUninitialize();
    return result;
}

} // namespace

PowerActions::PowerActions(QObject* parent) : QObject(parent) {}

// `tree` reloads the browsed setting tree as well as system state, for writes
// that change values rather than plans.
template <class F>
void PowerActions::run(const QString& action, const QString& key, const QString& detail, bool tree, F&& work)
{
    busy_ << key;
    emit busyChanged();
    QPointer<PowerActions> self(this);
    (void)QtConcurrent::run([self, action, key, detail, tree, work = std::forward<F>(work)]() mutable {
        const power::Result r = work();
        const QString err = r ? QString() : qs(r.error()).trimmed();
        QMetaObject::invokeMethod(qApp, [self, action, key, detail, tree, err] {
            if (!self) return;
            self->busy_.removeOne(key);
            emit self->busyChanged();
            auto* m = PowerModel::instance();
            m->reloadSystem();
            if (tree) m->reload();
            if (err.isEmpty()) emit self->succeeded(action, detail);
            else emit self->failed(action, err);
        });
    });
}

void PowerActions::setValue(const QString& scheme, const QString& subgroup, const QString& setting, bool ac, double value)
{
    const auto s = id_of(scheme), g = id_of(subgroup), k = id_of(setting);
    const auto v = std::uint32_t(std::max(0.0, PowerModel::instance()->snap(subgroup, setting, value)));
    const QString text = PowerModel::instance()->format(subgroup, setting, double(v));
    run(u"set"_s, setting, (ac ? u"plugged in: "_s : u"on battery: "_s) + text, true, [s, g, k, ac, v]() -> power::Result {
        if (!s || !g || !k) return bad_id();
        return power::write_value(*s, *g, *k, ac, v);
    });
}

void PowerActions::setHidden(const QString& subgroup, const QString& setting, bool hidden)
{
    const auto g = id_of(subgroup), k = id_of(setting);
    run(hidden ? u"hide"_s : u"unhide"_s, setting, {}, true, [g, k, hidden]() -> power::Result {
        if (!g || !k) return bad_id();
        return power::set_hidden(*g, *k, hidden);
    });
}

void PowerActions::setActive(const QString& scheme)
{
    const auto s = id_of(scheme);
    run(u"activate"_s, scheme, PowerModel::instance()->schemeName(scheme), true, [s]() -> power::Result {
        if (!s) return bad_id();
        return power::set_active(*s);
    });
}

void PowerActions::duplicate(const QString& scheme, const QString& name)
{
    const auto s = id_of(scheme);
    const QString n = name.trimmed().isEmpty() ? PowerModel::instance()->schemeName(scheme) + u" copy"_s : name.trimmed();
    busy_ << scheme;
    emit busyChanged();
    QPointer<PowerActions> self(this);
    (void)QtConcurrent::run([self, s, n, scheme] {
        std::expected<power::Guid, std::wstring> r = std::unexpected(std::wstring(L"not a valid id"));
        if (s) r = power::duplicate(*s, n.toStdWString());
        const QString id = r ? qs(power::guid_text(*r)) : QString();
        const QString err = r ? QString() : qs(r.error());
        QMetaObject::invokeMethod(qApp, [self, scheme, n, id, err] {
            if (!self) return;
            self->busy_.removeOne(scheme);
            emit self->busyChanged();
            PowerModel::instance()->reloadSystem();
            if (!err.isEmpty()) { emit self->failed(u"duplicate"_s, err); return; }
            emit self->succeeded(u"duplicate"_s, n);
            emit self->created(id);
        });
    });
}

void PowerActions::rename(const QString& scheme, const QString& name)
{
    const auto s = id_of(scheme);
    const QString n = name.trimmed();
    if (n.isEmpty()) { emit failed(u"rename"_s, u"a plan needs a name"_s); return; }
    run(u"rename"_s, scheme, n, false, [s, n]() -> power::Result {
        if (!s) return bad_id();
        return power::rename(*s, n.toStdWString());
    });
}

void PowerActions::remove(const QString& scheme)
{
    const auto s = id_of(scheme);
    run(u"delete"_s, scheme, PowerModel::instance()->schemeName(scheme), false, [s]() -> power::Result {
        if (!s) return bad_id();
        return power::remove(*s);
    });
}

void PowerActions::importPlan()
{
    const QString file = pick_file(false, {});
    if (file.isEmpty()) return;
    busy_ << file;
    emit busyChanged();
    QPointer<PowerActions> self(this);
    (void)QtConcurrent::run([self, file] {
        auto r = power::import_scheme(file.toStdWString());
        const QString id = r ? qs(power::guid_text(*r)) : QString();
        const QString err = r ? QString() : qs(r.error());
        QMetaObject::invokeMethod(qApp, [self, file, id, err] {
            if (!self) return;
            self->busy_.removeOne(file);
            emit self->busyChanged();
            PowerModel::instance()->reloadSystem();
            if (!err.isEmpty()) { emit self->failed(u"import"_s, err); return; }
            emit self->succeeded(u"import"_s, file);
            emit self->created(id);
        });
    });
}

void PowerActions::exportPlan(const QString& scheme)
{
    const auto s = id_of(scheme);
    const QString file = pick_file(true, PowerModel::instance()->schemeName(scheme) + u".pow"_s);
    if (file.isEmpty()) return;
    run(u"export"_s, scheme, file, false, [s, file]() -> power::Result {
        if (!s) return bad_id();
        return power::export_scheme(*s, file.toStdWString());
    });
}

void PowerActions::setOverlay(const QString& key)
{
    const auto o = power::overlay_from_key(key.toStdWString());
    run(u"power mode"_s, u"overlay"_s, key, false, [o]() -> power::Result {
        if (o == power::Overlay::Unknown) return std::unexpected(std::wstring(L"unknown power mode"));
        return power::set_overlay(o);
    });
}

void PowerActions::setHibernate(bool on)
{
    run(u"hibernate"_s, u"hibernate"_s, on ? u"on"_s : u"off"_s, false, [on] { return power::set_hibernate(on); });
}

void PowerActions::setHiberfileFull(bool full)
{
    run(u"hiberfile"_s, u"hibernate"_s, full ? u"full"_s : u"reduced"_s, false, [full] { return power::set_hiberfile_type(full); });
}

void PowerActions::setFastStartup(bool on)
{
    run(u"fast startup"_s, u"fast startup"_s, on ? u"on"_s : u"off"_s, false, [on] { return power::set_fast_startup(on); });
}

void PowerActions::setWakeArmed(const QString& device, bool armed)
{
    run(armed ? u"arm wake"_s : u"disarm wake"_s, device, device, false,
        [d = device.toStdWString(), armed] { return power::set_wake_armed(d, armed); });
}
