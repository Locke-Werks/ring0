// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/task_actions.hpp"

#include "core/tasks.hpp"

#include <QClipboard>
#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QPointer>
#include <QStringDecoder>
#include <QWindow>
#include <QTimer>
#include <QtConcurrent/QtConcurrentRun>

#include <windows.h>
#include <shobjidl.h>
#include <wrl/client.h>

using namespace ring0;
using namespace Qt::StringLiterals;

namespace {

QString qs(const std::wstring& s) { return QString::fromStdWString(s); }

QString signature_word(tasks::Signature s) {
    switch (s) {
    case tasks::Signature::Signed: return u"signed"_s;
    case tasks::Signature::Unsigned: return u"unsigned"_s;
    case tasks::Signature::Invalid: return u"invalid"_s;
    case tasks::Signature::Unknown: break;
    }
    return {};
}

QVariantMap to_map(const TaskInfo& t) {
    QVariantList actions;
    QString search = qs(t.name) + u' ' + qs(t.path) + u' ' + qs(t.author) + u' ' + qs(t.description);
    for (const auto& a : t.actions) {
        actions.push_back(QVariantMap{
            {u"type"_s, qs(a.type)},
            {u"raw"_s, qs(a.raw_path)},
            {u"args"_s, qs(a.args)},
            {u"workdir"_s, qs(a.workdir)},
            {u"resolved"_s, qs(a.resolved)},
            {u"clsid"_s, qs(a.clsid)},
            {u"data"_s, qs(a.com_data)},
            {u"exists"_s, a.exists},
            {u"trust"_s, signature_word(a.signature)},
            {u"signer"_s, qs(a.signer)}});
        search += u' ' + qs(a.raw_path) + u' ' + qs(a.args) + u' ' + qs(a.resolved) + u' ' + qs(a.clsid);
    }
    QVariantList triggers;
    for (const auto& tr : t.triggers)
        triggers.push_back(QVariantMap{
            {u"text"_s, qs(tr.text)},
            {u"lane"_s, qs(tr.lane)},
            {u"enabled"_s, tr.spec.enabled},
            {u"start"_s, qs(tr.spec.start)}});
    QVariantList runTimes;
    for (auto ms : t.run_times) runTimes.push_back(double(ms));
    QVariantList findings;
    int maxLevel = -1;
    for (const auto& f : t.findings) {
        findings.push_back(QVariantMap{{u"level"_s, f.level}, {u"text"_s, qs(f.text)}});
        maxLevel = std::max(maxLevel, f.level);
    }
    return QVariantMap{
        {u"path"_s, qs(t.path)},
        {u"name"_s, qs(t.name)},
        {u"folder"_s, qs(t.folder)},
        {u"author"_s, qs(t.author)},
        {u"description"_s, qs(t.description)},
        {u"source"_s, qs(t.source)},
        {u"registered"_s, qs(t.registered)},
        {u"enabled"_s, t.enabled},
        {u"hidden"_s, t.hidden},
        {u"builtin"_s, t.builtin},
        {u"state"_s, qs(t.state)},
        {u"lastRun"_s, double(t.last_run_ms)},
        {u"nextRun"_s, double(t.next_run_ms)},
        {u"lastResult"_s, qs(tasks::hex_code(t.last_result))},
        {u"lastResultText"_s, qs(t.last_result_text)},
        {u"lastResultOk"_s, tasks::result_is_ok(t.last_result)},
        {u"missedRuns"_s, int(t.missed_runs)},
        {u"user"_s, qs(t.user)},
        {u"logonType"_s, qs(t.logon_type)},
        {u"highest"_s, t.highest},
        {u"system"_s, t.system},
        {u"allowDemandStart"_s, t.allow_demand_start},
        {u"startWhenAvailable"_s, t.start_when_available},
        {u"noStartOnBatteries"_s, t.no_start_on_batteries},
        {u"wakeToRun"_s, t.wake_to_run},
        {u"runOnlyIfIdle"_s, t.run_only_if_idle},
        {u"timeLimit"_s, qs(t.time_limit)},
        {u"multipleInstances"_s, qs(t.multiple_instances)},
        {u"actions"_s, actions},
        {u"triggers"_s, triggers},
        {u"runTimes"_s, runTimes},
        {u"findings"_s, findings},
        {u"maxLevel"_s, maxLevel},
        {u"search"_s, search.toLower()}};
}

QVariantList to_list(const std::vector<TaskInfo>& v) {
    QVariantList out;
    out.reserve(qsizetype(v.size()));
    for (const auto& t : v) out.push_back(to_map(t));
    return out;
}

// Native shell dialogs rather than QtQuick.Dialogs, which would add a module
// to deploy for two buttons.
QString pick_file(bool save, const QString& suggested) {
    const HRESULT init = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    QString result;
    {
        Microsoft::WRL::ComPtr<IFileDialog> dlg;
        if (SUCCEEDED(::CoCreateInstance(save ? CLSID_FileSaveDialog : CLSID_FileOpenDialog, nullptr,
                                         CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) {
            const COMDLG_FILTERSPEC spec[] = {{L"task xml", L"*.xml"}, {L"all files", L"*.*"}};
            dlg->SetFileTypes(2, spec);
            dlg->SetDefaultExtension(L"xml");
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

QString decode_xml(const QByteArray& b) {
    if (b.startsWith("\xFF\xFE") || (b.size() > 1 && b[1] == '\0'))
        return QStringDecoder(QStringDecoder::Utf16LE)(b.startsWith("\xFF\xFE") ? b.mid(2) : b);
    if (b.startsWith("\xFE\xFF")) return QStringDecoder(QStringDecoder::Utf16BE)(b.mid(2));
    if (b.startsWith("\xEF\xBB\xBF")) return QString::fromUtf8(b.mid(3));
    return QString::fromUtf8(b);
}

TriggerEdit make_trigger(const QString& kind, double start, int interval, int days) {
    TriggerEdit e;
    if (kind == u"once") e.kind = tasks::TriggerKind::Time;
    else if (kind == u"weekly") e.kind = tasks::TriggerKind::Weekly;
    else if (kind == u"boot") e.kind = tasks::TriggerKind::Boot;
    else if (kind == u"logon") e.kind = tasks::TriggerKind::Logon;
    else e.kind = tasks::TriggerKind::Daily;
    if (start > 0)
        e.start = QDateTime::fromMSecsSinceEpoch(qint64(start)).toString(u"yyyy-MM-ddTHH:mm:ss"_s).toStdWString();
    e.interval = std::max(1, interval);
    e.days_of_week = static_cast<std::uint32_t>(days) & 0x7F;
    return e;
}

} // namespace

TaskActions::TaskActions(QObject* parent) : QObject(parent) {}

void TaskActions::refresh()
{
    if (loading_) return;
    loading_ = true;
    trustPending_ = true;
    emit loadingChanged();
    const int gen = ++generation_;
    QPointer<TaskActions> self(this);
    (void)QtConcurrent::run([self, gen] {
        auto r = enumerate_tasks();
        if (!r) {
            const QString err = qs(r.error()).trimmed();
            QMetaObject::invokeMethod(qApp, [self, gen, err] {
                if (!self || gen != self->generation_) return;
                self->error_ = err;
                self->loading_ = false;
                self->trustPending_ = false;
                emit self->tasksChanged();
                emit self->loadingChanged();
            });
            return;
        }
        // First paint without signatures: the list is useful at once and the
        // catalog checks can take seconds on a cold machine.
        QVariantList quick = to_list(*r);
        QMetaObject::invokeMethod(qApp, [self, gen, quick] {
            if (!self || gen != self->generation_) return;
            self->tasks_ = quick;
            self->error_.clear();
            self->loading_ = false;
            emit self->tasksChanged();
            emit self->loadingChanged();
        });
        apply_task_trust(*r);
        QVariantList full = to_list(*r);
        QMetaObject::invokeMethod(qApp, [self, gen, full] {
            if (!self || gen != self->generation_) return;
            self->tasks_ = full;
            self->trustPending_ = false;
            emit self->tasksChanged();
            emit self->loadingChanged();
        });
    });
}

void TaskActions::refreshHistory()
{
    const bool check = !historyChecked_;
    historyChecked_ = true;
    historyLoading_ = true;
    emit runsChanged();
    QPointer<TaskActions> self(this);
    (void)QtConcurrent::run([self, check] {
        bool turnedOn = false;
        QString err;
        if (check) {
            // Off by default on client Windows, which leaves history empty. It
            // costs a few records per run and keeps its default size cap.
            auto e = ensure_task_history_enabled();
            if (e) turnedOn = *e;
            else err = qs(e.error()).trimmed();
        }
        QVariantList runs;
        auto h = read_task_history(7);
        if (h) {
            for (const auto& r : tasks::correlate_runs(std::move(*h))) {
                const qint64 end = r.end_ms ? r.end_ms : (r.state == tasks::RunState::Running ? QDateTime::currentMSecsSinceEpoch() : r.start_ms);
                const QString task = qs(r.task);
                runs.push_back(QVariantMap{
                    {u"task"_s, task},
                    {u"name"_s, task.mid(task.lastIndexOf(u'\\') + 1)},
                    {u"instance"_s, qs(r.instance)},
                    {u"start"_s, double(r.start_ms)},
                    {u"end"_s, double(r.end_ms)},
                    {u"dur"_s, double(std::max<qint64>(0, end - r.start_ms))},
                    {u"state"_s, qs(std::wstring(tasks::run_state_name(r.state)))},
                    {u"hasResult"_s, r.result.has_value()},
                    {u"result"_s, r.result ? qs(tasks::hex_code(*r.result)) : QString()},
                    {u"resultText"_s, r.result ? qs(tasks::result_text(*r.result, system_message(*r.result))) : QString()},
                    {u"pid"_s, int(r.pid)},
                    {u"trigger"_s, qs(r.trigger)},
                    {u"action"_s, qs(r.action)}});
            }
        } else if (err.isEmpty()) {
            err = qs(h.error()).trimmed();
        }
        QMetaObject::invokeMethod(qApp, [self, runs, err, turnedOn] {
            if (!self) return;
            self->runs_ = runs;
            self->historyError_ = err;
            self->historyLoading_ = false;
            emit self->runsChanged();
            if (turnedOn) emit self->historyTurnedOn();
        });
    });
}

template <class F>
void TaskActions::act(const QString& action, const QString& path, F work, bool reload)
{
    QPointer<TaskActions> self(this);
    (void)QtConcurrent::run([self, action, path, work = std::move(work), reload] {
        std::expected<void, std::wstring> r = work();
        const QString err = r ? QString() : qs(r.error()).trimmed();
        QMetaObject::invokeMethod(qApp, [self, action, path, err, reload] {
            if (!self) return;
            if (err.isEmpty()) emit self->succeeded(action, path);
            else emit self->failed(action, path, err);
            if (reload) {
                self->refresh();
                self->refreshHistory();
                // A run usually finishes within seconds; without a second look the
                // task stays "running" until the next manual refresh.
                if (action == u"run"_s) {
                    QTimer::singleShot(4000, self, [self] { if (self) self->refresh(); });
                }
            }
        });
    });
}

void TaskActions::run(const QString& path)
{
    act(u"run"_s, path, [p = path.toStdWString()] { return run_task(p); });
}

void TaskActions::end(const QString& path)
{
    act(u"end"_s, path, [p = path.toStdWString()] { return stop_task(p); });
}

void TaskActions::setEnabled(const QString& path, bool enabled)
{
    act(enabled ? u"enable"_s : u"disable"_s, path, [p = path.toStdWString(), enabled] { return set_task_enabled(p, enabled); });
}

void TaskActions::remove(const QString& path)
{
    act(u"delete"_s, path, [p = path.toStdWString()] { return delete_task(p); });
}

void TaskActions::exportXml(const QString& path)
{
    QPointer<TaskActions> self(this);
    (void)QtConcurrent::run([self, path] {
        auto xml = task_xml(path.toStdWString());
        const QString text = xml ? qs(*xml) : QString();
        const QString err = xml ? QString() : qs(xml.error()).trimmed();
        QMetaObject::invokeMethod(qApp, [self, path, text, err] {
            if (!self) return;
            if (!err.isEmpty()) { emit self->failed(u"export"_s, path, err); return; }
            const QString file = pick_file(true, path.mid(path.lastIndexOf(u'\\') + 1) + u".xml"_s);
            if (file.isEmpty()) return;
            QFile f(file);
            if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                emit self->failed(u"export"_s, path, f.errorString().toLower());
                return;
            }
            // The scheduler's own XML declares UTF-16, so write it that way.
            QByteArray bytes("\xFF\xFE", 2);
            bytes.append(reinterpret_cast<const char*>(text.utf16()), text.size() * 2);
            f.write(bytes);
            emit self->succeeded(u"export"_s, path);
        });
    });
}

void TaskActions::importXml()
{
    const QString file = pick_file(false, {});
    if (file.isEmpty()) return;
    QFile f(file);
    if (!f.open(QIODevice::ReadOnly)) {
        emit failed(u"import"_s, file, f.errorString().toLower());
        return;
    }
    const QString xml = decode_xml(f.readAll());
    const QString name = QFileInfo(file).completeBaseName();
    act(u"import"_s, u"\\"_s + name, [n = name.toStdWString(), x = xml.toStdWString()] { return import_task_xml(n, x); });
}

void TaskActions::setTrigger(const QString& path, const QString& kind, double start, int interval, int days)
{
    act(u"trigger"_s, path, [p = path.toStdWString(), e = make_trigger(kind, start, interval, days)] {
        return set_task_trigger(p, e);
    });
}

void TaskActions::create(const QVariantMap& spec)
{
    NewTask n;
    n.name = spec.value(u"name"_s).toString().trimmed().toStdWString();
    n.exe = spec.value(u"exe"_s).toString().trimmed().toStdWString();
    n.args = spec.value(u"args"_s).toString().toStdWString();
    n.as_system = spec.value(u"system"_s).toBool();
    n.highest = spec.value(u"highest"_s).toBool();
    n.trigger = make_trigger(spec.value(u"kind"_s).toString(), spec.value(u"start"_s).toDouble(),
                             spec.value(u"interval"_s, 1).toInt(), spec.value(u"days"_s).toInt());
    QString path = QString::fromStdWString(n.name);
    if (!path.startsWith(u'\\')) path.prepend(u'\\');
    act(u"create"_s, path, [n] { return create_task(n); });
}

void TaskActions::copyText(const QString& text)
{
    QGuiApplication::clipboard()->setText(text);
}
