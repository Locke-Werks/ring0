// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/device_actions.hpp"

#include "app/device_model.hpp"
#include "core/actions.hpp"
#include "core/devices.hpp"

#include <windows.h>
#include <shobjidl.h>

#include <QGuiApplication>
#include <QPointer>
#include <QWindow>
#include <QtConcurrent/QtConcurrentRun>

using namespace ring0;
using namespace Qt::StringLiterals;

DeviceActions::DeviceActions(QObject* parent) : QObject(parent) {}

template <class F>
void DeviceActions::run(const QString& action, const QString& key, const QString& name, bool store, F&& work)
{
    if (busy_.contains(key)) return;
    busy_ << key;
    emit busyChanged();
    QPointer<DeviceActions> self(this);
    (void)QtConcurrent::run([self, action, key, name, store, work = std::forward<F>(work)]() mutable {
        const dev::Change r = work();
        const QString err = r ? QString() : QString::fromStdWString(r.error()).trimmed();
        const bool restart = r && *r;
        QMetaObject::invokeMethod(qApp, [self, action, key, name, store, err, restart] {
            if (!self) return;
            self->busy_.removeOne(key);
            emit self->busyChanged();
            auto* m = DeviceModel::instance();
            m->reload();
            m->reloadDetail();
            if (store) m->reloadStore();
            if (err.isEmpty()) emit self->succeeded(action, name, restart);
            else emit self->failed(action, name, err);
        });
    });
}

void DeviceActions::setEnabled(const QString& id, bool enabled)
{
    run(enabled ? u"enable"_s : u"disable"_s, id, DeviceModel::instance()->displayName(id), false,
        [i = id.toStdWString(), enabled] { return dev::set_enabled(i, enabled); });
}

void DeviceActions::uninstall(const QString& id, bool deletePackage)
{
    run(u"uninstall"_s, id, DeviceModel::instance()->displayName(id), deletePackage,
        [i = id.toStdWString(), deletePackage] { return dev::uninstall(i, deletePackage); });
}

void DeviceActions::scan()
{
    run(u"scan for hardware changes"_s, u"*scan"_s, QString(), false, [] { return dev::scan_for_changes(); });
}

void DeviceActions::updateDriver(const QString& id, const QString& path)
{
    if (path.isEmpty()) return;
    run(u"update driver"_s, id, DeviceModel::instance()->displayName(id), true,
        [i = id.toStdWString(), p = path.toStdWString()] { return dev::update_driver(i, p); });
}

void DeviceActions::rollback(const QString& id)
{
    run(u"roll back driver"_s, id, DeviceModel::instance()->displayName(id), true,
        [i = id.toStdWString()] { return dev::rollback(i); });
}

void DeviceActions::removePackage(const QString& inf, bool force)
{
    run(u"remove package"_s, inf, inf, true, [n = inf.toStdWString(), force] { return dev::remove_package(n, force); });
}

QString DeviceActions::browse(bool folder)
{
    // The common item dialog rather than QtQuick.Dialogs: it keeps the deploy free
    // of another QML module and gives the folder picker Explorer users expect.
    const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    QString out;
    IFileOpenDialog* dlg = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) {
        DWORD opts = 0;
        dlg->GetOptions(&opts);
        dlg->SetOptions(opts | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | (folder ? FOS_PICKFOLDERS : 0));
        if (!folder) {
            const COMDLG_FILTERSPEC spec[] = {{L"Driver setup information", L"*.inf"}};
            dlg->SetFileTypes(1, spec);
        }
        dlg->SetTitle(folder ? L"Folder to search for drivers" : L"Driver .inf file");
        QWindow* w = QGuiApplication::focusWindow();
        if (!w && !QGuiApplication::topLevelWindows().isEmpty()) w = QGuiApplication::topLevelWindows().first();
        const HWND owner = w ? reinterpret_cast<HWND>(w->winId()) : nullptr;
        if (SUCCEEDED(dlg->Show(owner))) {
            IShellItem* item = nullptr;
            if (SUCCEEDED(dlg->GetResult(&item))) {
                PWSTR path = nullptr;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                    out = QString::fromWCharArray(path);
                    CoTaskMemFree(path);
                }
                item->Release();
            }
        }
        dlg->Release();
    }
    if (SUCCEEDED(init)) CoUninitialize();
    return out;
}

void DeviceActions::openLocation(const QString& path)
{
    const auto r = open_file_location(path.toStdWString());
    if (!r) emit failed(u"open location"_s, path, QString::fromStdWString(r.error()).trimmed());
}
