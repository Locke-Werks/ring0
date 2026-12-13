// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/event_log.hpp"

#include <QClipboard>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QPointer>
#include <QTimeZone>
#include <QSet>
#include <QSettings>
#include <QUrl>
#include <QWindow>
#include <QtConcurrent/QtConcurrentRun>

#include <windows.h>
#include <shobjidl.h>

#include <algorithm>
#include <unordered_set>

using namespace ring0;
using namespace ring0::evt;
using namespace Qt::StringLiterals;

namespace {

constexpr int kMaxRows = 3000;
constexpr int kMaxMarks = 40000;
constexpr int kSparkBuckets = 24;

QString q(std::wstring_view s) { return QString::fromWCharArray(s.data(), qsizetype(s.size())); }
std::wstring w(const QString& s) { return s.toStdWString(); }

std::wstring noise_key(std::wstring_view provider, int id)
{
    std::wstring k;
    k.reserve(provider.size() + 8);
    for (wchar_t c : provider) k += evt::lower(c);
    return k + L"|" + std::to_wstring(id);
}

int strip_level(std::uint8_t level)
{
    switch (level) {
    case 1: return 4;
    case 2: return 3;
    case 3: return 2;
    default: return 0;
    }
}

int level_lane(std::uint8_t level)
{
    switch (level) {
    case 1: return 0;
    case 2: return 1;
    case 3: return 2;
    default: return 3;
    }
}

QString kind_word(Kind k)
{
    switch (k) {
    case Kind::App: return u"app"_s;
    case Kind::Service: return u"service"_s;
    case Kind::System: return u"system"_s;
    case Kind::Hardware: return u"hardware"_s;
    case Kind::Display: return u"display"_s;
    case Kind::Disk: return u"disk"_s;
    }
    return {};
}

QString back_word(Back b)
{
    switch (b) {
    case Back::Yes: return u"yes"_s;
    case Back::No: return u"no"_s;
    case Back::Again: return u"again"_s;
    case Back::Unknown: break;
    }
    return u"unknown"_s;
}

QString ending_key(Ending e)
{
    switch (e) {
    case Ending::Running: return u"running"_s;
    case Ending::Clean: return u"clean"_s;
    case Ending::Unexpected: return u"unexpected"_s;
    case Ending::PowerLoss: return u"power"_s;
    case Ending::Crash: return u"crash"_s;
    case Ending::Unknown: break;
    }
    return u"unknown"_s;
}

QString local_path(const QString& pathOrUrl)
{
    const QUrl u(pathOrUrl);
    if (u.isLocalFile()) return QDir::toNativeSeparators(u.toLocalFile());
    return QDir::toNativeSeparators(pathOrUrl);
}

// Native file dialogs through the shell, since the app links no widgets module.
QString pick_file(bool save, const wchar_t* filter_name, const wchar_t* spec, const wchar_t* ext, const QString& name)
{
    IFileDialog* dlg = nullptr;
    const HRESULT hr = save ? CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(reinterpret_cast<IFileSaveDialog**>(&dlg)))
                            : CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(reinterpret_cast<IFileOpenDialog**>(&dlg)));
    if (FAILED(hr) || !dlg) return {};
    const COMDLG_FILTERSPEC types[] = {{filter_name, spec}, {L"all files", L"*.*"}};
    dlg->SetFileTypes(2, types);
    dlg->SetDefaultExtension(ext);
    if (!name.isEmpty()) dlg->SetFileName(reinterpret_cast<LPCWSTR>(name.utf16()));
    HWND owner = nullptr;
    if (QWindow* win = QGuiApplication::focusWindow()) owner = reinterpret_cast<HWND>(win->winId());
    QString out;
    if (SUCCEEDED(dlg->Show(owner))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item)) && item) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                out = QString::fromWCharArray(path);
                CoTaskMemFree(path);
            }
            item->Release();
        }
    }
    dlg->Release();
    return out;
}

QVariantList fields_list(const std::vector<std::pair<std::wstring, std::wstring>>& f, std::wstring_view provider)
{
    QVariantList out;
    int pos = 0;
    for (const auto& [name, value] : f) {
        ++pos;
        QString kind = u"text"_s;
        int pid = 0;
        const auto num = parse_number(value);
        if ((icontains(name, L"processid") || ieq(name, L"pid") || icontains(name, L"process id")) && num && *num > 4 && *num < 0x100000) {
            kind = u"pid"_s;
            pid = int(*num);
        } else if (icontains(name, L"servicename") || ieq(name, L"Service") ||
                   (ieq(provider, L"Service Control Manager") && ieq(name, L"param1"))) {
            if (!trim(value).empty()) kind = u"service"_s;
        }
        out.push_back(QVariantMap{
            {u"name"_s, name.empty() ? u"#"_s + QString::number(pos) : q(name)},
            {u"value"_s, q(value)},
            {u"kind"_s, kind},
            {u"pid"_s, pid}});
    }
    return out;
}

} // namespace

struct EventLog::Match {
    unsigned levels = 0;          // bit per level 0..5; 0 means all
    std::wstring provider, text, channel, service;
    std::unordered_set<int> ids;
    std::uint32_t pid = 0;
    std::int64_t from = 0, to = 0;
    bool hide_noise = false;
};

EventLog::EventLog(QObject* parent) : QObject(parent)
{
    QSettings s;
    window_hours_ = std::clamp(s.value(u"events/windowHours"_s, 24).toInt(), 1, 24 * 30);
    max_events_ = std::clamp(s.value(u"events/maxEvents"_s, 200000).toInt(), 1000, 2000000);
    fold_ = s.value(u"events/fold"_s, true).toBool();
    hide_noise_ = s.value(u"events/hideNoise"_s, false).toBool();
    lane_mode_ = s.value(u"events/laneMode"_s, 0).toInt();
    load_noise();

    stores_[u"live"_s].label = u"live"_s;

    debounce_.setSingleShot(true);
    debounce_.setInterval(120);
    connect(&debounce_, &QTimer::timeout, this, &EventLog::recompute);

    drain_timer_.setInterval(1000);
    connect(&drain_timer_, &QTimer::timeout, this, &EventLog::drain);
}

EventLog::~EventLog()
{
    if (cancel_) cancel_->store(true);
    sub_.stop();
}

EventLog::Store& EventLog::current()
{
    auto it = stores_.find(source_);
    if (it == stores_.end()) it = stores_.find(u"live"_s);
    return it->second;
}

const EventLog::Store& EventLog::current() const
{
    auto it = stores_.find(source_);
    if (it == stores_.end()) it = stores_.find(u"live"_s);
    return it->second;
}

QVariantList EventLog::sources() const
{
    QVariantList out;
    for (const auto& [key, s] : stores_)
        out.push_back(QVariantMap{{u"key"_s, key}, {u"label"_s, s.label}, {u"count"_s, int(s.ev.size())}, {u"file"_s, !s.path.isEmpty()}});
    // "live" first, files after in open order.
    std::stable_sort(out.begin(), out.end(), [](const QVariant& a, const QVariant& b) {
        return !a.toMap().value(u"file"_s).toBool() && b.toMap().value(u"file"_s).toBool();
    });
    return out;
}

int EventLog::total() const { return int(current().ev.size()); }

void EventLog::set_status(const QString& s)
{
    status_ = s;
    emit stateChanged();
}

void EventLog::setFilter(const QVariantMap& f)
{
    filter_ = f;
    emit filterChanged();
    schedule(false);
}

void EventLog::clearFilter() { setFilter({}); }

void EventLog::setFold(bool v)
{
    if (v == fold_) return;
    fold_ = v;
    QSettings().setValue(u"events/fold"_s, v);
    emit optionsChanged();
    schedule(false);
}

void EventLog::setHideNoise(bool v)
{
    if (v == hide_noise_) return;
    hide_noise_ = v;
    QSettings().setValue(u"events/hideNoise"_s, v);
    emit optionsChanged();
    schedule(false);
}

void EventLog::setLaneMode(int v)
{
    if (v == lane_mode_) return;
    lane_mode_ = v;
    QSettings().setValue(u"events/laneMode"_s, v);
    emit optionsChanged();
    schedule(false);
}

void EventLog::setWindowHours(int v)
{
    v = std::clamp(v, 1, 24 * 30);
    if (v == window_hours_) return;
    window_hours_ = v;
    QSettings().setValue(u"events/windowHours"_s, v);
    emit optionsChanged();
    if (started_) reload();
}

void EventLog::setMaxEvents(int v)
{
    v = std::clamp(v, 1000, 2000000);
    if (v == max_events_) return;
    max_events_ = v;
    QSettings().setValue(u"events/maxEvents"_s, v);
    emit optionsChanged();
    if (started_) reload();
}

void EventLog::load_noise()
{
    user_noise_.clear();
    for (const QString& line : QSettings().value(u"events/noise"_s).toStringList()) {
        const auto parts = line.split(u'|');
        if (parts.size() < 2) continue;
        user_noise_[noise_key(w(parts[0]), parts[1].toInt())] = w(parts.mid(2).join(u'|'));
    }
}

void EventLog::save_noise() const
{
    QStringList out;
    for (const auto& [k, reason] : user_noise_) out.push_back(q(k) + u'|' + q(reason));
    QSettings().setValue(u"events/noise"_s, out);
}

void EventLog::markNoise(const QString& provider, int id, const QString& reason)
{
    user_noise_[noise_key(w(provider), id)] = w(reason.isEmpty() ? u"marked as noise"_s : reason);
    save_noise();
    schedule(false);
}

void EventLog::unmarkNoise(const QString& provider, int id)
{
    user_noise_.erase(noise_key(w(provider), id));
    save_noise();
    schedule(false);
}

bool EventLog::userNoise(const QString& provider, int id) const
{
    return user_noise_.contains(noise_key(w(provider), id));
}

QString EventLog::noiseReason(const QString& provider, int id) const
{
    const std::wstring p = w(provider);
    if (auto it = user_noise_.find(noise_key(p, id)); it != user_noise_.end()) return q(it->second);
    if (const auto r = builtin_noise_reason(p, std::uint16_t(id))) return q(*r);
    return {};
}

QString EventLog::noise_for(const Record& r) const
{
    if (!user_noise_.empty())
        if (auto it = user_noise_.find(noise_key(r.provider, r.id)); it != user_noise_.end()) return q(it->second);
    if (const auto reason = builtin_noise_reason(r.provider, r.id)) return q(*reason);
    return {};
}

void EventLog::copyText(const QString& text) { QGuiApplication::clipboard()->setText(text); }

// ---------------------------------------------------------------------------
// Loading

void EventLog::reload()
{
    if (loading_) return;
    loading_ = true;
    started_ = true;
    if (cancel_) cancel_->store(true);
    cancel_ = std::make_shared<std::atomic<bool>>(false);
    set_status(u"reading channels…"_s);

    const std::int64_t window_ms = std::int64_t(window_hours_) * 3600000;
    const std::size_t max_events = std::size_t(max_events_);
    QPointer<EventLog> self(this);
    auto cancel = cancel_;
    (void)QtConcurrent::run([self, cancel, window_ms, max_events] {
        auto chans = list_channels(true);
        auto result = std::make_shared<std::vector<Record>>();
        auto live_list = std::make_shared<std::vector<std::wstring>>();
        QString error;
        int queried = 0;
        if (!chans) {
            error = q(chans.error());
        } else {
            std::vector<std::wstring> names;
            for (const auto& c : *chans) {
                if (!c.enabled || c.type >= 2) continue;   // analytic and debug logs cannot be queried while enabled
                live_list->push_back(c.name);
                if (c.records > 0) names.push_back(c.name);
            }
            queried = int(names.size());
            auto r = query_channels(names, window_ms, max_events, cancel.get());
            if (r) *result = std::move(*r);
            else error = q(r.error());
        }
        QMetaObject::invokeMethod(qApp, [self, cancel, result, live_list, error, queried] {
            if (!self || cancel->load()) return;
            self->loading_ = false;
            if (!error.isEmpty() && result->empty()) {
                self->set_status(u"could not read the event log"_s);
                emit self->failed(u"load"_s, error);
                return;
            }
            auto& live = self->stores_[u"live"_s];
            live.ev = std::move(*result);
            self->sub_.drain();   // anything queued before the query finished is already in the window
            if (auto s = self->sub_.start(*live_list); !s) emit self->failed(u"live tail"_s, q(s.error()));
            self->drain_timer_.start();
            self->set_status(QLocale().toString(qlonglong(live.ev.size())) + u" events from "_s + QString::number(queried) +
                             u" channels, last "_s + QString::number(self->window_hours_) + u"h"_s);
            self->schedule(true);
        });
    });
}

void EventLog::drain()
{
    auto fresh = sub_.drain();
    if (fresh.empty()) return;
    auto& live = stores_[u"live"_s].ev;
    for (auto& r : fresh) {
        if (live.empty() || r.t_ms >= live.back().t_ms) {
            live.push_back(std::move(r));
        } else {
            const auto at = std::upper_bound(live.begin(), live.end(), r.t_ms, [](std::int64_t t, const Record& e) { return t < e.t_ms; });
            live.insert(at, std::move(r));
        }
    }
    trim_live();
    if (source_ == u"live"_s) {
        stories_dirty_ = true;
        if (!debounce_.isActive()) debounce_.start(400);
    }
}

void EventLog::trim_live()
{
    auto& live = stores_[u"live"_s].ev;
    const std::int64_t cutoff = QDateTime::currentMSecsSinceEpoch() - std::int64_t(window_hours_) * 3600000;
    std::size_t drop = std::size_t(std::lower_bound(live.begin(), live.end(), cutoff, [](const Record& e, std::int64_t t) { return e.t_ms < t; }) - live.begin());
    if (live.size() - drop > std::size_t(max_events_)) drop = live.size() - std::size_t(max_events_);
    // Erasing the front shifts everything, so only do it in batches.
    if (drop > 256 || (drop > 0 && live.size() > std::size_t(max_events_))) live.erase(live.begin(), live.begin() + std::ptrdiff_t(drop));
}

void EventLog::openFileDialog()
{
    const QString path = pick_file(false, L"event logs (*.evtx)", L"*.evtx", L"evtx", {});
    if (!path.isEmpty()) openFile(path);
}

void EventLog::openFile(const QString& pathOrUrl)
{
    const QString path = local_path(pathOrUrl);
    if (path.isEmpty()) return;
    if (stores_.contains(path)) {
        setSource(path);
        return;
    }
    if (!path.endsWith(u".evtx"_s, Qt::CaseInsensitive)) {
        emit failed(u"open"_s, u"not an .evtx file: "_s + QFileInfo(path).fileName());
        return;
    }
    const std::uint16_t index = next_index_++;
    const std::size_t max_events = std::size_t(max_events_);
    set_status(u"reading "_s + QFileInfo(path).fileName() + u"…"_s);
    QPointer<EventLog> self(this);
    (void)QtConcurrent::run([self, path, index, max_events] {
        auto r = query_file(w(path), max_events, index);
        auto result = std::make_shared<std::vector<Record>>();
        QString error;
        if (r) *result = std::move(*r);
        else error = q(r.error());
        QMetaObject::invokeMethod(qApp, [self, path, index, result, error] {
            if (!self) return;
            if (!error.isEmpty()) {
                self->set_status(u"could not read "_s + QFileInfo(path).fileName());
                emit self->failed(u"open"_s, error);
                return;
            }
            Store& s = self->stores_[path];
            s.ev = std::move(*result);
            s.label = QFileInfo(path).fileName();
            s.path = path;
            s.index = index;
            self->set_status(QLocale().toString(qlonglong(s.ev.size())) + u" events from "_s + s.label);
            self->setSource(path);
        });
    });
}

void EventLog::setSource(const QString& key)
{
    if (!stores_.contains(key)) return;
    source_ = key;
    emit stateChanged();
    schedule(true);
}

void EventLog::closeSource(const QString& key)
{
    if (key == u"live"_s) return;
    stores_.erase(key);
    if (source_ == key) source_ = u"live"_s;
    emit stateChanged();
    schedule(true);
}

// ---------------------------------------------------------------------------
// Filtering, folding, timeline

EventLog::Match EventLog::compile(const QVariantMap& f) const
{
    Match m;
    m.provider = w(f.value(u"provider"_s).toString().trimmed());
    m.text = w(f.value(u"text"_s).toString().trimmed());
    m.channel = w(f.value(u"channel"_s).toString().trimmed());
    m.service = w(f.value(u"service"_s).toString().trimmed());
    m.pid = f.value(u"pid"_s).toUInt();
    m.from = qint64(f.value(u"from"_s).toDouble());
    m.to = qint64(f.value(u"to"_s).toDouble());
    for (const auto& v : f.value(u"eventIds"_s).toList()) m.ids.insert(v.toInt());
    for (const auto& v : f.value(u"levels"_s).toList()) {
        const int lv = v.toInt();
        if (lv >= 0 && lv <= 5) m.levels |= 1u << lv;
    }
    if (m.levels & (1u << 4)) m.levels |= 1u;   // LogAlways reads as information
    m.hide_noise = hide_noise_;
    return m;
}

bool EventLog::matches(const Match& m, const Record& r) const
{
    if (m.from && r.t_ms < m.from) return false;
    if (m.to && r.t_ms > m.to) return false;
    if (m.levels && !(m.levels & (1u << std::min<unsigned>(r.level, 5)))) return false;
    if (!m.ids.empty() && !m.ids.contains(r.id)) return false;
    if (!m.channel.empty() && !ieq(r.channel, m.channel)) return false;
    if (!m.provider.empty() && !icontains(r.provider, m.provider)) return false;
    if (m.pid) {
        bool hit = r.pid == m.pid;
        for (std::size_t i = 0; !hit && i < r.data.size(); ++i) {
            const auto& f = r.data[i];
            if (f.value.size() > 12) continue;
            const auto n = parse_number(f.value);
            hit = n && *n == m.pid && (f.name.empty() || icontains(f.name, L"process") || icontains(f.name, L"pid"));
        }
        if (!hit) return false;
    }
    if (!m.service.empty()) {
        bool hit = icontains(r.message, m.service);
        for (std::size_t i = 0; !hit && i < r.data.size(); ++i) hit = ieq(trim(r.data[i].value), m.service);
        if (!hit) return false;
    }
    if (!m.text.empty()) {
        bool hit = icontains(r.message, m.text) || icontains(r.provider, m.text);
        if (!hit) {
            const auto n = parse_number(m.text);
            hit = n && *n == r.id && m.text.size() <= 5;
        }
        if (!hit) return false;
    }
    if (m.hide_noise && !noise_for(r).isEmpty()) return false;
    return true;
}

std::vector<std::size_t> EventLog::filtered(const Store& s, const Match& m) const
{
    std::vector<std::size_t> idx;
    idx.reserve(s.ev.size());
    for (std::size_t i = 0; i < s.ev.size(); ++i)
        if (matches(m, s.ev[i])) idx.push_back(i);
    return idx;
}

QVariantMap EventLog::to_map(const Record& r, const Store& s) const
{
    QVariantMap data;
    QVariantList positional;
    for (const auto& f : r.data) {
        if (f.name.empty()) positional.push_back(q(f.value));
        else data.insert(q(f.name), q(f.value));
    }
    return QVariantMap{
        {u"t"_s, double(r.t_ms)},
        {u"channel"_s, q(r.channel)},
        {u"provider"_s, q(r.provider)},
        {u"id"_s, int(r.id)},
        {u"level"_s, int(r.level)},
        {u"pid"_s, int(r.pid)},
        {u"rid"_s, double(r.record_id)},
        {u"message"_s, q(r.message)},
        {u"data"_s, data},
        {u"values"_s, positional},
        {u"src"_s, s.path.isEmpty() ? u"live"_s : s.path},
        {u"file"_s, s.path.isEmpty() ? QString() : s.label}};
}

void EventLog::schedule(bool data_changed)
{
    if (data_changed) stories_dirty_ = true;
    debounce_.start(data_changed ? 0 : 120);
}

void EventLog::recompute()
{
    const Store& s = current();
    const Match m = compile(filter_);
    const auto idx = filtered(s, m);
    shown_ = int(idx.size());

    const std::int64_t now = QDateTime::currentMSecsSinceEpoch();
    if (s.path.isEmpty()) {
        span_from_ = double(now - std::int64_t(window_hours_) * 3600000);
        span_to_ = double(now);
    } else if (!s.ev.empty()) {
        span_from_ = double(s.ev.front().t_ms);
        span_to_ = double(s.ev.back().t_ms);
    } else {
        span_from_ = span_to_ = double(now);
    }
    const auto from = std::int64_t(span_from_), to = std::max(std::int64_t(span_to_), from + 1);
    const QString src = s.path.isEmpty() ? u"live"_s : s.path;

    rows_.clear();
    const auto row = [&](const Record& r, std::size_t count, std::int64_t first, std::int64_t last, const std::vector<std::uint32_t>* spark) {
        QVariantMap m{
            {u"t"_s, double(r.t_ms)},
            {u"first"_s, double(first)},
            {u"last"_s, double(last)},
            {u"count"_s, int(count)},
            {u"provider"_s, q(r.provider)},
            {u"channel"_s, q(r.channel)},
            {u"id"_s, int(r.id)},
            {u"level"_s, int(r.level)},
            {u"pid"_s, int(r.pid)},
            {u"rid"_s, double(r.record_id)},
            {u"message"_s, q(first_line(r.message, 300))},
            {u"noise"_s, noise_for(r)},
            {u"src"_s, src},
            {u"file"_s, s.path.isEmpty() ? QString() : s.label},
            {u"key"_s, QString::number(r.fold, 16)}};
        if (spark && count > 1) {
            QList<double> sp;
            sp.reserve(qsizetype(spark->size()));
            for (auto v : *spark) sp.push_back(double(v));
            m.insert(u"spark"_s, QVariant::fromValue(sp));
        }
        rows_.push_back(m);
    };
    if (fold_) {
        const auto folds = fold_events(s.ev, idx, from, to, kSparkBuckets);
        for (const auto& f : folds) {
            if (rows_.size() >= kMaxRows) break;
            row(s.ev[f.newest], f.count, f.first, f.last, &f.spark);
        }
    } else {
        for (auto it = idx.rbegin(); it != idx.rend() && rows_.size() < kMaxRows; ++it) {
            const Record& r = s.ev[*it];
            row(r, 1, r.t_ms, r.t_ms, nullptr);
        }
    }

    // Channel and provider chips count the whole source, so a chip does not
    // vanish the moment it is applied.
    std::unordered_map<std::wstring_view, int> ch_count, pr_count;
    for (const auto& r : s.ev) {
        ++ch_count[r.channel];
        ++pr_count[r.provider];
    }
    const auto top = [](const std::unordered_map<std::wstring_view, int>& m, std::size_t n) {
        std::vector<std::pair<std::wstring_view, int>> v(m.begin(), m.end());
        std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
        if (v.size() > n) v.resize(n);
        QVariantList out;
        for (const auto& [name, c] : v) out.push_back(QVariantMap{{u"name"_s, q(name)}, {u"count"_s, c}});
        return out;
    };
    channels_ = top(ch_count, 60);
    providers_ = top(pr_count, 60);

    // Timeline.
    std::unordered_map<std::wstring_view, int> lane_of;
    lanes_.clear();
    if (lane_mode_ == 1) {
        std::unordered_map<std::wstring_view, int> fc;
        for (auto i : idx) ++fc[s.ev[i].channel];
        std::vector<std::pair<std::wstring_view, int>> v(fc.begin(), fc.end());
        std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
        for (std::size_t k = 0; k < v.size() && k < 7; ++k) {
            lane_of[v[k].first] = int(k);
            QString name = q(v[k].first);
            const auto slash = name.lastIndexOf(u'/');
            lanes_.push_back(slash > 0 && name.size() > 18 ? name.mid(name.lastIndexOf(u'-', slash) + 1) : name);
        }
        if (v.size() > 7) lanes_.push_back(u"other"_s);
    } else {
        lanes_ = {u"critical"_s, u"error"_s, u"warning"_s, u"info"_s};
    }
    const auto lane = [&](const Record& r) {
        if (lane_mode_ != 1) return level_lane(r.level);
        auto it = lane_of.find(r.channel);
        return it == lane_of.end() ? 7 : it->second;
    };
    marks_.clear();
    if (int(idx.size()) <= kMaxMarks) {
        marks_.reserve(qsizetype(idx.size()));
        for (auto i : idx) {
            const Record& r = s.ev[i];
            marks_.push_back(QVariantMap{
                {u"t"_s, double(r.t_ms)}, {u"lane"_s, lane(r)}, {u"level"_s, strip_level(r.level)},
                {u"id"_s, QVariantMap{{u"channel"_s, q(r.channel)}, {u"rid"_s, double(r.record_id)}, {u"src"_s, src}}}});
        }
    } else {
        // Too many to hand over one by one: bin into heat cells, worst level wins.
        constexpr int bins = 1500;
        const double width = double(to - from) / bins;
        std::unordered_map<std::int64_t, std::pair<int, int>> cells;   // lane*bins+bin -> (level, count)
        for (auto i : idx) {
            const Record& r = s.ev[i];
            const int b = std::clamp(int(double(r.t_ms - from) / width), 0, bins - 1);
            auto& c = cells[std::int64_t(lane(r)) * bins + b];
            c.first = std::max(c.first, strip_level(r.level));
            ++c.second;
        }
        marks_.reserve(qsizetype(cells.size()));
        for (const auto& [k, c] : cells)
            marks_.push_back(QVariantMap{
                {u"t"_s, double(from) + double(k % bins) * width}, {u"lane"_s, int(k / bins)},
                {u"level"_s, c.first}, {u"dur"_s, width}, {u"count"_s, c.second}});
    }

    if (stories_dirty_) rebuild_stories();
    emit rowsChanged();
}

void EventLog::rebuild_stories()
{
    stories_dirty_ = false;
    const Store& s = current();
    const QString src = s.path.isEmpty() ? u"live"_s : s.path;
    crashes_.clear();
    for (const auto& st : build_crash_stories(s.ev)) {
        const Record& r = s.ev[st.trigger];
        QVariantList before;
        for (auto j : st.before) {
            const Record& b = s.ev[j];
            before.push_back(QVariantMap{
                {u"t"_s, double(b.t_ms)}, {u"provider"_s, q(b.provider)}, {u"id"_s, int(b.id)},
                {u"level"_s, int(b.level)}, {u"message"_s, q(first_line(b.message, 200))},
                {u"channel"_s, q(b.channel)}, {u"rid"_s, double(b.record_id)}});
        }
        const auto name = bugcheck_name(st.stop_code);
        crashes_.push_back(QVariantMap{
            {u"t"_s, double(st.t)}, {u"last"_s, double(st.last)}, {u"kind"_s, kind_word(st.kind)},
            {u"what"_s, q(st.what)}, {u"how"_s, q(st.how)}, {u"detail"_s, q(st.detail)},
            {u"back"_s, back_word(st.back)}, {u"backText"_s, q(st.back_text)}, {u"count"_s, int(st.count)},
            {u"pid"_s, int(st.pid)}, {u"stopCode"_s, st.stop_code ? q(hex32(st.stop_code)) : QString()},
            {u"stopName"_s, q(name)}, {u"provider"_s, q(r.provider)}, {u"id"_s, int(r.id)},
            {u"channel"_s, q(r.channel)}, {u"rid"_s, double(r.record_id)}, {u"src"_s, src}, {u"before"_s, before}});
    }
    boots_.clear();
    for (const auto& b : build_boot_ledger(s.ev)) {
        QVariantList slow;
        for (const auto& it : b.slow)
            slow.push_back(QVariantMap{
                {u"kind"_s, it.kind == Tag::SlowDriver ? u"driver"_s : it.kind == Tag::SlowService ? u"service"_s : u"app"_s},
                {u"name"_s, q(it.name)}, {u"ms"_s, int(it.ms)}});
        QString ending = q(ending_text(b.ending));
        if (b.ending == Ending::Crash) {
            const auto nm = bugcheck_name(b.stop_code);
            ending = u"crash: stop "_s + q(hex32(b.stop_code)) + (nm.empty() ? QString() : u" "_s + q(nm));
        }
        boots_.push_back(QVariantMap{
            {u"start"_s, double(b.start)}, {u"end"_s, double(b.end)}, {u"partial"_s, b.partial},
            {u"ending"_s, ending}, {u"endingKey"_s, ending_key(b.ending)}, {u"bootMs"_s, int(b.boot_ms)},
            {u"slow"_s, slow}});
    }
    emit storiesChanged();
}

// ---------------------------------------------------------------------------
// Detail, export, reusable queries

void EventLog::detail(const QString& src, const QString& channel, double recordId)
{
    const bool is_file = src != u"live"_s;
    const QString path = is_file ? src : channel;
    // The stored record carries the formatted message, which the XML lacks.
    QVariantMap row;
    if (auto it = stores_.find(src); it != stores_.end()) {
        const std::wstring ch = w(channel);
        const auto& ev = it->second.ev;
        for (std::size_t i = ev.size(); i-- > 0;) {
            if (ev[i].record_id == std::uint64_t(recordId) && ieq(ev[i].channel, ch)) {
                row = to_map(ev[i], it->second);
                break;
            }
        }
    }
    QPointer<EventLog> self(this);
    (void)QtConcurrent::run([self, path, is_file, src, channel, recordId, row] {
        auto xml = event_xml(w(path), is_file, std::uint64_t(recordId));
        QVariantMap d{{u"src"_s, src}, {u"channel"_s, channel}, {u"rid"_s, recordId}};
        if (!row.isEmpty()) {
            d.insert(u"row"_s, row);
            d.insert(u"message"_s, row.value(u"message"_s));
        }
        if (!xml) {
            d.insert(u"error"_s, q(xml.error()));
        } else {
            const auto parsed = parse_event_xml(*xml);
            std::wstring provider;
            for (const auto& [n, v] : parsed.system)
                if (n == L"Provider") provider = v;
            d.insert(u"xml"_s, q(*xml));
            d.insert(u"system"_s, fields_list(parsed.system, provider));
            d.insert(u"data"_s, fields_list(parsed.data, provider));
        }
        QMetaObject::invokeMethod(qApp, [self, d] {
            if (self) emit self->detailReady(d);
        });
    });
}

void EventLog::exportJson()
{
    const Store& s = current();
    const QString path = pick_file(true, L"json (*.json)", L"*.json", L"json", u"events.json"_s);
    if (path.isEmpty()) return;
    const auto idx = filtered(s, compile(filter_));
    QJsonArray arr;
    for (auto it = idx.rbegin(); it != idx.rend(); ++it) {
        const Record& r = s.ev[*it];
        QJsonObject o{
            {u"time"_s, QDateTime::fromMSecsSinceEpoch(r.t_ms, QTimeZone::UTC).toString(Qt::ISODateWithMs)},
            {u"channel"_s, q(r.channel)}, {u"provider"_s, q(r.provider)}, {u"id"_s, int(r.id)},
            {u"level"_s, int(r.level)}, {u"pid"_s, qint64(r.pid)}, {u"recordId"_s, qint64(r.record_id)},
            {u"message"_s, q(r.message)}};
        QJsonObject named;
        QJsonArray positional;
        for (const auto& f : r.data) {
            if (f.name.empty()) positional.push_back(q(f.value));
            else named.insert(q(f.name), q(f.value));
        }
        if (!named.isEmpty()) o.insert(u"data"_s, named);
        if (!positional.isEmpty()) o.insert(u"values"_s, positional);
        if (!s.path.isEmpty()) o.insert(u"file"_s, s.label);
        arr.push_back(o);
    }
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        emit failed(u"export"_s, f.errorString());
        return;
    }
    f.write(QJsonDocument(arr).toJson(QJsonDocument::Indented));
    emit succeeded(u"export"_s, QString::number(arr.size()) + u" events written"_s);
}

void EventLog::exportEvtx()
{
    const Store& s = current();
    const QString target = pick_file(true, L"event logs (*.evtx)", L"*.evtx", L"evtx", u"events.evtx"_s);
    if (target.isEmpty()) return;
    const Match m = compile(filter_);
    XFilter xf;
    for (int lv = 1; lv <= 5; ++lv)
        if (m.levels & (1u << lv)) xf.levels.push_back(lv);
    xf.provider = m.provider;
    xf.ids.assign(m.ids.begin(), m.ids.end());
    std::sort(xf.ids.begin(), xf.ids.end());
    xf.from_ms = m.from;
    xf.to_ms = m.to;
    if (!m.from && s.path.isEmpty()) xf.from_ms = std::int64_t(span_from_);
    xf.pid = m.pid;
    const std::wstring xpath = build_xpath(xf);

    std::vector<std::wstring> chans;
    if (!m.channel.empty()) {
        chans.push_back(m.channel);
    } else {
        std::unordered_set<std::wstring_view> seen;
        for (auto i : filtered(s, m))
            if (seen.insert(s.ev[i].channel).second) chans.emplace_back(s.ev[i].channel);
    }
    const bool lossy = !m.text.empty() || !m.service.empty() || m.hide_noise || (!m.provider.empty());
    const std::wstring file = s.path.isEmpty() ? std::wstring() : w(s.path);
    QPointer<EventLog> self(this);
    (void)QtConcurrent::run([self, chans, file, xpath, target, lossy] {
        auto r = export_log(chans, file, xpath, w(target));
        const QString err = r ? QString() : q(r.error());
        QMetaObject::invokeMethod(qApp, [self, err, target, lossy] {
            if (!self) return;
            if (!err.isEmpty()) emit self->failed(u"export"_s, err);
            else emit self->succeeded(u"export"_s, QFileInfo(target).fileName() +
                                                       (lossy ? u" written (text, service, noise and partial provider filters do not apply to .evtx)"_s : u" written"_s));
        });
    });
}

QVariantList EventLog::find(const QVariantMap& f, int limit) const
{
    const auto it = stores_.find(u"live"_s);
    QVariantList out;
    if (it == stores_.end()) return out;
    Match m = compile(f);
    m.hide_noise = false;
    const auto& ev = it->second.ev;
    for (std::size_t i = ev.size(); i-- > 0 && (limit <= 0 || out.size() < limit);)
        if (matches(m, ev[i])) out.push_back(to_map(ev[i], it->second));
    return out;
}

void EventLog::queryAsync(const QString& tag, const QString& path, bool isFile, const QString& xpath, int max)
{
    QPointer<EventLog> self(this);
    (void)QtConcurrent::run([self, tag, path, isFile, xpath, max] {
        auto r = query(w(path), isFile, w(xpath), std::size_t(std::max(1, max)));
        auto result = std::make_shared<std::vector<Record>>();
        QString err;
        if (r) *result = std::move(*r);
        else err = q(r.error());
        QMetaObject::invokeMethod(qApp, [self, tag, path, isFile, result, err] {
            if (!self) return;
            if (!err.isEmpty()) {
                emit self->failed(u"query"_s, err);
                emit self->queried(tag, {});
                return;
            }
            Store tmp;
            if (isFile) {
                tmp.path = path;
                tmp.label = QFileInfo(path).fileName();
            }
            QVariantList out;
            out.reserve(qsizetype(result->size()));
            for (auto it = result->rbegin(); it != result->rend(); ++it) out.push_back(self->to_map(*it, tmp));
            emit self->queried(tag, out);
        });
    });
}
