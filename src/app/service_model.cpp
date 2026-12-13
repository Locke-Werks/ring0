// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/service_model.hpp"

#include "app/snapshot_bridge.hpp"

#include <windows.h>

#include <QDateTime>
#include <QGuiApplication>
#include <QPointer>
#include <QSet>
#include <QTimer>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <map>

using namespace ring0;
using namespace Qt::StringLiterals;

namespace {

constexpr int kHistoryDays = 30;
constexpr qint64 kFullEveryMs = 60000;
constexpr int kEventsPerService = 40;

QString q(const std::wstring& w) { return QString::fromStdWString(w); }

QString state_word(std::uint32_t s)
{
    switch (s) {
    case SERVICE_STOPPED: return u"stopped"_s;
    case SERVICE_START_PENDING: return u"starting"_s;
    case SERVICE_STOP_PENDING: return u"stopping"_s;
    case SERVICE_RUNNING: return u"running"_s;
    case SERVICE_CONTINUE_PENDING: return u"continuing"_s;
    case SERVICE_PAUSE_PENDING: return u"pausing"_s;
    case SERVICE_PAUSED: return u"paused"_s;
    default: return u"unknown"_s;
    }
}

QString start_word(svc::Start s)
{
    switch (s) {
    case svc::Start::Boot: return u"boot"_s;
    case svc::Start::System: return u"system"_s;
    case svc::Start::Auto: return u"auto"_s;
    case svc::Start::AutoDelayed: return u"delayed"_s;
    case svc::Start::Manual: return u"manual"_s;
    case svc::Start::Disabled: return u"disabled"_s;
    }
    return {};
}

int start_rank(svc::Start s)
{
    switch (s) {
    case svc::Start::Boot:
    case svc::Start::System: return 0;
    case svc::Start::Auto: return 1;
    case svc::Start::AutoDelayed: return 2;
    case svc::Start::Manual: return 3;
    case svc::Start::Disabled: return 4;
    }
    return 5;
}

QString event_text(const svc::ScmEvent& e)
{
    const auto p = [&](std::size_t i) { return i < e.params.size() ? q(e.params[i]) : QString(); };
    switch (e.id) {
    case 7031: return u"crashed; recovery ran"_s;
    case 7034: return u"crashed; no recovery configured"_s;
    case 7000: return u"failed to start: "_s + p(1);
    case 7009: return u"start timed out after "_s + p(0) + u" ms"_s;
    case 7023: return u"stopped with an error: "_s + p(1);
    case 7036: return e.state_code == SERVICE_RUNNING ? u"started"_s
                    : e.state_code == SERVICE_STOPPED ? u"stopped"_s
                    : e.state_code == SERVICE_PAUSED ? u"paused"_s : p(1);
    default: return {};
    }
}

int event_level(int id)
{
    switch (id) {
    case 7031:
    case 7034: return 3;
    case 7000:
    case 7009:
    case 7023: return 2;
    default: return 0;
    }
}

double filetime_to_ms(std::uint64_t ft) { return ft ? double(ft / 10000ULL) - 11644473600000.0 : 0; }

} // namespace

ServiceModel* ServiceModel::instance()
{
    static auto* self = new ServiceModel;
    return self;
}

ServiceModel* ServiceModel::create(QQmlEngine*, QJSEngine*)
{
    auto* self = instance();
    QJSEngine::setObjectOwnership(self, QJSEngine::CppOwnership);
    return self;
}

ServiceModel::ServiceModel(QObject* parent) : QAbstractListModel(parent)
{
    auto* t = new QTimer(this);
    connect(t, &QTimer::timeout, this, &ServiceModel::poll);
    t->start(1500);
    QTimer::singleShot(0, this, &ServiceModel::poll);
}

int ServiceModel::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : int(order_.size());
}

QHash<int, QByteArray> ServiceModel::roleNames() const
{
    return {
        {NameRole, "name"}, {DisplayRole, "display"}, {DescriptionRole, "description"},
        {StateRole, "status"}, {StateCodeRole, "stateCode"}, {StartupRole, "startup"},
        {PidRole, "pid"}, {CpuRole, "cpu"}, {MemoryRole, "memory"}, {CrashesRole, "crashes"},
        {LastCrashRole, "lastCrash"}, {UptimeRole, "uptime"}, {FlappingRole, "flapping"},
        {AuditRole, "audit"}, {FindingsRole, "findings"}, {TrustRole, "trust"},
        {CohostedRole, "cohosted"}, {ShareRole, "share"}, {BinaryRole, "binary"},
        {AccountRole, "account"}, {TriggerRole, "trigger"}, {CanStopRole, "canStop"},
        {CanPauseRole, "canPause"}};
}

QVariant ServiceModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= int(order_.size())) return {};
    const Row& r = all_[std::size_t(order_[std::size_t(index.row())])];
    const auto& i = r.info;
    switch (role) {
    case NameRole: return q(i.name);
    case DisplayRole: return q(i.display.empty() ? i.name : i.display);
    case DescriptionRole: return q(i.description);
    case StateRole: return state_word(i.state);
    case StateCodeRole: return int(i.state);
    case StartupRole: return start_word(i.start);
    case PidRole: return int(i.pid);
    case CpuRole: return r.cpu;
    case MemoryRole: return r.memory;
    case CrashesRole: return r.history.crashes;
    case LastCrashRole: return r.history.last_crash;
    case UptimeRole: return r.uptime_s;
    case FlappingRole: return r.history.crashes >= 3;
    case AuditRole: return r.audit;
    case FindingsRole: return int(r.findings.size());
    case TrustRole: return r.trust;
    case CohostedRole: return r.cohosted;
    case ShareRole: return r.share;
    case BinaryRole: return judged(r);
    case AccountRole: return q(i.account);
    case TriggerRole: return i.trigger_start;
    case CanStopRole: return (i.controls & SERVICE_ACCEPT_STOP) != 0;
    case CanPauseRole: return (i.controls & SERVICE_ACCEPT_PAUSE_CONTINUE) != 0;
    default: return {};
    }
}

void ServiceModel::setFilter(const QString& f)
{
    if (f == filter_) return;
    filter_ = f;
    emit filterChanged();
    rebuildOrder(true);
}

void ServiceModel::setSortKey(const QString& k)
{
    if (k == sort_) return;
    sort_ = k;
    emit sortKeyChanged();
    rebuildOrder(true);
}

int ServiceModel::running() const
{
    return int(std::count_if(all_.begin(), all_.end(), [](const Row& r) { return r.info.state == SERVICE_RUNNING; }));
}

QVariantList ServiceModel::flapping() const
{
    std::vector<const Row*> v;
    for (const auto& r : all_) if (r.history.crashes >= 3) v.push_back(&r);
    std::sort(v.begin(), v.end(), [](const Row* a, const Row* b) { return a->history.crashes > b->history.crashes; });
    QVariantList out;
    for (const Row* r : v)
        out.push_back(QVariantMap{{u"name"_s, q(r->info.name)},
                                  {u"display"_s, q(r->info.display.empty() ? r->info.name : r->info.display)},
                                  {u"crashes"_s, r->history.crashes},
                                  {u"lastCrash"_s, r->history.last_crash}});
    return out;
}

int ServiceModel::auditCount() const
{
    return int(std::count_if(all_.begin(), all_.end(), [](const Row& r) { return r.audit; }));
}

int ServiceModel::findingCount() const
{
    return int(std::count_if(all_.begin(), all_.end(), [](const Row& r) { return !r.findings.isEmpty(); }));
}

void ServiceModel::reload()
{
    reload_queued_ = true;
    poll();
}

void ServiceModel::reloadSoon()
{
    reload_queued_ = true;
    // State changes land in the 1.5 s status poll anyway; this forces the config
    // (startup type, recovery) to be read again on the next tick.
}

void ServiceModel::poll()
{
    if (polling_) return;
    polling_ = true;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    // State flips mark the config stale but reload at most every 10 s; explicit
    // reloads (after an action) go through at once.
    const bool full = all_.empty() || reload_queued_ || now - last_full_ms_ > kFullEveryMs
                   || (stale_ && now - last_full_ms_ > 10000);
    reload_queued_ = false;
    if (full) stale_ = false;
    if (full && all_.empty()) { loading_ = true; emit loadingChanged(); }

    // Only hosts with more than one service need splitting by thread tag.
    std::vector<std::uint32_t> shared;
    {
        std::map<std::uint32_t, int> n;
        for (const auto& r : all_) if (r.info.pid) ++n[r.info.pid];
        for (const auto& [pid, c] : n) if (c > 1) shared.push_back(pid);
    }

    QPointer<ServiceModel> self(this);
    (void)QtConcurrent::run([self, full, shared] {
        if (full) {
            auto infos = svc::enumerate();
            auto events = svc::scm_history(kHistoryDays);
            QString err;
            if (!infos) err = q(infos.error());
            std::vector<svc::Info> iv = infos ? std::move(*infos) : std::vector<svc::Info>{};
            std::vector<svc::ScmEvent> ev = events ? std::move(*events) : std::vector<svc::ScmEvent>{};
            QMetaObject::invokeMethod(qApp, [self, iv = std::move(iv), ev = std::move(ev), err]() mutable {
                if (self) self->applyFull(std::move(iv), std::move(ev), err);
            });
        } else {
            auto st = svc::enumerate_status();
            auto tags = svc::tagged_threads(shared);
            std::vector<svc::Status> sv = st ? std::move(*st) : std::vector<svc::Status>{};
            QMetaObject::invokeMethod(qApp, [self, sv = std::move(sv), tags = std::move(tags)]() mutable {
                if (self) self->applyStatus(std::move(sv), std::move(tags));
            });
        }
    });
}

void ServiceModel::applyFull(std::vector<svc::Info> infos, std::vector<svc::ScmEvent> events, QString err)
{
    polling_ = false;
    last_full_ms_ = QDateTime::currentMSecsSinceEpoch();
    error_ = err;
    if (infos.empty() && !err.isEmpty()) {
        if (loading_) { loading_ = false; emit loadingChanged(); }
        emit refreshed();
        return;
    }

    // Keep the derived load and share across reloads so numbers do not blink to zero.
    QHash<QString, std::pair<double, int>> keep;
    for (const auto& r : all_) keep.insert(q(r.info.name).toLower(), {r.share, r.cohosted});

    std::vector<Row> rows;
    rows.reserve(infos.size());
    QHash<QString, int> by_name, by_display;
    for (auto& i : infos) {
        Row r;
        r.info = std::move(i);
        const QString key = q(r.info.name).toLower();
        if (auto it = keep.find(key); it != keep.end()) r.share = it->first;
        by_name.insert(key, int(rows.size()));
        if (!r.info.display.empty()) by_display.insert(q(r.info.display).toLower(), int(rows.size()));
        const QString path = judged(r);
        if (!path.isEmpty()) trust_.request(path.toStdWString());
        rows.push_back(std::move(r));
    }

    // Events arrive newest first. Only 7036 names the key; the rest name the display.
    for (const auto& e : events) {
        int idx = -1;
        if (!e.service.empty()) {
            idx = by_name.value(q(e.service).toLower(), -1);
        } else {
            const std::size_t pi = e.id == 7009 ? 1 : 0;
            if (pi < e.params.size()) {
                const QString d = q(e.params[pi]).toLower();
                idx = by_display.value(d, by_name.value(d, -1));
            }
        }
        if (idx < 0) continue;
        History& h = rows[std::size_t(idx)].history;
        switch (e.id) {
        case 7031:
        case 7034:
            ++h.crashes;
            h.last_crash = std::max(h.last_crash, e.time_ms);
            break;
        case 7000:
        case 7009:
        case 7023:
            ++h.start_failures;
            break;
        case 7036:
            if (e.state_code == SERVICE_RUNNING) h.last_start = std::max(h.last_start, e.time_ms);
            break;
        default: break;
        }
        if (h.events.size() < kEventsPerService)
            h.events.push_back(QVariantMap{{u"t"_s, e.time_ms}, {u"id"_s, e.id},
                                           {u"level"_s, event_level(e.id)}, {u"text"_s, event_text(e)}});
    }

    all_ = std::move(rows);
    by_name_ = by_name;
    derive();
    if (loading_) { loading_ = false; emit loadingChanged(); }
    rebuildOrder(false);
    ++tick_;
    emit refreshed();
}

void ServiceModel::applyStatus(std::vector<svc::Status> st, std::vector<svc::TaggedThread> tags)
{
    polling_ = false;
    if (st.empty()) return;
    bool membership = st.size() != all_.size();
    for (const auto& s : st) {
        const int idx = by_name_.value(q(s.name).toLower(), -1);
        if (idx < 0) { membership = true; continue; }
        auto& i = all_[std::size_t(idx)].info;
        // A state flip inside the window between full reloads is exactly when a
        // fresh 7036/7031 matters, so pull history again soon.
        if (i.state != s.state && (s.state == SERVICE_STOPPED || s.state == SERVICE_RUNNING)) stale_ = true;
        i.state = s.state;
        i.pid = s.pid;
        i.controls = s.controls;
        i.win32_exit = s.win32_exit;
        i.service_exit = s.service_exit;
    }
    if (membership) stale_ = true;

    // Thread tag deltas: which service's threads burned the host's cpu since last tick.
    std::unordered_map<std::uint32_t, std::uint64_t> next;
    std::map<std::pair<std::uint32_t, QString>, std::uint64_t> per_service;
    std::map<std::uint32_t, std::uint64_t> per_host;
    for (const auto& t : tags) {
        next[t.tid] = t.cpu_100ns;
        auto it = thread_cpu_.find(t.tid);
        if (it == thread_cpu_.end() || t.cpu_100ns < it->second) continue;
        const std::uint64_t d = t.cpu_100ns - it->second;
        per_host[t.pid] += d;
        if (!t.service.empty()) per_service[{t.pid, q(t.service).toLower()}] += d;
    }
    thread_cpu_ = std::move(next);
    QSet<std::uint32_t> tagged_pids;
    for (const auto& t : tags) tagged_pids.insert(t.pid);
    for (auto& r : all_) {
        if (!r.info.pid || !tagged_pids.contains(r.info.pid)) { r.share = -1; continue; }
        const auto host = per_host.find(r.info.pid);
        if (host == per_host.end() || host->second == 0) { r.share = 0; continue; }
        const auto it = per_service.find({r.info.pid, q(r.info.name).toLower()});
        r.share = it == per_service.end() ? 0 : double(it->second) / double(host->second);
    }

    derive();
    rebuildOrder(false);
    ++tick_;
    emit refreshed();
}

QString ServiceModel::judged(const Row& r) const
{
    return q(r.info.service_dll.empty() ? r.info.binary : r.info.service_dll);
}

void ServiceModel::derive()
{
    const auto snap = SnapshotBridge::instance()->current();
    std::unordered_map<std::uint32_t, const Process*> procs;
    if (snap) for (const auto& p : snap->processes) procs.emplace(p.pid, &p);
    std::map<std::uint32_t, int> hosted;
    for (const auto& r : all_) if (r.info.pid) ++hosted[r.info.pid];

    const double now = double(QDateTime::currentMSecsSinceEpoch());
    for (auto& r : all_) {
        const auto& i = r.info;
        r.cohosted = i.pid ? hosted[i.pid] : 0;
        r.cpu = 0;
        r.memory = 0;
        r.uptime_s = -1;
        if (auto it = procs.find(i.pid); i.pid && it != procs.end()) {
            r.cpu = it->second->cpu_pct;
            r.memory = double(it->second->private_bytes);
            if (i.state == SERVICE_RUNNING) {
                const double since = std::max(r.history.last_start, filetime_to_ms(it->second->create_time));
                if (since > 0) r.uptime_s = std::max(0.0, (now - since) / 1000.0);
            }
        }

        const QString path = judged(r);
        const auto ti = path.isEmpty() ? TrustInfo{} : trust_.lookup(path.toStdWString());
        switch (ti.state) {
        case TrustState::Signed: r.trust = u"signed"_s; break;
        case TrustState::Unsigned: r.trust = u"unsigned"_s; break;
        case TrustState::Invalid: r.trust = u"invalid"_s; break;
        case TrustState::Unknown: r.trust.clear(); break;
        }
        r.signer = q(ti.signer);

        r.findings.clear();
        if (ti.state == TrustState::Unsigned) r.findings << u"binary is not signed"_s;
        if (ti.state == TrustState::Invalid) r.findings << u"signature does not verify"_s;
        if (i.unquoted_spaces) r.findings << u"unquoted path with spaces: "_s + q(i.command);
        if (!i.writable_root.empty()) r.findings << u"binary sits in a folder users can write to ("_s + q(i.writable_root) + u")"_s;
        if (i.binary.empty() && !i.command.empty()) r.findings << u"binary not found: "_s + q(i.command);
        if (r.history.crashes >= 3) r.findings << u"crashed "_s + QString::number(r.history.crashes) + u" times in 30 days"_s;

        // Auto start, not running, nothing ever failed: it started, did nothing and
        // quit, so a trigger or manual start would cost the boot nothing.
        const bool is_auto = i.start == svc::Start::Auto || i.start == svc::Start::AutoDelayed;
        r.audit = is_auto && i.state == SERVICE_STOPPED && !i.trigger_start
               && r.history.crashes == 0 && r.history.start_failures == 0
               && (i.win32_exit == 0 || i.win32_exit == ERROR_SERVICE_NEVER_STARTED) && i.service_exit == 0;
        r.audit_note = r.audit
            ? u"set to auto start but not running and nothing failed: a candidate for manual or trigger start"_s
            : QString();
    }
}

void ServiceModel::rebuildOrder(bool force_reset)
{
    std::vector<int> next;
    next.reserve(all_.size());
    const QString f = filter_.trimmed().toLower();
    for (int i = 0; i < int(all_.size()); ++i) {
        const auto& r = all_[std::size_t(i)];
        if (!f.isEmpty()) {
            const QString hay = (q(r.info.name) + u' ' + q(r.info.display) + u' ' + q(r.info.description) + u' '
                                 + judged(r) + u' ' + state_word(r.info.state) + u' ' + start_word(r.info.start)).toLower();
            if (!hay.contains(f)) continue;
        }
        next.push_back(i);
    }

    const auto disp = [this](int a) { return q(all_[std::size_t(a)].info.display).toLower(); };
    const auto by_disp = [&](int a, int b) { return disp(a) < disp(b); };
    const auto& A = all_;
    auto cmp = [&](int a, int b) -> bool {
        const Row& x = A[std::size_t(a)];
        const Row& y = A[std::size_t(b)];
        if (sort_ == u"name") return by_disp(a, b);
        if (sort_ == u"cpu") {
            const double cx = x.share >= 0 ? x.cpu * x.share : x.cpu, cy = y.share >= 0 ? y.cpu * y.share : y.cpu;
            if (cx != cy) return cx > cy;
            return by_disp(a, b);
        }
        if (sort_ == u"memory") { if (x.memory != y.memory) return x.memory > y.memory; return by_disp(a, b); }
        if (sort_ == u"failures") {
            const int fx = x.history.crashes * 10 + x.history.start_failures, fy = y.history.crashes * 10 + y.history.start_failures;
            if (fx != fy) return fx > fy;
            if (x.history.last_crash != y.history.last_crash) return x.history.last_crash > y.history.last_crash;
            return by_disp(a, b);
        }
        if (sort_ == u"audit") {
            if (x.audit != y.audit) return x.audit;
            const int sx = start_rank(x.info.start), sy = start_rank(y.info.start);
            if (sx != sy) return sx < sy;
            return by_disp(a, b);
        }
        if (sort_ == u"trust") {
            if (x.findings.size() != y.findings.size()) return x.findings.size() > y.findings.size();
            return by_disp(a, b);
        }
        if (sort_ == u"startup") {
            const int sx = start_rank(x.info.start), sy = start_rank(y.info.start);
            if (sx != sy) return sx < sy;
            return by_disp(a, b);
        }
        // "state": flapping first, then running, then the rest.
        const bool fx = x.history.crashes >= 3, fy = y.history.crashes >= 3;
        if (fx != fy) return fx;
        const bool rx = x.info.state != SERVICE_STOPPED, ry = y.info.state != SERVICE_STOPPED;
        if (rx != ry) return rx;
        return by_disp(a, b);
    };
    std::stable_sort(next.begin(), next.end(), cmp);

    if (next == order_ && !force_reset) {
        if (!order_.empty()) emit dataChanged(index(0), index(int(order_.size()) - 1));
        return;
    }
    std::vector<int> a = order_, b = next;
    std::sort(a.begin(), a.end());
    std::sort(b.begin(), b.end());
    if (a == b && !force_reset) {
        emit layoutAboutToBeChanged();
        order_ = std::move(next);
        emit layoutChanged();
        if (!order_.empty()) emit dataChanged(index(0), index(int(order_.size()) - 1));
        return;
    }
    const bool count_changed = next.size() != order_.size();
    beginResetModel();
    order_ = std::move(next);
    endResetModel();
    if (count_changed) emit countChanged();
}

const ServiceModel::Row* ServiceModel::find(const QString& name) const
{
    const int idx = by_name_.value(name.toLower(), -1);
    return idx < 0 ? nullptr : &all_[std::size_t(idx)];
}

int ServiceModel::indexOf(const QString& name) const
{
    const int idx = by_name_.value(name.toLower(), -1);
    if (idx < 0) return -1;
    auto it = std::find(order_.begin(), order_.end(), idx);
    return it == order_.end() ? -1 : int(it - order_.begin());
}

QString ServiceModel::displayName(const QString& name) const
{
    const Row* r = find(name);
    return r ? q(r->info.display.empty() ? r->info.name : r->info.display) : name;
}

QVariantList ServiceModel::blastRadius(const QString& name) const
{
    // Reverse edges from the configured dependencies, walked breadth first.
    QHash<QString, QStringList> rev;
    for (const auto& r : all_)
        for (const auto& d : r.info.depends_on)
            if (!d.starts_with(L'+')) rev[q(d).toLower()] << q(r.info.name);
    QVariantList out;
    QSet<QString> seen{name.toLower()};
    QList<QPair<QString, int>> queue{{name, 0}};
    while (!queue.isEmpty()) {
        const auto [cur, depth] = queue.takeFirst();
        for (const auto& dep : rev.value(cur.toLower())) {
            if (seen.contains(dep.toLower())) continue;
            seen.insert(dep.toLower());
            queue.push_back({dep, depth + 1});
            const Row* r = find(dep);
            if (!r || r->info.state == SERVICE_STOPPED) continue;
            out.push_back(QVariantMap{{u"name"_s, dep}, {u"display"_s, displayName(dep)},
                                      {u"state"_s, state_word(r->info.state)}, {u"depth"_s, depth + 1}});
        }
    }
    return out;
}

QVariantMap ServiceModel::detail(const QString& name) const
{
    const Row* rp = find(name);
    if (!rp) return {};
    const Row& r = *rp;
    const auto& i = r.info;

    QVariantList depends_on, dependents, cohosts, actions, triggers, privileges, findings;
    for (const auto& d : i.depends_on) {
        if (d.starts_with(L'+')) {
            depends_on.push_back(QVariantMap{{u"name"_s, q(d.substr(1))}, {u"display"_s, u"group "_s + q(d.substr(1))},
                                             {u"state"_s, u""_s}, {u"group"_s, true}});
            continue;
        }
        const Row* dr = find(q(d));
        depends_on.push_back(QVariantMap{{u"name"_s, q(d)}, {u"display"_s, dr ? q(dr->info.display) : q(d)},
                                         {u"state"_s, dr ? state_word(dr->info.state) : u"missing"_s}, {u"group"_s, false}});
    }
    for (const auto& r2 : all_)
        for (const auto& d : r2.info.depends_on)
            if (QString::compare(q(d), name, Qt::CaseInsensitive) == 0)
                dependents.push_back(QVariantMap{{u"name"_s, q(r2.info.name)}, {u"display"_s, q(r2.info.display)},
                                                 {u"state"_s, state_word(r2.info.state)}});
    if (i.pid)
        for (const auto& r2 : all_)
            if (r2.info.pid == i.pid)
                cohosts.push_back(QVariantMap{{u"name"_s, q(r2.info.name)}, {u"display"_s, q(r2.info.display)},
                                              {u"share"_s, r2.share}});
    for (const auto& a : i.failure_actions)
        actions.push_back(QVariantMap{{u"type"_s, a.type}, {u"delayS"_s, double(a.delay_ms) / 1000.0}});
    for (const auto& t : i.triggers) triggers.push_back(q(t));
    for (const auto& p : i.privileges) privileges.push_back(q(p));
    for (const auto& f : r.findings) findings.push_back(f);

    QString exit_text;
    if (i.state == SERVICE_STOPPED && i.win32_exit && i.win32_exit != ERROR_SERVICE_NEVER_STARTED) {
        exit_text = i.win32_exit == ERROR_SERVICE_SPECIFIC_ERROR
            ? u"last exit: service error "_s + QString::number(i.service_exit)
            : u"last exit: error "_s + QString::number(i.win32_exit);
    }

    return QVariantMap{
        {u"name"_s, q(i.name)}, {u"display"_s, q(i.display)}, {u"description"_s, q(i.description)},
        {u"state"_s, state_word(i.state)}, {u"stateCode"_s, int(i.state)}, {u"startup"_s, start_word(i.start)},
        {u"trigger"_s, i.trigger_start}, {u"pid"_s, int(i.pid)}, {u"account"_s, q(i.account)},
        {u"group"_s, q(i.group)}, {u"command"_s, q(i.command)}, {u"binary"_s, q(i.binary)},
        {u"serviceDll"_s, q(i.service_dll)}, {u"judged"_s, judged(r)}, {u"sidType"_s, q(i.sid_type)},
        {u"privileges"_s, privileges}, {u"triggers"_s, triggers}, {u"dependsOn"_s, depends_on},
        {u"dependents"_s, dependents}, {u"cohosts"_s, cohosts}, {u"share"_s, r.share},
        {u"resetDays"_s, double(i.reset_period_s) / 86400.0}, {u"actions"_s, actions},
        {u"failureCommand"_s, q(i.failure_command)}, {u"nonCrashFailures"_s, i.failure_on_nonzero_exit},
        {u"events"_s, r.history.events}, {u"crashes"_s, r.history.crashes},
        {u"startFailures"_s, r.history.start_failures}, {u"lastCrash"_s, r.history.last_crash},
        {u"lastStart"_s, r.history.last_start}, {u"uptime"_s, r.uptime_s}, {u"cpu"_s, r.cpu},
        {u"memory"_s, r.memory}, {u"trust"_s, r.trust}, {u"signer"_s, r.signer}, {u"findings"_s, findings},
        {u"audit"_s, r.audit}, {u"auditNote"_s, r.audit_note}, {u"exitText"_s, exit_text},
        {u"canStop"_s, (i.controls & SERVICE_ACCEPT_STOP) != 0},
        {u"canPause"_s, (i.controls & SERVICE_ACCEPT_PAUSE_CONTINUE) != 0}};
}

QVariantList ServiceModel::servicesForPid(int pid) const
{
    QVariantList out;
    if (pid <= 0) return out;
    for (const auto& r : all_) {
        if (int(r.info.pid) != pid) continue;
        out.push_back(QVariantMap{
            {u"name"_s, q(r.info.name)}, {u"display"_s, q(r.info.display.empty() ? r.info.name : r.info.display)},
            {u"state"_s, state_word(r.info.state)}, {u"startup"_s, start_word(r.info.start)},
            {u"canStop"_s, (r.info.controls & SERVICE_ACCEPT_STOP) != 0},
            {u"canPause"_s, (r.info.controls & SERVICE_ACCEPT_PAUSE_CONTINUE) != 0},
            {u"paused"_s, r.info.state == SERVICE_PAUSED}});
    }
    return out;
}

QStringList ServiceModel::namesForPid(int pid) const
{
    QStringList out;
    if (pid <= 0) return out;
    for (const auto& r : all_) if (int(r.info.pid) == pid) out << q(r.info.name);
    return out;
}

QList<double> ServiceModel::series(int pid, int n, bool mem) const
{
    QList<double> out;
    if (pid <= 0 || n <= 0) return out;
    const auto snaps = SnapshotBridge::instance()->history().tail(std::size_t(n));
    out.reserve(qsizetype(snaps.size()));
    for (const auto& s : snaps) {
        double v = 0;
        for (const auto& p : s->processes)
            if (int(p.pid) == pid) { v = mem ? double(p.private_bytes) : double(p.cpu_pct); break; }
        out.push_back(v);
    }
    return out;
}

QList<double> ServiceModel::cpuSeries(int pid, int n) const { return series(pid, n, false); }
QList<double> ServiceModel::memSeries(int pid, int n) const { return series(pid, n, true); }
